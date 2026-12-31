// Copyright (c) 2026, Gaffer[X] contributors
// SPDX-License-Identifier: Apache-2.0

// Renders interactively for a parent process, without Arras. The parent writes the scene and then its edits to our
// standard input, as rdl2's binary encoding, and reads the image from our standard output while it refines. Everything
// MoonRay prints goes to standard error.
//
// Both ways, a message is a MessageHeader and then its data. Numbers are in the machine's own byte order.
//
//   To us :
//     SCENE   : uint32 sync ID, uint32 denoiser (see Denoise), uint64 manifest size, the manifest, the payload.
//               Restarts the render with this added to the scene. With no payload only the denoiser changes, and the
//               render goes on.
//     REQUEST : uint32 flags (REQUEST_DEPTH, REQUEST_FORCE), then names of RenderOutputs, each ended by a newline.
//               Asks for one FRAME, sent once there is an image the parent hasn't had (at once with REQUEST_FORCE, if
//               there is any image).
//   From us :
//     FRAME   : FrameHeader, then for each buffer a BufferHeader, its name, and its floats, from the top row down.
//               The first buffer is the beauty (RGBA), with an empty name. It is denoised if the last SCENE asked for
//               it, except in the first, coarse passes, guided by the RenderOutputs marked as denoiser inputs. The depth is called "depth". RenderOutputs
//               which aren't in the render are left out.
//
// The end of our standard input ends the program.

#include <mcrt_denoise/denoiser/Denoiser.h>
#include <moonray/rendering/mcrt_common/ExecutionMode.h>
#include <moonray/rendering/rndr/RenderContext.h>
#include <moonray/rendering/rndr/RenderDriver.h>
#include <moonray/rendering/rndr/RenderOptions.h>
#include <moonray/rendering/rndr/RenderOutputDriver.h>
#include <scene_rdl2/common/fb_util/VariablePixelBuffer.h>
#include <scene_rdl2/render/logging/logging.h>
#include <scene_rdl2/scene/rdl2/RenderOutput.h>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

using scene_rdl2::logging::Logger;

