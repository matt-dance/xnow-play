// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Static labels only. The crash handler reads its own thread without taking a lock.
namespace diagnostics {
inline thread_local const char* volatile phase="background";
}
