// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

//

#include "ProcessStats.h"

#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach_time.h>
#endif 
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

namespace {

// GetProcessTimes() counts in units of 100 nanoseconds
constexpr int64 sTicksPerSecond = 10000000;

int64
toInt64(const FILETIME& t)
{
    return (static_cast<int64>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

} // namespace
#endif

namespace moonray {

namespace util {

int64
ProcessUtilization::getUserSeconds(const ProcessUtilization &start) const
{
#ifdef __APPLE__
    return (this->userTime - start.userTime) / 1E9; // Nano to Sec
#elif defined(_WIN32)
    return (this->userTime - start.userTime) / sTicksPerSecond;
#else
    return (this->userTime - start.userTime) / sysconf(_SC_CLK_TCK);
#endif 
}

int64
ProcessUtilization::getSystemSeconds(const ProcessUtilization &start) const
{
#ifdef __APPLE__
    return (this->systemTime - start.systemTime) / 1E9; // Nano to Sec
#elif defined(_WIN32)
    return (this->systemTime - start.systemTime) / sTicksPerSecond;
#else
    return (this->systemTime - start.systemTime) / sysconf(_SC_CLK_TCK);
#endif 
}

ProcessStats::ProcessStats()
{
#if defined(__APPLE__) || defined(_WIN32)
    // Don't need to try to open /proc
#else
    mStatmFile.open("/proc/self/statm");
    mIOStatFile.open("/proc/self/io");
    mProcStatFile.open("/proc/self/stat");
#endif
}


int64
ProcessStats::getBytesRead() const
{
    std::string inStr;
    int64  bytesRead = 0;

#ifdef __APPLE__

    // TODO: figure a way to gets the process bytes read

#elif defined(_WIN32)

    IO_COUNTERS counters;
    if (GetProcessIoCounters(GetCurrentProcess(), &counters)) {
        bytesRead = static_cast<int64>(counters.ReadTransferCount);
    }

#else
    mReadIOMutex.lock();
    if(mIOStatFile.good()) {
        mIOStatFile >> inStr >> bytesRead;
        //reset file pointer for later reads
        mIOStatFile.seekg(std::ios_base::beg);
    } else {
        //  sometimes we lose the file handle so
        //  close it and try to reopen for the next query.
        mIOStatFile.close();
        mIOStatFile.open("/proc/self/io");
    }
    mReadIOMutex.unlock();
#endif

    return bytesRead;

}

int64
ProcessStats::getProcessMemory() const
{
    int64 currentMemoryUsage = 0;

#ifdef __APPLE__

    pid_t pid;
    struct proc_taskinfo info;
    int size;

    mMemoryReadMutex.lock();
    pid = getpid();

    size = proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &info, sizeof(info));
    if (size == PROC_PIDTASKINFO_SIZE) {
        currentMemoryUsage = info.pti_resident_size; // Already in bytes
    }
    mMemoryReadMutex.unlock();

#elif defined(_WIN32)

    PROCESS_MEMORY_COUNTERS counters;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        currentMemoryUsage = static_cast<int64>(counters.WorkingSetSize);
    }

#else

    mMemoryReadMutex.lock();
    if(mStatmFile.good()) {
        int64 memorySize = 0;
        int64 memoryResident = 0;
        int64 memoryShared = 0;
        //sometimes the OS is writing to the file
        try {
            mStatmFile >> memorySize >> memoryResident >> memoryShared;
        } catch( std::ios_base::failure f ) {
            scene_rdl2::logging::Logger::error(f.what());
        }
        currentMemoryUsage = memoryResident * sysconf(_SC_PAGE_SIZE);
        //reset file pointer for later reads
        mStatmFile.seekg(std::ios_base::beg);
    } else {
        //  sometimes we lose the file handle so
        //  close it and try to reopen for the next query.
        mStatmFile.close();
        mStatmFile.open("/proc/self/statm");
    }
    mMemoryReadMutex.unlock();

#endif
    return currentMemoryUsage;
}


ProcessUtilization
ProcessStats::getProcessUtilization() const
{

    ProcessUtilization result;
    std::string inStr;

#ifdef __APPLE__

    pid_t pid;
    struct proc_taskinfo info;
    int size;
    mach_timebase_info_data_t timebase_info = {0};
        
    mach_timebase_info(&timebase_info);

    mSystemUtilMutex.lock();
    pid = getpid();

    size = proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &info, sizeof(info));
    if (size == PROC_PIDTASKINFO_SIZE) {
        result.userTime = (info.pti_total_user) * timebase_info.numer / timebase_info.denom; // Nanosecs
        result.systemTime = (info.pti_total_system) * timebase_info.numer / timebase_info.denom; // Nanosecs
    }
    mSystemUtilMutex.unlock();

#elif defined(_WIN32)

    FILETIME creation, exit, kernel, user;
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        result.userTime = toInt64(user);
        result.systemTime = toInt64(kernel);
    } else {
        result.userTime = result.systemTime = 0;
    }

#else

    mSystemUtilMutex.lock();
    if(mProcStatFile.good()) {
        mProcStatFile >> inStr;  //1
        mProcStatFile >> inStr;  //2
        mProcStatFile >> inStr;  //3
        mProcStatFile >> inStr;  //4
        mProcStatFile >> inStr;  //5
        mProcStatFile >> inStr;  //6
        mProcStatFile >> inStr;  //7
        mProcStatFile >> inStr;  //8
        mProcStatFile >> inStr;  //9
        mProcStatFile >> inStr;  //10
        mProcStatFile >> inStr;  //11
        mProcStatFile >> inStr;  //12
        mProcStatFile >> inStr;  //13
        mProcStatFile >> result.userTime;  //14
        mProcStatFile >> result.systemTime;  //15

        //reset file pointer for later reads
        mProcStatFile.seekg(std::ios_base::beg);
    } else {
        //  sometimes we lose the file handle so
        //  close it and try to reopen for the next query.
        mProcStatFile.close();
        mProcStatFile.open("/proc/self/stat");
    }
    mSystemUtilMutex.unlock();
#endif

    return result;

}


} //util
} //moonray