namespace {

constexpr uint32_t MAGIC = 0x4c584d47; // "GMXL"

enum MessageType : uint32_t { SCENE = 1, REQUEST = 2, FRAME = 3 };
enum RequestFlags : uint32_t { REQUEST_DEPTH = 1, REQUEST_FORCE = 2 };
enum Denoise : uint32_t { DENOISE_OFF = 0, DENOISE_OPTIX = 1, DENOISE_OIDN = 2, DENOISE_OIDN_CPU = 3, DENOISE_OIDN_CUDA = 4 };

struct MessageHeader
{
    uint32_t mMagic;
    uint32_t mType;
    uint64_t mSize; // of the data after this header
};

struct SceneHeader
{
    uint32_t mSyncId;
    uint32_t mDenoise;
    uint64_t mManifestSize;
};

struct FrameHeader
{
    uint32_t mSyncId;
    uint32_t mWidth;
    uint32_t mHeight;
    float mProgress; // 0 to 1
    uint32_t mComplete;
    uint32_t mNumBuffers;
};

struct BufferHeader
{
    uint32_t mNameSize;
    uint32_t mNumChannels;
};

//------------------------------------------------------------------------------------------------------------------------

#ifdef _WIN32
int dupFile(int file) { return _dup(file); }
int dupFile2(int from, int to) { return _dup2(from, to); }
void setBinary(int file) { _setmode(file, _O_BINARY); }
int readFile(int file, void* data, size_t size) { return _read(file, data, static_cast<unsigned>(size)); }
int writeFile(int file, const void* data, size_t size) { return _write(file, data, static_cast<unsigned>(size)); }
#else
int dupFile(int file) { return dup(file); }
int dupFile2(int from, int to) { return dup2(from, to); }
void setBinary(int) {}
ssize_t readFile(int file, void* data, size_t size) { return read(file, data, size); }
ssize_t writeFile(int file, const void* data, size_t size) { return write(file, data, size); }
#endif

constexpr size_t MAX_TRANSFER = 1 << 20;

// Returns false at the end of the file.
bool
readAll(int file, void* data, size_t size)
{
    char* p = static_cast<char*>(data);
    while (size) {
        const auto n = readFile(file, p, std::min(size, MAX_TRANSFER));
        if (n <= 0) return false;
        p += n;
        size -= n;
    }
    return true;
}

void
writeAll(int file, const void* data, size_t size)
{
    const char* p = static_cast<const char*>(data);
    while (size) {
        const auto n = writeFile(file, p, std::min(size, MAX_TRANSFER));
        if (n <= 0) {
            // The parent has gone.
            std::_Exit(EXIT_SUCCESS);
        }
        p += n;
        size -= n;
    }
}

//------------------------------------------------------------------------------------------------------------------------

struct SceneUpdate
{
    uint32_t mSyncId = 0;
    std::string mManifest;
    std::string mPayload;
    uint32_t mDenoise = DENOISE_OFF;
};

struct Request
{
    uint32_t mFlags = 0;
    std::vector<std::string> mRenderOutputs;
    uint64_t mId = 0;
};

// What the parent has sent, received on a thread of its own.
class Inbox
{
public:
    void receive(int file)
    {
        MessageHeader header;
        while (readAll(file, &header, sizeof(header))) {
            if (header.mMagic != MAGIC) {
                Logger::error("moonray_live : the input isn't a message");
                std::_Exit(EXIT_FAILURE);
            }
            std::string data(header.mSize, '\0');
            if (!readAll(file, data.data(), data.size())) break;

            if (header.mType == SCENE && data.size() >= sizeof(SceneHeader)) {
                SceneHeader scene;
                std::memcpy(&scene, data.data(), sizeof(scene));
                if (scene.mManifestSize > data.size() - sizeof(scene)) {
                    Logger::error("moonray_live : bad scene message");
                    std::_Exit(EXIT_FAILURE);
                }
                SceneUpdate update;
                update.mSyncId = scene.mSyncId;
                update.mDenoise = scene.mDenoise;
                update.mManifest = data.substr(sizeof(scene), scene.mManifestSize);
                update.mPayload = data.substr(sizeof(scene) + scene.mManifestSize);
                std::lock_guard<std::mutex> lock(mMutex);
                mUpdates.push_back(std::move(update));
            } else if (header.mType == REQUEST && data.size() >= sizeof(uint32_t)) {
                Request request;
                std::memcpy(&request.mFlags, data.data(), sizeof(uint32_t));
                std::istringstream names(data.substr(sizeof(uint32_t)));
                for (std::string name; std::getline(names, name); ) {
                    request.mRenderOutputs.push_back(name);
                }
                std::lock_guard<std::mutex> lock(mMutex);
                // A forced request stays forced when another follows it.
                if (mHaveRequest) request.mFlags |= mRequest.mFlags & REQUEST_FORCE;
                mRequest = std::move(request);
                mRequest.mId = ++mLastRequestId;
                mHaveRequest = true;
            }
            mChanged.notify_all();
        }
        // MoonRay takes a while to stop properly, and has nothing left to save.
        std::_Exit(EXIT_SUCCESS);
    }

    bool haveUpdates()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return !mUpdates.empty();
    }

    std::vector<SceneUpdate> takeUpdates()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return std::exchange(mUpdates, {});
    }

    bool getRequest(Request& request)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mHaveRequest) request = mRequest;
        return mHaveRequest;
    }

    void requestDone(const Request& request)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        // Unless a newer one has arrived.
        if (mRequest.mId == request.mId) mHaveRequest = false;
    }

    // Waits for a message, or for `time`.
    void wait(std::chrono::milliseconds time)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        if (mUpdates.empty()) mChanged.wait_for(lock, time);
    }

private:
    std::mutex mMutex;
    std::condition_variable mChanged;
    std::vector<SceneUpdate> mUpdates;
    Request mRequest;
    uint64_t mLastRequestId = 0;
    bool mHaveRequest = false;
};

//------------------------------------------------------------------------------------------------------------------------

struct Buffer
{
    std::string mName;
    unsigned mNumChannels = 0;
    std::vector<float> mData;
};

