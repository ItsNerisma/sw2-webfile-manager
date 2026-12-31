DEVKITPRO ?= /opt/devkitpro
export DEVKITPRO
SDK := $(DEVKITPRO)/libounce
CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
ELF2NSO := $(DEVKITPRO)/tools/bin/elf2nso
BIN2S := $(DEVKITPRO)/tools/bin/bin2s
ELF2NRO := $(DEVKITPRO)/tools/bin/elf2nro
NACPTOOL := $(DEVKITPRO)/tools/bin/nacptool
LAUNCHER_ICON := launcher/icon.jpg
.DEFAULT_GOAL := all
include $(SDK)/switch2_cpu.mk
SW2LOG ?= ../sw2-log-lib
include $(SW2LOG)/sw2log.mk
SW2NOTIFY ?= ../sw2-notify-lib
include $(SW2NOTIFY)/notify.mk

CFLAGS := $(SWITCH2_CPU) -mtp=soft -fPIE -O2 -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ \
          -I$(SDK)/include -Isrc $(SW2LOG_CFLAGS)

NX_SOURCES := src/server.c src/archive.c src/http.c src/policy.c src/saves.c \
              src/titles.c src/inflate.c src/platform_nx.c
KAIHEN_REPO := https://github.com/ouncebrew/kaihen.git
KAIHEN_DIR := build/deps/kaihen-main
KAIHEN_REV := build/deps/kaihen.rev
PLUGIN_SDK := $(KAIHEN_DIR)/libkaihen
PLUGIN_LIB := $(PLUGIN_SDK)/build/libkaihen_plugin.a
PLUGIN_FLAGS := -I$(PLUGIN_SDK)/include
PLUGIN := build/kaihen/plugins/sw2-webfile-manager/sw2-webfile-manager.nso
LEGACY_OBJECTS := build/main.o build/child_sm.o
NX_OBJECTS := $(patsubst src/%.c,build/%.o,$(NX_SOURCES))
WEB_FILES := src/web/index.html src/web/styles.css src/web/app.js
WEB_ASM := build/web_assets.s
WEB_OBJECT := build/web_assets.o

HOST_CC ?= cc
HOST_CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
               -D_FILE_OFFSET_BITS=64 -Isrc $(SW2LOG_CFLAGS)
HOST_CORE_SOURCES := src/server.c src/archive.c src/http.c src/policy.c \
                     src/platform_host.c src/saves.c src/titles.c
