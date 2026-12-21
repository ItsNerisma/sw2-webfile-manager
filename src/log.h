#pragma once

// The deployed NSO name names the SD log folder:
// /sw2-webfile-manager/logs/YYYY-MM-DD.log.
#ifndef LOG_NSO_NAME
#define LOG_NSO_NAME "sw2-webfile-manager"
#endif

// Opens the clock and SD sessions early. logLine() does the same lazily, so a
// program can skip logInitialize(). Failures are ignored: logging never
// changes the caller's outcome.
void logInitialize(void);

// Appends one formatted line to /<LOG_NSO_NAME>/logs/YYYY-MM-DD.log (UTC):
// "[YYYY-MM-DDTHH:MM:SSZ] message\n". A message longer than the 512-byte
// buffer is truncated. Lines on the same UTC day append to the same file and
// a day change opens the next file; old files are never deleted. A missing
// clock or a failed SD write drops the line silently. Calls from several
// threads are serialized.
#if defined(__GNUC__)
void logLine(const char* format, ...) __attribute__((format(printf, 1, 2)));
#else
void logLine(const char* format, ...);
#endif

// Closes the SD, clock and service sessions opened by this module. Safe to
// call when nothing was opened.
void logClose(void);