// Copies the first `numChannels` of `stride` floats of each pixel, turning the image the right way up : MoonRay's first
// row is the bottom one.
Buffer
copyBuffer(const std::string& name, const float* data, unsigned width, unsigned height, unsigned stride,
           unsigned numChannels)
{
    Buffer result;
    result.mName = name;
    result.mNumChannels = numChannels;
    result.mData.resize(size_t(width) * height * numChannels);
    float* out = result.mData.data();
    for (unsigned y = 0; y < height; ++y) {
        const float* in = data + size_t(height - 1 - y) * width * stride;
        if (stride == numChannels) {
            std::memcpy(out, in, size_t(width) * numChannels * sizeof(float));
            out += size_t(width) * numChannels;
            continue;
        }
        for (unsigned x = 0; x < width; ++x, in += stride) {
            for (unsigned c = 0; c < numChannels; ++c) *out++ = in[c];
        }
    }
    return result;
}

// The number of floats in each pixel, or 0 if they aren't plain floats.
unsigned
floatsPerPixel(scene_rdl2::fb_util::VariablePixelBuffer::Format format)
{
    using VPB = scene_rdl2::fb_util::VariablePixelBuffer;
    switch (format) {
    case VPB::FLOAT : return 1;
    case VPB::FLOAT2 : return 2;
    case VPB::FLOAT3 : return 3;
    case VPB::FLOAT4 : return 4;
    default : return 0;
    }
}

class LiveRender
{
public:
    LiveRender(moonray::rndr::RenderOptions& options, std::stringstream& initMessages, Inbox& inbox, int output) :
        mContext(options, &initMessages), mInitMessages(initMessages), mInbox(inbox), mOutput(output)
    {
        mContext.setRenderMode(moonray::rndr::RenderMode::PROGRESSIVE);
    }

    [[noreturn]] void run()
    {
        while (true) {
            if (mInbox.haveUpdates() && readyToRestart()) {
                restart();
            }
            if (mRendering && mContext.isFrameComplete()) {
                mContext.stopFrame();
                mRendering = false;
                mComplete = true;
            }
            sendFrame();
            mInbox.wait(std::chrono::milliseconds(mRendering ? 5 : 100));
        }
    }

private:
    // Edits can arrive faster than MoonRay renders its first pass, when something is dragged. Each frame gets as far as an
    // image, so that the edits show as they are made.
    bool readyToRestart()
    {
        if (!mRendering || mSentThisFrame) return true;
        Request request;
        if (!mInbox.getRequest(request)) {
            // The parent is still busy with the last image.
            return mContext.isFrameReadyForDisplay();
        }
        mContext.requestStopAtFrameReadyForDisplay();
        return false;
    }

    void restart()
    {
        const std::vector<SceneUpdate> updates = mInbox.takeUpdates();
        if (updates.empty()) return;
        if (updates.back().mDenoise != mDenoise) {
            mDenoise = updates.back().mDenoise;
            finishDenoiser();
            mDenoiser.reset();
            mDenoiserFailed = false;
            mNextDenoise = {};
        }
        mSyncId = updates.back().mSyncId;
        if (mInitialized && std::all_of(updates.begin(), updates.end(),
                                        [](const SceneUpdate& update) { return update.mPayload.empty(); })) {
            // Send the image again, though it hasn't changed.
            mSentThisFrame = false;
            return;
        }

        if (mRendering) {
            mContext.requestStop();
            mContext.stopFrame();
            mRendering = false;
        }
        for (const SceneUpdate& update : updates) {
            mContext.updateScene(update.mManifest, update.mPayload);
        }
        if (!mInitialized) {
            // Not before there is a scene : this finds its camera and layer.
            mContext.initialize(mInitMessages);
            mInitialized = true;
        }
        mComplete = false;
        mSentThisFrame = false;
        mSentActivity = 0;
        mRendering = mContext.startFrame() == moonray::rndr::RenderContext::RP_RESULT::FINISHED;
        if (mRendering && mDenoise != DENOISE_OFF && !mDenoiserFailed) {
            // Making it takes a while the first time : have it ready when the coarse passes are done.
            const moonray::rndr::RenderOutputDriver* driver = mContext.getRenderOutputDriver();
            prepareDenoiser(mContext.getRezedRegionWindow().width(), mContext.getRezedRegionWindow().height(),
                            driver && driver->getDenoiserAlbedoInput() >= 0,
                            driver && driver->getDenoiserNormalInput() >= 0);
        }
    }

