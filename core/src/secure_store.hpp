// SPDX-License-Identifier: GPL-3.0-or-later
// Small secret files (NVIDIA login, active session ID). Windows seals them with DPAPI for this
// user and app; elsewhere they are plain files only the owner can read.
#pragma once
#include <cstddef>
#include <vector>
namespace opennow::secureStore {
bool write(const char* path, const void* data, std::size_t size) noexcept;
// False when missing, unreadable, not ours to unseal, or larger than limit.
bool read(const char* path, std::vector<unsigned char>& out, std::size_t limit) noexcept;
// True when the file no longer exists.
bool remove(const char* path) noexcept;
}
