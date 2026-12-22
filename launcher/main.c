#include <arpa/inet.h>
#include <stdio.h>
#include <sys/socket.h>
#include <switch.h>

#define MANAGER_PORT 7777
#define URL_CAPACITY 64

static const char https_control_url[] = "https://example.com/";

static void show_lan_address(char address[INET_ADDRSTRLEN])
{
    struct in_addr ip = {0};
    Result result = nifmInitialize(NifmServiceType_User);
    if (R_FAILED(result)) {
        printf("LAN lookup: nifmInitialize failed (0x%08x)\n", (unsigned int)result);
        return;
    }

    result = nifmGetCurrentIpAddress(&ip.s_addr);
    nifmExit();
    if (R_FAILED(result)) {
        printf("LAN lookup: nifmGetCurrentIpAddress failed (0x%08x)\n",
               (unsigned int)result);
    } else if (ip.s_addr == 0 || !inet_ntop(AF_INET, &ip, address, INET_ADDRSTRLEN)) {
        printf("LAN lookup: no IPv4 address\n");
    } else {
        printf("X: LAN (%s)\n", address);
    }
}

static const char *exit_reason_name(WebExitReason reason)
{
    switch (reason) {
        case WebExitReason_ExitButton: return "exit button";
        case WebExitReason_BackButton: return "back button";
        case WebExitReason_Requested: return "exit requested";
        case WebExitReason_LastUrl: return "matched callback URL";
        case WebExitReason_ErrorDialog: return "error dialog";
        default: return "unknown";
    }
}

static Result allow_test_url(WebCommonConfig *config, const char *url)
{
    char whitelist[2 * URL_CAPACITY + 2];
    char *out = whitelist;
    *out++ = '^';
    // Of the fixed paths and hosts used by these tests, only dots need escaping.
    for (; *url; ++url) {
        if (*url == '.') {
            *out++ = '\\';
        }
        *out++ = *url;
    }
    *out++ = '$';
    *out = '\0';
    return webConfigSetWhitelist(config, whitelist);
}

static void try_url(const char *url, bool use_whitelist)
{
    WebCommonConfig config;
    WebCommonReply reply;
    WebExitReason reason;
    Result create_result = webPageCreate(&config, url);
    Result whitelist_result = 0;
    Result show_result = 0;
    Result reply_result = 0;

    if (R_SUCCEEDED(create_result) && use_whitelist) {
        whitelist_result = allow_test_url(&config, url);
    }
    if (R_SUCCEEDED(create_result) && R_SUCCEEDED(whitelist_result)) {
        show_result = webConfigShow(&config, &reply);
        if (R_SUCCEEDED(show_result)) {
            reply_result = webReplyGetExitReason(&reply, &reason);
        }
    }

    consoleInit(NULL);
    printf("Last test: %s\n", url);
    printf("Explicit whitelist: %s\n", use_whitelist ? "on" : "off");
    printf("webPageCreate: 0x%08x\n", (unsigned int)create_result);
    if (R_SUCCEEDED(create_result) && use_whitelist) {
        printf("webConfigSetWhitelist: 0x%08x\n", (unsigned int)whitelist_result);
    }
    if (R_SUCCEEDED(create_result) && R_SUCCEEDED(whitelist_result)) {
        printf("webConfigShow: 0x%08x\n", (unsigned int)show_result);
        if (R_SUCCEEDED(show_result)) {
            printf("webReplyGetExitReason: 0x%08x\n", (unsigned int)reply_result);
            if (R_SUCCEEDED(reply_result)) {
                printf("Exit reason: 0x%x (%s)\n", (unsigned int)reason,
                       exit_reason_name(reason));
            }
        }
    }
    printf("\n");
}

static void show_menu(const char *path, bool use_whitelist,
                      char lan_address[INET_ADDRSTRLEN])
{
    lan_address[0] = '\0';
    printf("WebFile Manager diagnostics\n");
    printf("Applet type: %d (0 = Application)\n", (int)appletGetAppletType());
    printf("Port: %d   Path: %s\n\n", MANAGER_PORT, path);
    printf("A: Loopback (127.0.0.1)\n");
    show_lan_address(lan_address);
    printf("L: Public HTTPS control (%s)\n", https_control_url);
    printf("Y: Switch between front page and /api/health\n");
    printf("R: Toggle explicit whitelist (%s)\nB: Quit\n", use_whitelist ? "on" : "off");
}

int main(void)
{
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    const char *path = "/api/health";
    bool use_whitelist = false;
    char lan_address[INET_ADDRSTRLEN];
    consoleInit(NULL);
    show_menu(path, use_whitelist, lan_address);
    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 pressed = padGetButtonsDown(&pad);
        if (pressed & HidNpadButton_B) {
            break;
        }
        if (pressed & (HidNpadButton_Y | HidNpadButton_R)) {
            if (pressed & HidNpadButton_Y) {
                path = path[1] == '\0' ? "/api/health" : "/";
            }
            if (pressed & HidNpadButton_R) {
                use_whitelist = !use_whitelist;
            }
            consoleClear();
            show_menu(path, use_whitelist, lan_address);
        } else if (pressed & HidNpadButton_L) {
            consoleExit(NULL);
            try_url(https_control_url, use_whitelist);
            show_menu(path, use_whitelist, lan_address);
        } else if ((pressed & HidNpadButton_A) ||
                   ((pressed & HidNpadButton_X) && lan_address[0])) {
            const char *address = pressed & HidNpadButton_A ? "127.0.0.1" : lan_address;
            char url[URL_CAPACITY];
            int length = snprintf(url, sizeof(url), "http://%s:%d%s", address,
                                  MANAGER_PORT, path);
            if (length < 0 || (size_t)length >= sizeof(url)) {
                printf("Could not format the test URL\n");
            } else {
                consoleExit(NULL);
                try_url(url, use_whitelist);
                show_menu(path, use_whitelist, lan_address);
            }
        }
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return 0;
}