    void sendFrame()
    {
        if (mRendering && !mContext.isFrameReadyForDisplay()) return;
        if (!mRendering && !mComplete) return;
        Request request;
        if (!mInbox.getRequest(request)) return;

        const unsigned activity = mRendering ? mContext.getFilmActivity() : 0;
        const bool changed = !mSentThisFrame || (mRendering ? activity != mSentActivity : !mSentComplete);
        if (!changed && !(request.mFlags & REQUEST_FORCE)) return;
        // The coarse passes' blocks can't be denoised, and show an edit sooner as they are.
        const bool denoise = mDenoise != DENOISE_OFF && !mDenoiserFailed &&
            (mComplete || (mContext.areCoarsePassesComplete() && denoiserReady()));
        if (denoise && !mComplete && std::chrono::steady_clock::now() < mNextDenoise) return;
        mInbox.requestDone(request);

        std::vector<Buffer> buffers;
        mContext.snapshotRenderBuffer(&mBeauty, /*untile*/ true, /*parallel*/ true, /*usePrimaryAov*/ false);
        const unsigned width = mBeauty.getWidth();
        const unsigned height = mBeauty.getHeight();
        buffers.push_back(copyBuffer("", &mBeauty.getData()->x, width, height, 4, 4));
        if (denoise) denoiseBeauty(buffers[0], width, height);

        if ((request.mFlags & REQUEST_DEPTH) && mContext.hasPixelInfoBuffer()) {
            mContext.snapshotPixelInfoBuffer(&mPixelInfo, true, true);
            if (mPixelInfo.getWidth() == width && mPixelInfo.getHeight() == height) {
                buffers.push_back(copyBuffer("depth", &mPixelInfo.getData()->depth, width, height, 1, 1));
            }
        }
        addRenderOutputs(request.mRenderOutputs, width, height, buffers);

        FrameHeader frame;
        frame.mSyncId = mSyncId;
        frame.mWidth = width;
        frame.mHeight = height;
        frame.mProgress = mComplete ? 1.0f : mContext.getFrameProgressFraction(nullptr, nullptr);
        frame.mComplete = mComplete;
        frame.mNumBuffers = static_cast<uint32_t>(buffers.size());

        MessageHeader header = { MAGIC, FRAME, sizeof(frame) };
        for (const Buffer& b : buffers) {
            header.mSize += sizeof(BufferHeader) + b.mName.size() + b.mData.size() * sizeof(float);
        }
        writeAll(mOutput, &header, sizeof(header));
        writeAll(mOutput, &frame, sizeof(frame));
        for (const Buffer& b : buffers) {
            const BufferHeader bufferHeader = { static_cast<uint32_t>(b.mName.size()), b.mNumChannels };
            writeAll(mOutput, &bufferHeader, sizeof(bufferHeader));
            writeAll(mOutput, b.mName.data(), b.mName.size());
            writeAll(mOutput, b.mData.data(), b.mData.size() * sizeof(float));
        }

        mSentThisFrame = true;
        mSentComplete = mComplete;
        mSentActivity = activity;
    }

    static moonray::denoiser::DenoiserMode denoiserMode(uint32_t denoise)
    {
        switch (denoise) {
        case DENOISE_OPTIX : return moonray::denoiser::OPTIX;
        case DENOISE_OIDN_CPU : return moonray::denoiser::OPEN_IMAGE_DENOISE_CPU;
        case DENOISE_OIDN_CUDA : return moonray::denoiser::OPEN_IMAGE_DENOISE_CUDA;
        default : return moonray::denoiser::OPEN_IMAGE_DENOISE;
        }
    }

