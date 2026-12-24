// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform.h"
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <share.h>
#else
#include <sys/random.h>
#include <unistd.h>
#endif
namespace {
std::mutex pathMutex, logMutex;
std::string storageRoot = ".", assetRoot = ".";
std::map<std::string, std::string> storageFiles, assetFiles; // node based: returned pointers stay valid
std::FILE* logFile = nullptr;
bool logStderr = false;
unsigned long long logStart = 0;
const char* resolve(std::map<std::string, std::string>& cache, const std::string& root, const char* name) {
    std::lock_guard lock(pathMutex);
    auto& entry = cache[name];
    if (entry.empty()) entry = root + "/" + name;
    return entry.c_str();
}
}
extern "C" {
unsigned long long opennow_clock_us(void) {
    using namespace std::chrono;
    return static_cast<unsigned long long>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}
int opennow_entropy(void* out, size_t size) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -1;
#else
    auto* bytes = static_cast<unsigned char*>(out);
    while (size) {
        const size_t step = size < 256 ? size : 256; // getentropy's limit
        if (getentropy(bytes, step) != 0) return -1;
        bytes += step; size -= step;
    }
    return 0;
#endif
}
void opennow_set_paths(const char* storage, const char* assets) { storageRoot = storage; assetRoot = assets; }
void opennow_close_log(void) {
    std::lock_guard lock(logMutex);
    if(logFile)std::fclose(logFile);
    logFile=nullptr;logStderr=false;
}
void opennow_open_log(const char* name, int also_stderr) {
    const std::string path = storageRoot + "/" + name, previous = path + ".prev";
    std::lock_guard lock(logMutex);
    if (logFile) std::fclose(logFile);
    // Keep enough history to investigate a crash after several restarts.
    const auto older=previous+"2",oldest=previous+"3";
    std::remove(oldest.c_str());
    std::rename(older.c_str(),oldest.c_str());
    std::rename(previous.c_str(),older.c_str());
    std::rename(path.c_str(), previous.c_str());
#ifdef _WIN32
    logFile = _fsopen(path.c_str(), "wb", _SH_DENYNO); // Device Portal can download it while the app runs
#else
    logFile = std::fopen(path.c_str(), "wb");
#endif
    logStderr = also_stderr != 0;
    logStart = opennow_clock_us();
}
void opennow_fatal_note(const char* line) {
    // The crashed thread may hold the lock. A mixed-up line is better than none.
    const bool locked = logMutex.try_lock();
    if (logFile) { std::fprintf(logFile, "FATAL %s\n", line); std::fflush(logFile); }
    if (logStderr) std::fprintf(stderr, "FATAL %s\n", line);
    if (locked) logMutex.unlock();
}
void opennow_media_note(const char* line) {
    if (!line) return;
    std::lock_guard lock(logMutex);
    const double at = static_cast<double>(opennow_clock_us() - logStart) / 1e6;
    if (logFile) { std::fprintf(logFile, "%9.3f %s\n", at, line); std::fflush(logFile); }
    if (logStderr) std::fprintf(stderr, "%9.3f %s\n", at, line);
#ifdef _WIN32
    OutputDebugStringA(line); OutputDebugStringA("\n");
#endif
}
const char* opennow_storage_root(void) { return storageRoot.c_str(); }
const char* opennow_storage_file(const char* name) { return resolve(storageFiles, storageRoot, name); }
const char* opennow_app_file(const char* name) { return resolve(assetFiles, assetRoot, name); }
void opennow_raise_thread_priority(int level) {
#ifdef _WIN32
    const int prio = level >= 2 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
    SetThreadPriority(GetCurrentThread(), prio);
#else
    (void)level;
#endif
}
}

// libpeer's logger (LOG_REDIRECT). Warnings and errors only; see LOG_LEVEL in CMakeLists.txt.
#include <cstdarg>
extern "C" void peer_log(char* level, const char* file, int line, const char* format, ...) {
    char text[384], note[512];
    va_list args; va_start(args, format); std::vsnprintf(text, sizeof(text), format, args); va_end(args);
    const char* name = file;
    for (const char* p = file; *p; ++p) if (*p == '/' || *p == '\\') name = p + 1;
    std::snprintf(note, sizeof(note), "PEER %s %s:%d %s", level, name, line, text);
    opennow_media_note(note);
}
