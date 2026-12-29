#include "startup_notification.h"

#include <stdio.h>
#include <string.h>

#include "notify.h"
#include "sw2log.h"

#define ICON_SIZE_PX 40u

// launcher/icon.jpg as raw RGBA8, at the size the library draws. Decoding the
// JPEG here would add a decoder to the plugin.
static const uint8_t g_icon[] = {
#embed "notification-icon-40x40.rgba"
};
_Static_assert(sizeof(g_icon) == ICON_SIZE_PX * ICON_SIZE_PX * 4,
               "The icon must be square RGBA8");

static void logMessage(const char* message) {
    logLine("%s", message);
}

void startupNotificationShow(uint32_t address, uint16_t port) {
    uint8_t ip[4];
    memcpy(ip, &address, sizeof(ip));
    char text[sizeof("Listening on 255.255.255.255:65535")];
    (void)snprintf(text, sizeof(text), "Listening on %u.%u.%u.%u:%u",
                   (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2],
                   (unsigned)ip[3], (unsigned)port);

    notifySetLogger(logMessage, false);
    // The library logs why its thread could not start.
    if (!notifyInitialize()) {
        return;
    }
    const NotifyId id = notifyShow(&(Notification){
        .title = "Web File Manager",
        .text = text,
        .icon_rgba = g_icon,
        .icon_size_px = ICON_SIZE_PX,
    });
    if (id == 0) {
        logLine("notify: startup notification refused");
    }
}

void startupNotificationExit(void) {
    notifyExit();
}
