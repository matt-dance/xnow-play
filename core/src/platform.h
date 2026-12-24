/* SPDX-License-Identifier: GPL-3.0-or-later
 * The few things the portable core needs from a host: a clock, entropy, a log and file locations. */
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Monotonic microseconds. */
unsigned long long opennow_clock_us(void);
/* 0 on success. Never returns partial or weak entropy. */
int opennow_entropy(void* out, size_t size);
/* Appends one line to the log. Callers must not pass tokens, addresses or account data. */
void opennow_media_note(const char* line);
void opennow_fatal_note(const char* line); // from a crash handler: never waits for the log
/* Call once at startup, before any other thread runs. storage must already exist. */
void opennow_set_paths(const char* storage, const char* assets);
/* Opens storage/name for the log, keeping name.prev, name.prev2 and name.prev3. */
void opennow_open_log(const char* name, int also_stderr);
void opennow_close_log(void);
/* Best-effort priority boost for real-time media/network threads (1 = above normal, 2 = highest). */
void opennow_raise_thread_priority(int level);
const char* opennow_storage_root(void);
const char* opennow_storage_file(const char* name);
const char* opennow_app_file(const char* name);
#ifdef __cplusplus
}
#endif
#define OPENNOW_STORAGE_ROOT opennow_storage_root()
#define OPENNOW_CACERT_PATH opennow_app_file("cacert.pem")
