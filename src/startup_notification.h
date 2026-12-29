#pragma once

#include <stdint.h>

// Shows the address to open in a browser. A ServerReadyCallback: address is an
// IPv4 address in network byte order. Failures only reach the log.
void startupNotificationShow(uint32_t address, uint16_t port);

// Stops the notification library. Call it before pluginRuntimeExit.
void startupNotificationExit(void);
