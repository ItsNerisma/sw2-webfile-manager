#include <stdio.h>
#include <sys/stat.h>
#include <switch.h>
#include <switch/applets/libapplet.h>

/* The Web Applet refuses localhost, 127.0.0.1 and the console's own LAN
 * address. 0.0.0.0 reaches the manager's INADDR_ANY listener without matching
 * that block list. */
static const char manager_url[] = "http://0.0.0.0:7777/";
static const char whitelist_pattern[] = "^http://0\\.0\\.0\\.0:7777/.*$";
/* The plugin keeps its own logs in the same folder. */
static const char app_dir[] = "sdmc:/switch/sw2-webfile-manager";
static const char logs_dir[] = "sdmc:/switch/sw2-webfile-manager/logs";
static const char launcher_log_path[] =
    "sdmc:/switch/sw2-webfile-manager/logs/launcher.log";

static void log_attempt(const char *url, Result create_result,
                        Result whitelist_result, Result show_result,
                        int applet_reason)
{
    /* Either folder may already exist. If one cannot be created, fopen fails
     * and the launch continues without a log. */
    (void)mkdir(app_dir, 0777);
    (void)mkdir(logs_dir, 0777);
    FILE *file = fopen(launcher_log_path, "a");
    if (!file) {
        return;
    }
    fprintf(file,
            "url=%s create=0x%08x whitelist_rc=0x%08x show=0x%08x "
            "applet_reason=%d\n",
            url, (unsigned int)create_result,
            (unsigned int)whitelist_result, (unsigned int)show_result,
            applet_reason);
    fclose(file);
}

/* Diagnostic copy of libnx's webConfigShow launch path that also reports the
 * library applet's exit reason. */
static Result debug_show(WebCommonConfig *config, int *out_applet_reason)
{
    AppletHolder *holder = &config->holder;
    Result rc = appletCreateLibraryApplet(holder, config->appletid,
                                          LibAppletMode_AllForeground);
    LibAppletArgs commonargs;
    if (R_SUCCEEDED(rc)) {
        libappletArgsCreate(&commonargs, config->version);
        rc = libappletArgsPush(&commonargs, holder);
    }
    if (R_SUCCEEDED(rc)) {
        rc = libappletPushInData(holder, &config->arg, sizeof(config->arg));
    }
    if (R_SUCCEEDED(rc)) {
        rc = appletHolderStart(holder);
    }
    if (R_SUCCEEDED(rc)) {
        appletHolderJoin(holder);
        *out_applet_reason = (int)appletHolderGetExitReason(holder);
    }
    appletHolderClose(holder);
    return rc;
}

static void show_error(Result create_result, Result whitelist_result,
                       Result show_result, int applet_reason)
{
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    consoleInit(NULL);
    printf("WebFile Manager could not open the Web Applet.\n\n");
    printf("webPageCreate: 0x%08x\n", (unsigned int)create_result);
    if (R_SUCCEEDED(create_result)) {
        printf("webConfigSetWhitelist: 0x%08x\n",
               (unsigned int)whitelist_result);
    }
    if (R_SUCCEEDED(create_result) && R_SUCCEEDED(whitelist_result)) {
        printf("webConfigShow: 0x%08x\n", (unsigned int)show_result);
        printf("Applet exit reason: %d\n", applet_reason);
    }
    printf("\nPress B to exit.\n");
    consoleUpdate(NULL);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B) {
            break;
        }
        svcSleepThread(16000000ull);
    }
    consoleExit(NULL);
}

int main(void)
{
    WebCommonConfig config;
    Result create_result = webPageCreate(&config, manager_url);
    Result whitelist_result = 0;
    Result show_result = 0;
    int applet_reason = -1;

    if (R_SUCCEEDED(create_result)) {
        whitelist_result = webConfigSetWhitelist(&config,
                                                 whitelist_pattern);
    }
    if (R_SUCCEEDED(create_result) && R_SUCCEEDED(whitelist_result)) {
        show_result = debug_show(&config, &applet_reason);
    }

    log_attempt(manager_url, create_result, whitelist_result, show_result,
                applet_reason);
    if (R_FAILED(create_result) || R_FAILED(whitelist_result) ||
        R_FAILED(show_result)) {
        show_error(create_result, whitelist_result, show_result,
                   applet_reason);
    }
    return 0;
}