    // Starts making a denoiser on another thread, if the one we have isn't right.
    void prepareDenoiser(int width, int height, bool albedo, bool normals)
    {
        finishDenoiser();
        if (mDenoiserFailed) return;
        if (mDenoiser && mDenoiser->imageWidth() == width && mDenoiser->imageHeight() == height &&
            mDenoiser->useAlbedo() == albedo && mDenoiser->useNormals() == normals) {
            return;
        }
        mDenoiser.reset(); // First, as both may not fit in the GPU's memory.
        const moonray::denoiser::DenoiserMode mode = denoiserMode(mDenoise);
        mNextDenoiser = std::async(std::launch::async, [=] {
            std::string error; // It logs this itself.
            auto denoiser = std::make_unique<moonray::denoiser::Denoiser>(mode, width, height, albedo, normals, &error);
            if (!error.empty()) denoiser.reset();
            return denoiser;
        });
    }

    bool denoiserReady() const
    {
        return !mNextDenoiser.valid() || mNextDenoiser.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    // Waits for the denoiser being made, if there is one.
    void finishDenoiser()
    {
        if (!mNextDenoiser.valid()) return;
        mDenoiser = mNextDenoiser.get();
        mDenoiserFailed = !mDenoiser;
    }

    // Leaves the beauty as it is if it can't be denoised, and reports that once.
    void denoiseBeauty(Buffer& beauty, unsigned width, unsigned height)
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<float> albedo, normals;
        if (const moonray::rndr::RenderOutputDriver* driver = mContext.getRenderOutputDriver()) {
            mContext.snapshotWeightBuffer(&mWeight, true, true);
            albedo = denoiserInput(driver->getDenoiserAlbedoInput(), width, height);
            normals = denoiserInput(driver->getDenoiserNormalInput(), width, height);
        }

        prepareDenoiser(width, height, !albedo.empty(), !normals.empty());
        finishDenoiser();
        if (!mDenoiser) return;

        std::string error;
        std::vector<float> denoised(beauty.mData.size());
        mDenoiser->denoise(beauty.mData.data(), albedo.empty() ? nullptr : albedo.data(),
                           normals.empty() ? nullptr : normals.data(), denoised.data(), &error);
        if (!error.empty()) {
            Logger::error("Denoiser: ", error);
            mDenoiser.reset();
            mDenoiserFailed = true;
            return;
        }
        for (size_t i = 3; i < denoised.size(); i += 4) denoised[i] = beauty.mData[i]; // alpha
        beauty.mData = std::move(denoised);

        // Leave at least half of the time to the render, however slow the denoiser is.
        const auto end = std::chrono::steady_clock::now();
        mNextDenoise = end + (end - start);
    }

    // A RenderOutput as RGBA for the denoiser. Empty if there isn't one.
    std::vector<float> denoiserInput(int renderOutput, unsigned width, unsigned height)
    {
        if (renderOutput < 0) return {};
        mContext.snapshotRenderOutput(&mVariable, renderOutput, &mBeauty, &mBeauty, &mHeatMap, &mWeight, &mBeautyOdd,
                                      true, true);
        if (floatsPerPixel(mVariable.getFormat()) < 3 || mVariable.getWidth() != width ||
            mVariable.getHeight() != height) {
            return {};
        }
        const float* data = reinterpret_cast<const float*>(mVariable.getData());
        const size_t stride = mVariable.getSizeOfPixel() / sizeof(float);
        std::vector<float> result(size_t(width) * height * 4);
        tbb::parallel_for(tbb::blocked_range<unsigned>(0, height), [&](const tbb::blocked_range<unsigned>& rows) {
            for (unsigned y = rows.begin(); y != rows.end(); ++y) {
                const float* in = data + size_t(height - 1 - y) * width * stride;
                float* out = &result[size_t(y) * width * 4];
                for (unsigned x = 0; x < width; ++x, in += stride, out += 4) {
                    std::copy_n(in, 3, out);
                    out[3] = 1.0f;
                }
            }
        });
        return result;
    }

