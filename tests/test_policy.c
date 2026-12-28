#include <stdio.h>
#include <string.h>

#include "policy.h"

static int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,   \
                    #condition);                                               \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void testValidatePath(void) {
    CHECK(policyValidatePath("/") == POLICY_OK);
    CHECK(policyValidatePath("/nso") == POLICY_OK);
    CHECK(policyValidatePath("/nso/hello.nso") == POLICY_OK);
    CHECK(policyValidatePath("/folder name/file.txt") == POLICY_OK);
    CHECK(policyValidatePath(NULL) == POLICY_ERR_NOT_ABSOLUTE);
    CHECK(policyValidatePath("nso") == POLICY_ERR_NOT_ABSOLUTE);
    CHECK(policyValidatePath("") == POLICY_ERR_NOT_ABSOLUTE);
    CHECK(policyValidatePath("/a//b") == POLICY_ERR_EMPTY_COMPONENT);
    CHECK(policyValidatePath("/a/") == POLICY_ERR_EMPTY_COMPONENT);
    CHECK(policyValidatePath("/.") == POLICY_ERR_DOT_COMPONENT);
    CHECK(policyValidatePath("/a/..") == POLICY_ERR_DOT_COMPONENT);
    CHECK(policyValidatePath("/a.") == POLICY_ERR_TRAILING_DOT_SPACE);
    CHECK(policyValidatePath("/a ") == POLICY_ERR_TRAILING_DOT_SPACE);
    CHECK(policyValidatePath("/a\\b") == POLICY_ERR_INVALID_CHAR);
    CHECK(policyValidatePath("/a\x01" "b") == POLICY_ERR_INVALID_CHAR);
    CHECK(policyValidatePath("/main.") == POLICY_ERR_TRAILING_DOT_SPACE);
    CHECK(policyValidatePath("/main ") == POLICY_ERR_TRAILING_DOT_SPACE);

    char longPath[POLICY_PATH_MAX + 8];
    memset(longPath, 'a', sizeof(longPath));
    longPath[0] = '/';
    longPath[sizeof(longPath) - 1] = '\0';
    CHECK(policyValidatePath(longPath) == POLICY_ERR_TOO_LONG);

    char longComponent[300];
    memset(longComponent, 'b', sizeof(longComponent));
    longComponent[0] = '/';
    longComponent[260] = '\0';
    CHECK(policyValidatePath(longComponent) == POLICY_ERR_TOO_LONG);
}

static void testValidateName(void) {
    CHECK(policyValidateName("hello.nso") == POLICY_OK);
    CHECK(policyValidateName("") == POLICY_ERR_EMPTY_COMPONENT);
    CHECK(policyValidateName(".") == POLICY_ERR_DOT_COMPONENT);
    CHECK(policyValidateName("..") == POLICY_ERR_DOT_COMPONENT);
    CHECK(policyValidateName("a/b") == POLICY_ERR_INVALID_CHAR);
    CHECK(policyValidateName("main.") == POLICY_ERR_TRAILING_DOT_SPACE);
    CHECK(policyValidateName("a\\b") == POLICY_ERR_INVALID_CHAR);
    CHECK(policyValidateName(NULL) == POLICY_ERR_INVALID_NAME);
}

static void testJoinAndParent(void) {
    char out[POLICY_PATH_MAX];
    CHECK(policyJoin("/", "nso", out, sizeof(out)));
    CHECK(strcmp(out, "/nso") == 0);
    CHECK(policyJoin("/nso", "x.nso", out, sizeof(out)));
    CHECK(strcmp(out, "/nso/x.nso") == 0);
    CHECK(!policyJoin("/", "..", out, sizeof(out)));
    CHECK(!policyJoin("/", "a/b", out, sizeof(out)));
    CHECK(!policyJoin("relative", "x", out, sizeof(out)));
    CHECK(!policyJoin("/", "hello", out, 4));

    policyParent("/a/b", out, sizeof(out));
    CHECK(strcmp(out, "/a") == 0);
    policyParent("/a", out, sizeof(out));
    CHECK(strcmp(out, "/") == 0);
    policyParent("/", out, sizeof(out));
    CHECK(strcmp(out, "/") == 0);
    CHECK(strcmp(policyBaseName("/a/b"), "b") == 0);
    CHECK(strcmp(policyBaseName("/"), "") == 0);
}

