#pragma once

#include <stdint.h>

// Returns the name of a game, or NULL when it is unknown. The console's own
// metadata comes first, then a built-in list for games no longer installed.
// The string stays valid until the next call. Call titlesRelease after a batch.
const char* titleName(uint64_t applicationId);
void titlesRelease(void);