    void addRenderOutputs(const std::vector<std::string>& names, unsigned width, unsigned height,
                          std::vector<Buffer>& buffers)
    {
        const moonray::rndr::RenderOutputDriver* driver = mContext.getRenderOutputDriver();
        if (!driver || names.empty()) return;

        // Shared by the RenderOutputs which come from these.
        if (driver->requiresHeatMap()) mContext.snapshotHeatMapBuffer(&mHeatMap, true, true);
        mContext.snapshotWeightBuffer(&mWeight, true, true);
        mContext.snapshotRenderBufferOdd(&mBeautyOdd, true, true);

        for (unsigned i = 0; i < driver->getNumberOfRenderOutputs(); ++i) {
            const std::string& name = driver->getRenderOutput(i)->getName();
            if (std::find(names.begin(), names.end(), name) == names.end()) continue;
            if (driver->requiresDeepBuffer(i) || driver->requiresCryptomatteBuffer(i)) continue;
            mContext.snapshotRenderOutput(&mVariable, i, &mBeauty, &mBeauty, &mHeatMap, &mWeight, &mBeautyOdd, true, true);
            const unsigned channels = floatsPerPixel(mVariable.getFormat());
            if (!channels || mVariable.getWidth() != width || mVariable.getHeight() != height) continue;
            const unsigned stride = mVariable.getSizeOfPixel() / sizeof(float);
            buffers.push_back(copyBuffer(name, reinterpret_cast<const float*>(mVariable.getData()), width, height, stride,
                                         channels));
        }
    }

    moonray::rndr::RenderContext mContext;
    std::stringstream& mInitMessages;
    Inbox& mInbox;
    const int mOutput;

    bool mInitialized = false;
    uint32_t mSyncId = 0;
    bool mRendering = false;
    bool mComplete = false;      // rendered to the end, and nothing has changed since
    bool mSentThisFrame = false;
    bool mSentComplete = false;
    unsigned mSentActivity = 0;

    uint32_t mDenoise = DENOISE_OFF;
    std::unique_ptr<moonray::denoiser::Denoiser> mDenoiser;
    std::future<std::unique_ptr<moonray::denoiser::Denoiser>> mNextDenoiser; // being made
    bool mDenoiserFailed = false;
    std::chrono::steady_clock::time_point mNextDenoise;

    scene_rdl2::fb_util::RenderBuffer mBeauty;
    scene_rdl2::fb_util::RenderBuffer mBeautyOdd;
    scene_rdl2::fb_util::PixelInfoBuffer mPixelInfo;
    scene_rdl2::fb_util::HeatMapBuffer mHeatMap;
    scene_rdl2::fb_util::FloatBuffer mWeight;
    scene_rdl2::fb_util::VariablePixelBuffer mVariable;
};

} // namespace

int main(int argc, char* argv[])
{
    // Keep the real standard output for the frames, and send anything printed to standard error.
    const int output = dupFile(1);
    dupFile2(2, 1);
    setBinary(output);
    setBinary(0);

    try {
        Logger::init();
        moonray::rndr::RenderOptions options;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const bool haveValue = i + 1 < argc;
            if (arg == "-threads" && haveValue) {
                options.setThreads(std::stoi(argv[++i]));
            } else if (arg == "-exec_mode" && haveValue) {
                options.setDesiredExecutionMode(std::string(argv[++i]));
            } else if (arg == "-dso_path" && haveValue) {
                options.setDsoPath(argv[++i]);
            } else if (arg == "-depth") {
                options.setGeneratePixelInfo(true);
            } else if (arg != "-info" && arg != "-debug") { // which the Logger reads itself
                std::cerr << "Usage : moonray_live [-threads n] [-exec_mode mode] [-dso_path path] [-depth] [-info]\n"
                             "Renders for a program which sends it a scene. It isn't meant to be run by hand.\n";
                return EXIT_FAILURE;
            }
        }

        Inbox inbox;
        std::thread([&inbox] { inbox.receive(0); }).detach();

        // The render driver must be made on the thread which starts the frames.
        moonray::rndr::initGlobalDriver(options);
        std::stringstream initMessages;
        LiveRender render(options, initMessages, inbox, output);
        render.run();
    } catch (const std::exception& e) {
        Logger::error(e.what());
        std::cerr.flush();
        // Our threads and MoonRay's are still running.
        std::_Exit(EXIT_FAILURE);
    }
}