HOST_SERVER := build/host/host_server
HOST_TEST_POLICY := build/host/test_policy
HOST_TEST_HTTP := build/host/test_http
HOST_TEST_INFLATE := build/host/test_inflate
HOST_TEST_RECOVERY := build/host/test_recovery
HOST_TEST_HOOK_CODE := build/host/test_webapplet_hook
HOST_HEADERS := $(wildcard src/*.h)

.PHONY: all plugin update-kaihen legacy launcher clean check test host-test
.DELETE_ON_ERROR:

all: plugin

plugin: $(PLUGIN)

legacy: build/homebrew.nso

launcher: build/sw2-webfile-manager.nro

# Track official main on fresh builds, but reuse the same checkout offline.
$(KAIHEN_REV):
	mkdir -p $(@D)
	test -d $(KAIHEN_DIR)/.git || git clone --depth 1 --branch main $(KAIHEN_REPO) $(KAIHEN_DIR)
	git -C $(KAIHEN_DIR) rev-parse HEAD > $@

update-kaihen: $(KAIHEN_REV)
	git -C $(KAIHEN_DIR) pull --ff-only $(KAIHEN_REPO) main
	git -C $(KAIHEN_DIR) rev-parse HEAD > $(KAIHEN_REV)
	$(MAKE) plugin

$(PLUGIN_LIB): $(KAIHEN_REV) Makefile
	$(MAKE) -B -C $(PLUGIN_SDK) LIBOUNCE=$(abspath $(SDK)) build/libkaihen_plugin.a

check: $(KAIHEN_REV)
	$(CC) $(CFLAGS) -fsyntax-only $(NX_SOURCES) src/main.c src/child_sm.c launcher/main.c
	$(CC) $(CFLAGS) -fsyntax-only src/webapplet_hook_code.c
	$(CC) $(CFLAGS) $(PLUGIN_FLAGS) -fsyntax-only src/plugin.c src/fs_webapplet_hook.c
	$(CC) $(CFLAGS) $(SW2NOTIFY_CFLAGS) -fsyntax-only src/startup_notification.c

$(WEB_ASM): $(WEB_FILES)
	mkdir -p build
	$(BIN2S) $(WEB_FILES) > $@ && printf '\n' >> $@

build/plugin.o: private CFLAGS += $(PLUGIN_FLAGS)
build/plugin.o: $(KAIHEN_REV)
build/fs_webapplet_hook.o: private CFLAGS += $(PLUGIN_FLAGS)
build/fs_webapplet_hook.o: $(KAIHEN_REV)

build/startup_notification.o: private CFLAGS += $(SW2NOTIFY_CFLAGS)
build/startup_notification.o: src/notification-icon-40x40.rgba $(SW2NOTIFY_HEADERS)

build/%.o: src/%.c $(HOST_HEADERS) $(SW2LOG_HEADERS) Makefile
	mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

$(WEB_OBJECT): $(WEB_ASM)
	$(CC) $(CFLAGS) -c $< -o $@

# The logger reads the module name: logs go to
# /switch/sw2-webfile-manager/logs/.
build/plugin.elf: build/plugin.o build/fs_webapplet_hook.o \
                  build/webapplet_hook_code.o build/startup_notification.o \
                  $(NX_OBJECTS) $(WEB_OBJECT) \
                  $(SW2LOG_LIB) $(SW2NOTIFY_LIB) $(PLUGIN_LIB)
	$(CC) $(CFLAGS) -specs=$(SDK)/switch.specs \
	    -Wl,--nx-module-name=sw2-webfile-manager $^ \
	    -L$(SDK)/lib -lounce_core -lm -o $@

$(PLUGIN): build/plugin.elf
	mkdir -p $(@D)
	$(ELF2NSO) $< $@

build/homebrew.elf: $(LEGACY_OBJECTS) $(NX_OBJECTS) $(WEB_OBJECT) $(SW2LOG_LIB)
	$(CC) $(CFLAGS) -specs=$(SDK)/switch.specs \
	    -Wl,--nx-module-name=sw2-webfile-manager \
	    $^ \
	    -L$(SDK)/lib -lounce_core -o $@

build/homebrew.nso: build/homebrew.elf
	$(ELF2NSO) $< $@

build/launcher/main.elf: launcher/main.c Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -specs=$(SDK)/switch.specs $< \
	    -L$(SDK)/lib -lounce -o $@

-include build/launcher/main.d

build/launcher/app.nacp: Makefile
	mkdir -p $(@D)
	$(NACPTOOL) --create "WebFile Manager" "sw2-webfile-manager" "0.3.0" $@

build/sw2-webfile-manager.nro: build/launcher/main.elf build/launcher/app.nacp $(LAUNCHER_ICON)
	$(ELF2NRO) $< $@ --nacp=$(word 2,$^) --icon=$(LAUNCHER_ICON)

$(HOST_TEST_POLICY): tests/test_policy.c src/policy.c src/policy.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_policy.c src/policy.c -o $@

$(HOST_TEST_HTTP): tests/test_http.c src/http.c src/policy.c src/http.h src/policy.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_http.c src/http.c src/policy.c -o $@

$(HOST_TEST_INFLATE): tests/test_inflate.c src/inflate.c src/inflate.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_inflate.c src/inflate.c -o $@

build/host/recovery_server.o: src/server.c $(HOST_HEADERS) Makefile
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) -DplatNowMs=testNowMs -DplatPoll=testPoll \
	    -DplatNetSample=testNetSample -DplatListen=testListen -c $< -o $@

$(HOST_TEST_RECOVERY): tests/test_recovery.c build/host/recovery_server.o \
                       $(filter-out src/server.c,$(HOST_CORE_SOURCES)) $(WEB_ASM) \
                       $(SW2LOG_HOST_LIB)
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

$(HOST_TEST_HOOK_CODE): tests/test_webapplet_hook.c src/webapplet_hook_code.c \
                         src/webapplet_hook_code.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_webapplet_hook.c \
	    src/webapplet_hook_code.c -o $@

$(HOST_SERVER): tests/host_main.c $(HOST_CORE_SOURCES) $(HOST_HEADERS) $(WEB_ASM) \
                $(SW2LOG_HOST_LIB) Makefile
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/host_main.c $(HOST_CORE_SOURCES) \
	    $(WEB_ASM) $(SW2LOG_HOST_LIB) -o $@

test host-test: $(HOST_TEST_POLICY) $(HOST_TEST_HTTP) $(HOST_TEST_INFLATE) $(HOST_TEST_RECOVERY) \
                $(HOST_TEST_HOOK_CODE) $(HOST_SERVER)
	./$(HOST_TEST_POLICY)
	./$(HOST_TEST_HTTP)
	./$(HOST_TEST_INFLATE)
	./$(HOST_TEST_RECOVERY)
	./$(HOST_TEST_HOOK_CODE)
	python3 tests/test_server.py ./$(HOST_SERVER)

clean:
	rm -rf build
