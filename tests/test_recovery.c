// Drive the real HTTP loop with a virtual clock and scripted network samples.
// Listener, accept and client I/O stay on the host's loopback interface.
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "platform.h"
#include "server.h"

static uint64_t nowMs;
static unsigned listens;
static struct sockaddr_in local;
static int client = -1;
static PlatNetSample sample = {.address = 1, .watchingEvents = true};
static bool monitor = true;
static bool startOffline;
static unsigned readyCalls;
static uint32_t readyAddress;

uint64_t testNowMs(void) {
    return nowMs;
}

bool testNetSample(PlatNetSample* out) {
    *out = sample;
    sample.stateChanged = false;
    return monitor;
}

int testListen(uint16_t port, int* error) {
    assert(port == 0);
    const int fd = platListen(ntohs(local.sin_port), error);
    assert(fd >= 0);
    socklen_t size = sizeof(local);
    assert(getsockname(fd, (struct sockaddr*)&local, &size) == 0);
    assert(local.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    listens++;
    return fd;
}

static void countReady(uint32_t address, uint16_t port) {
    (void)port; // The test listens on an ephemeral port that serverRun ignores.
    readyCalls++;
    readyAddress = address;
}

static void sendText(const char* text) {
    const size_t length = strlen(text);
    assert(send(client, text, length, 0) == (ssize_t)length);
}

static void startRequest(void) {
    client = socket(AF_INET, SOCK_STREAM, 0);
    assert(client >= 0);
    assert(connect(client, (struct sockaddr*)&local, sizeof(local)) == 0);
    sendText("GET /api/health HTTP/1.1\r\nHost: localhost\r\n");
}

static void checkResponse(const char* watch, unsigned refreshes) {
    char response[2048] = {0};
    size_t used = 0;
    for (;;) {
        assert(used < sizeof(response) - 1);
        ssize_t got = recv(client, response + used, sizeof(response) - used - 1, 0);
        assert(got >= 0);
        if (got == 0) {
            break;
        }
        used += (size_t)got;
    }
    char expected[96];
    int length = snprintf(expected, sizeof(expected),
                          "\"networkWatch\":\"%s\",\"networkRefreshes\":%u,",
                          watch, refreshes);
    assert(length > 0 && (size_t)length < sizeof(expected));
    assert(strstr(response, "200 OK") && strstr(response, expected));
    assert(strstr(response, "\"listenFailures\":0"));
    close(client);
    client = -1;
}

// The server listens without an address first, then Wi-Fi connects.
static int pollOfflineStart(int timeoutMs) {
    static unsigned step;
    switch (step++) {
    case 0:
        assert(listens == 1 && readyCalls == 0);
        sample.address = 7;
        nowMs += timeoutMs;
        return 0;
    default:
        assert(listens == 2 && readyCalls == 1 && readyAddress == 7);
        exit(0);
    }
}

int testPoll(struct pollfd* fds, size_t count, int timeoutMs) {
    static unsigned step;
    assert(timeoutMs > 0 && timeoutMs <= 1000);
    if (startOffline) {
        return pollOfflineStart(timeoutMs);
    }
    switch (step++) {
    case 0:
        assert(listens == 1);
        assert(readyCalls == 1 && readyAddress == 1);
        startRequest();
        break;
    case 1:
        break; // Read the incomplete header before losing the link.
    case 2:
        sample.address = 0;
        sample.stateChanged = true;
        nowMs += timeoutMs;
        return 0;
    case 3:
        assert(listens == 2 && nowMs == 1000);
        sample.address = 1; // No NIFM event on return.
        nowMs += timeoutMs;
        return 0;
    case 4:
        assert(listens == 3 && nowMs == 2000);
        sendText("\r\n");
        break;
    case 5:
        break; // Write the response on the original connection.
    case 6:
        checkResponse("event+ip", 2);
        sample.stateChanged = true; // Outage between samples, same address.
        nowMs += timeoutMs;
        return 0;
    case 7:
        assert(listens == 4);
        sample.watchingEvents = false;
        sample.address = 2;
        nowMs += timeoutMs;
        return 0;
    case 8:
        assert(listens == 5);
        // A fresh client becomes readable as a suspended poll returns.
        nowMs += 60000;
        startRequest();
        sendText("\r\n");
        break;
    case 9:
        assert(listens == 6);
        break;
    case 10:
        break;
    case 11:
        checkResponse("ip", 5);
        sample.watchingEvents = true;
        nowMs += timeoutMs;
        return 0;
    case 12:
        assert(listens == 6);
        monitor = false;
        nowMs += timeoutMs;
        return 0;
    default:
        assert(nowMs <= 69000);
        if (listens == 7) {
            assert(nowMs == 69000);
            // Reopened listeners and a new address must not notify again.
            assert(readyCalls == 1);
            puts("network recovery checks passed");
            exit(0);
        }
        assert(listens == 6);
        nowMs += timeoutMs;
        return 0;
    }
    const int ready = platPoll(fds, count, 500);
    assert(ready > 0);
    return ready;
}

int main(void) {
    alarm(5);
    serverSetReadyCallback(countReady);
    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        alarm(5); // A child does not inherit the pending alarm.
        startOffline = true;
        sample.address = 0;
        return serverRun(0, 0);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return serverRun(0, 0);
}
