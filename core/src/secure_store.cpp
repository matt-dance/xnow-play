// SPDX-License-Identifier: GPL-3.0-or-later
#include "secure_store.hpp"
#include "platform.h"
#include "gfn.hpp"
#include <cerrno>
#include <cstdio>
#include <string>
#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace opennow::secureStore {
namespace {
bool writeAll(std::FILE* file, const void* data, std::size_t size) noexcept {
    const bool ok = std::fwrite(data, 1, size, file) == size && std::fflush(file) == 0;
#ifndef _WIN32
    if (ok) ::fsync(::fileno(file));
#endif
    return std::fclose(file) == 0 && ok;
}
}
bool write(const char* path, const void* data, std::size_t size) noexcept try {
    const std::string temporary = std::string(path) + ".tmp";
#ifdef _WIN32
    DATA_BLOB plain{static_cast<DWORD>(size), static_cast<BYTE*>(const_cast<void*>(data))}, sealed{};
    if (!CryptProtectData(&plain, L"OpenNOW", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) {
        char note[96]; std::snprintf(note, sizeof(note), "STORE seal failed error=%lu; nothing saved", GetLastError());
        opennow_media_note(note); return false; // never fall back to plain text
    }
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    const bool ok = file && writeAll(file, sealed.pbData, sealed.cbData);
    LocalFree(sealed.pbData);
    const std::wstring from(temporary.begin(), temporary.end()), to(path, path + std::char_traits<char>::length(path));
    if (ok && MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
#else
    ::unlink(temporary.c_str());
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    std::FILE* file = fd < 0 ? nullptr : ::fdopen(fd, "wb");
    if (!file && fd >= 0) ::close(fd);
    if (file && writeAll(file, data, size) && std::rename(temporary.c_str(), path) == 0) return true;
#endif
    std::remove(temporary.c_str());
    return false;
} catch (...) { return false; }
bool read(const char* path, std::vector<unsigned char>& out, std::size_t limit) noexcept try {
    out.clear();
    std::FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    std::vector<unsigned char> bytes(limit + 4097); // room for the DPAPI envelope, plus one to detect excess
    const std::size_t size = std::fread(bytes.data(), 1, bytes.size(), file);
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed || !size || size == bytes.size()) { secureErase(bytes.data(), bytes.size()); return false; }
#ifdef _WIN32
    DATA_BLOB sealed{static_cast<DWORD>(size), bytes.data()}, plain{};
    if (!CryptUnprotectData(&sealed, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return false;
    if (plain.cbData <= limit) out.assign(plain.pbData, plain.pbData + plain.cbData);
    secureErase(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
#else
    if (size <= limit) out.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
    secureErase(bytes.data(), bytes.size());
#endif
    return !out.empty();
} catch (...) { return false; }
bool remove(const char* path) noexcept { return std::remove(path) == 0 || errno == ENOENT; }
}
