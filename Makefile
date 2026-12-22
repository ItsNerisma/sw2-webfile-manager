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

CFLAGS := $(SWITCH2_CPU) -mtp=soft -fPIE -O2 -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ \
          -I$(SDK)/include -Isrc $(SW2LOG_CFLAGS)

NX_SOURCES := src/main.c src/server.c src/http.c src/policy.c src/saves.c \
              src/platform_nx.c src/child_sm.c
NX_OBJECTS := $(patsubst src/%.c,build/%.o,$(NX_SOURCES))
WEB_FILES := src/web/index.html src/web/styles.css src/web/app.js
WEB_ASM := build/web_assets.s
WEB_OBJECT := build/web_assets.o

HOST_CC ?= cc
HOST_CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
               -D_FILE_OFFSET_BITS=64 -Isrc $(SW2LOG_CFLAGS)
HOST_CORE_SOURCES := src/server.c src/http.c src/policy.c src/platform_host.c \
                     src/saves.c
HOST_SERVER := build/host/host_server
HOST_TEST_POLICY := build/host/test_policy
HOST_TEST_HTTP := build/host/test_http
HOST_TEST_RECOVERY := build/host/test_recovery
HOST_HEADERS := $(wildcard src/*.h)

.PHONY: all launcher clean check test host-test
.DELETE_ON_ERROR:

all: build/homebrew.nso

launcher: build/sw2-webfile-manager.nro

check:
	$(CC) $(CFLAGS) -fsyntax-only $(NX_SOURCES) launcher/main.c

$(WEB_ASM): $(WEB_FILES)
	mkdir -p build
	$(BIN2S) $(WEB_FILES) > $@ && printf '\n' >> $@

build/%.o: src/%.c $(SW2LOG_HEADERS) Makefile
	mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

$(WEB_OBJECT): $(WEB_ASM)
	$(CC) $(CFLAGS) -c $< -o $@

# The logger reads the module name: logs go to /logs/sw2-webfile-manager/.
build/homebrew.elf: $(NX_OBJECTS) $(WEB_OBJECT) $(SW2LOG_LIB)
	$(CC) $(CFLAGS) -specs=$(SDK)/switch.specs \
	    -Wl,--nx-module-name=sw2-webfile-manager \
	    $(NX_OBJECTS) $(WEB_OBJECT) $(SW2LOG_LIB) \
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
	$(NACPTOOL) --create "WebFile Manager" "sw2-webfile-manager" "0.1.0" $@

build/sw2-webfile-manager.nro: build/launcher/main.elf build/launcher/app.nacp $(LAUNCHER_ICON)
	$(ELF2NRO) $< $@ --nacp=$(word 2,$^) --icon=$(LAUNCHER_ICON)

$(HOST_TEST_POLICY): tests/test_policy.c src/policy.c src/policy.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_policy.c src/policy.c -o $@

$(HOST_TEST_HTTP): tests/test_http.c src/http.c src/policy.c src/http.h src/policy.h
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/test_http.c src/http.c src/policy.c -o $@

build/host/recovery_server.o: src/server.c $(HOST_HEADERS) Makefile
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) -DplatNowMs=testNowMs -DplatPoll=testPoll \
	    -DplatNetSample=testNetSample -DplatListen=testListen -c $< -o $@

$(HOST_TEST_RECOVERY): tests/test_recovery.c build/host/recovery_server.o \
                       $(filter-out src/server.c,$(HOST_CORE_SOURCES)) $(WEB_ASM) \
                       $(SW2LOG_HOST_LIB)
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@

$(HOST_SERVER): tests/host_main.c $(HOST_CORE_SOURCES) $(HOST_HEADERS) $(WEB_ASM) \
                $(SW2LOG_HOST_LIB) Makefile
	mkdir -p build/host
	$(HOST_CC) $(HOST_CFLAGS) tests/host_main.c $(HOST_CORE_SOURCES) \
	    $(WEB_ASM) $(SW2LOG_HOST_LIB) -o $@

test host-test: $(HOST_TEST_POLICY) $(HOST_TEST_HTTP) $(HOST_TEST_RECOVERY) $(HOST_SERVER)
	./$(HOST_TEST_POLICY)
	./$(HOST_TEST_HTTP)
	./$(HOST_TEST_RECOVERY)
	python3 tests/test_server.py ./$(HOST_SERVER)

clean:
	rm -rf build
