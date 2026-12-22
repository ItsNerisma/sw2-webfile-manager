#include <stdio.h>
#include <stdlib.h>

#include "platform.h"
#include "server.h"

void platHostSetRoot(const char* root);
void platHostSetRoVolumeRoot(int vol, const char* root);

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <root-dir> <port>\n", argv[0]);
        return 2;
    }
    platHostSetRoot(argv[1]);
    // Optional directories standing in for the read-only console volumes. The
    // indices match PlatRoVolume: 0 USER, 1 System, 2 content(System),
    // 3 content(User). Absent, a volume reports unavailable, like a console
    // that cannot open the partition.
    platHostSetRoVolumeRoot(0, getenv("WEBFILE_INTERNAL_ROOT"));
    platHostSetRoVolumeRoot(1, getenv("WEBFILE_SYSTEM_ROOT"));
    platHostSetRoVolumeRoot(2, getenv("WEBFILE_CONTENT_SYS_ROOT"));
    platHostSetRoVolumeRoot(3, getenv("WEBFILE_CONTENT_USER_ROOT"));
    uint32_t fsInitRc = 0;
    if (!platFsInit(&fsInitRc)) {
        fprintf(stderr, "host root is not usable (raw=%u)\n",
                (unsigned)fsInitRc);
        return 1;
    }
    char* end = NULL;
    const long port = strtol(argv[2], &end, 10);
    if (end == argv[2] || *end != '\0' || port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[2]);
        return 2;
    }
    const char* launchPortText = getenv("WEBFILE_LAUNCH_PORT");
    if (launchPortText != NULL && *launchPortText != '\0') {
        char* launchEnd = NULL;
        const long launchPort = strtol(launchPortText, &launchEnd, 10);
        if (launchEnd == launchPortText || *launchEnd != '\0' ||
            launchPort <= 0 || launchPort > 65535) {
            fprintf(stderr, "invalid launch port: %s\n", launchPortText);
            return 2;
        }
        serverSetLauncherPort((uint16_t)launchPort);
    }
    printf("host server on 127.0.0.1:%ld root=%s\n", port, argv[1]);
    fflush(stdout);
    return serverRun((uint16_t)port, fsInitRc);
}
