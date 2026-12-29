// Copyright (c) 2026, Gaffer[X] contributors
// SPDX-License-Identifier: Apache-2.0

#include "../ChangeWatcher.h"

#include <chrono>
#include <filesystem>
#include <map>
#include <string>
#include <thread>

namespace moonray {

// Compares the times the files were last written. A scene has few files, so this is cheap, and unlike the change
// notifications Windows has for folders, it also works for network drives.
class ChangeWatcherWindows : public ChangeWatcher
{
public:
    void watchFile(const std::string& filePath) override
    {
        mFiles.emplace(filePath, writeTime(filePath));
    }

    bool hasChanged(std::set<std::string>* changedFiles) override
    {
        bool changeOccurred = false;
        while (update(changedFiles)) {
            // Editors may write more than once, so wait until nothing changes any more.
            changeOccurred = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return changeOccurred;
    }

    void waitForChange() override
    {
        while (!hasChanged(nullptr)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }

private:
    using Time = std::filesystem::file_time_type;

    // The earliest time if there is no such file
    static Time writeTime(const std::string& filePath)
    {
        std::error_code error;
        const Time time = std::filesystem::last_write_time(filePath, error);
        return error ? Time::min() : time;
    }

    bool update(std::set<std::string>* changedFiles)
    {
        bool changeOccurred = false;
        for (auto& [filePath, time] : mFiles) {
            const Time current = writeTime(filePath);
            // Editors may remove a file for a moment while saving it, which isn't a change yet.
            if (current == time || current == Time::min()) {
                continue;
            }
            time = current;
            changeOccurred = true;
            if (changedFiles) {
                changedFiles->insert(filePath);
            }
        }
        return changeOccurred;
    }

    std::map<std::string, Time> mFiles;
};

ChangeWatcher*
ChangeWatcher::CreateChangeWatcher()
{
    return new ChangeWatcherWindows();
}

} // namespace moonray