static void testPolicy(void) {
    CHECK(policyIsProtectedRootName("main"));
    CHECK(policyIsProtectedRootName("MAIN"));
    CHECK(policyIsProtectedRootName("main.npdm"));
    CHECK(policyIsProtectedRootName("Main.NPDM"));
    CHECK(!policyIsProtectedRootName("main2"));
    CHECK(!policyIsProtectedRootName("nso"));

    CHECK(policyIsHidden("/.webfile-manager"));
    CHECK(policyIsHidden("/.webfile-manager/upload.tmp"));
    CHECK(policyIsHidden("/.WEBFILE-MANAGER/x"));
    CHECK(!policyIsHidden("/Nintendo"));
    CHECK(!policyIsHidden("/Nintendo/Album"));
    CHECK(!policyIsHidden("/Nintendo/album/photo.jpg"));
    CHECK(policyIsHidden("/Nintendo/Contents"));
    CHECK(policyIsHidden("/Nintendo/Contents/x"));
    CHECK(policyIsHidden("/Nintendo/save"));
    CHECK(policyIsHidden("/Nintendo/other"));
    CHECK(!policyIsHidden("/foo/Nintendo"));
    CHECK(policyIsHidden("/../main"));

    CHECK(!policyCanWrite("/"));
    CHECK(!policyCanWrite("/kaihen"));
    CHECK(!policyCanCreateIn("/KaiHen/plugins"));
    CHECK(!policyCanWrite("/KAIHEN/plugins/test.nso"));
    CHECK(!policyCanLaunchNso("/kaihen/plugins/test.nso"));
    CHECK(policyCanViewText("/kaihen/plugin-status.txt"));
    CHECK(policyCanWrite("/kaihen-backup"));
    CHECK(!policyCanWrite("/main"));
    CHECK(!policyCanWrite("/MAIN"));
    CHECK(!policyCanWrite("/main/child"));
    CHECK(!policyCanWrite("/main.npdm"));
    CHECK(!policyCanWrite("/Nintendo"));
    CHECK(!policyCanWrite("/Nintendo/Album"));
    CHECK(!policyCanWrite("/Nintendo/Album/photo.jpg"));
    CHECK(!policyCanWrite("/.webfile-manager/x"));
    CHECK(policyCanWrite("/nso"));
    CHECK(policyCanWrite("/nso/hello.nso"));
    CHECK(policyCanWrite("/foo/Nintendo"));
    CHECK(policyCanWrite("/main2"));
    CHECK(!policyCanWrite("/main."));
    CHECK(!policyCanWrite("/a//b"));

    CHECK(policyCanDownload("/nso/hello.nso"));
    CHECK(policyCanDownload("/main"));
    CHECK(policyCanDownload("/main.npdm"));
    CHECK(policyCanDownload("/Nintendo/Album/photo.jpg") == false);
    CHECK(policyCanDownload("/Nintendo/Contents/x") == false);
    CHECK(policyCanDownload("/.webfile-manager/journal") == false);

    CHECK(policyCanViewText("/nso/notes.txt"));
    CHECK(policyCanViewText("/NOTES.TXT"));
    CHECK(policyCanViewText("/logs/server.log"));
    CHECK(policyCanViewText("/SERVER.LOG"));
    CHECK(policyCanViewText("/logs/server.log.1"));
    CHECK(!policyCanViewText("/Nintendo/Album/server.log"));
    CHECK(policyCanViewText("/nso/notes.md"));
    CHECK(policyCanViewText("/settings.ini"));
    CHECK(policyCanViewText("/.config"));
    CHECK(policyCanViewText("/game/main"));
    CHECK(!policyCanViewText("/main"));
    CHECK(!policyCanViewText("/main.npdm"));
    CHECK(!policyCanViewText("/module.NsO"));
    CHECK(!policyCanViewText("/module.NRO"));
    CHECK(!policyCanViewText("/game.bin"));
    CHECK(!policyCanViewText("/app.elf"));
    CHECK(policyCanViewText("/nso/txt"));
    CHECK(policyCanViewText("/v1.0/README"));
    CHECK(!policyCanViewText("/"));
    CHECK(!policyCanViewText("/Nintendo/Album/README"));
    CHECK(!policyCanViewText("/.webfile-manager/README"));
    CHECK(!policyCanViewText("/Nintendo/Album/notes.txt"));
    CHECK(!policyCanViewText("/.webfile-manager/notes.txt"));
    CHECK(policyCanLaunchNso("/nso/hello.nso"));
    CHECK(policyCanLaunchNso("/NSO/HELLO.NSO"));
    CHECK(!policyCanLaunchNso("/nso/hello.nro"));
    CHECK(!policyCanLaunchNso("/nso/nso"));
    CHECK(!policyCanLaunchNso("/Nintendo/Album/hello.nso"));
    CHECK(!policyCanLaunchNso("/.webfile-manager/hello.nso"));
    CHECK(!policyCanLaunchNso("/main"));

    CHECK(policyCanCreateIn("/"));
    CHECK(policyCanCreateIn("/nso"));
    CHECK(!policyCanCreateIn("/Nintendo"));
    CHECK(!policyCanCreateIn("/Nintendo/Album"));
    CHECK(!policyCanCreateIn("/main"));
    CHECK(!policyCanCreateIn("relative"));
}

int main(void) {
    testValidatePath();
    testValidateName();
    testJoinAndParent();
    testPolicy();
    if (g_failures != 0) {
        fprintf(stderr, "test_policy: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_policy: ok\n");
    return 0;
}
