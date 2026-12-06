# OrbisChroma Pro - OpenOrbis PS4 Toolchain + GoldHEN Plugin SDK
# External SDK revisions are pinned by .github/workflows/build.yml.

OO_PS4_TOOLCHAIN ?= /lib/OpenOrbisSDK
GOLDHEN_SDK ?= $(CURDIR)/deps/GoldHEN_Plugins_SDK

CXX := clang++
LD := ld.lld
BUILD_DIR := build
SOURCE := source/main.cpp
SOURCE_HEADERS := source/color_engine.h source/pad_read_contract.h source/hotkey_contract.h source/notification_abi.h
OBJECT := $(BUILD_DIR)/main.o
ELF := $(BUILD_DIR)/OrbisChromaPro.elf
OELF := $(BUILD_DIR)/OrbisChromaPro.oelf
TARGET := $(BUILD_DIR)/OrbisChromaPro.prx

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  TOOLCHAIN_PLATFORM := macos
else
  TOOLCHAIN_PLATFORM := linux
endif
CREATE_FSELF := $(OO_PS4_TOOLCHAIN)/bin/$(TOOLCHAIN_PLATFORM)/create-fself

# Static archives must follow the objects that reference them.
LIBS := -lGoldHEN_Hook -lSceLibcInternal -lkernel -lSceSysmodule -lm
TARGET_FLAGS := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables \
                -fno-exceptions -fno-rtti -fno-threadsafe-statics \
                -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter \
                -isysroot "$(OO_PS4_TOOLCHAIN)" \
                -isystem "$(OO_PS4_TOOLCHAIN)/include" \
                -isystem "$(OO_PS4_TOOLCHAIN)/include/c++/v1" \
                -I"$(GOLDHEN_SDK)/include"
CXXFLAGS := $(TARGET_FLAGS) -std=c++17 -MMD -MP
LDFLAGS := -m elf_x86_64 -pie --script "$(OO_PS4_TOOLCHAIN)/link.x" \
           -e _init --eh-frame-hdr -L"$(OO_PS4_TOOLCHAIN)/lib" \
           -L"$(GOLDHEN_SDK)" $(LIBS)

HOST_CXX ?= c++
HOST_TEST := $(BUILD_DIR)/color_engine_tests
HOST_TEST_FLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
HOST_SYNTAX_FLAGS := -std=c++17 -Wall -Wextra -Wno-unused-parameter -fsyntax-only
HOST_API_STUBS := tests/ps4_api_stubs

.PHONY: all sdk clean verify-tools test host-syntax
.DEFAULT_GOAL := all
.NOTPARALLEL:

all: $(TARGET)

verify-tools:
	@test -f "$(OO_PS4_TOOLCHAIN)/link.x" || { echo "ERROR: OpenOrbis linker script missing: $(OO_PS4_TOOLCHAIN)/link.x"; exit 1; }
	@test -d "$(OO_PS4_TOOLCHAIN)/include/orbis" || { echo "ERROR: OpenOrbis headers missing under $(OO_PS4_TOOLCHAIN)/include/orbis"; exit 1; }
	@test -x "$(CREATE_FSELF)" || { echo "ERROR: create-fself missing or not executable: $(CREATE_FSELF)"; exit 1; }
	@test -f "$(GOLDHEN_SDK)/Makefile" || { echo "ERROR: GoldHEN Plugin SDK Makefile missing: $(GOLDHEN_SDK)/Makefile"; exit 1; }
	@command -v "$(CXX)" >/dev/null 2>&1 || { echo "ERROR: $(CXX) is not on PATH"; exit 1; }
	@command -v "$(LD)" >/dev/null 2>&1 || { echo "ERROR: $(LD) is not on PATH"; exit 1; }
	@command -v llvm-ar >/dev/null 2>&1 || { echo "ERROR: llvm-ar is not on PATH"; exit 1; }

sdk: verify-tools
	$(MAKE) -C "$(GOLDHEN_SDK)" all PRINTF=1 OO_PS4_TOOLCHAIN="$(OO_PS4_TOOLCHAIN)"
	@test -s "$(GOLDHEN_SDK)/libGoldHEN_Hook.a" || { echo "ERROR: GoldHEN static hook library was not produced"; exit 1; }
	@test -s "$(GOLDHEN_SDK)/build/crtprx.o" || { echo "ERROR: GoldHEN PRX CRT object was not produced"; exit 1; }

$(BUILD_DIR):
	mkdir -p "$@"

$(OBJECT): $(SOURCE) $(SOURCE_HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c "$(SOURCE)" -o "$@"

-include $(OBJECT:.o=.d)

$(TARGET): sdk $(OBJECT)
	$(LD) "$(GOLDHEN_SDK)/build/crtprx.o" "$(OBJECT)" -o "$(ELF)" $(LDFLAGS)
	"$(CREATE_FSELF)" -in="$(ELF)" -out="$(OELF)" --lib="$@" --paid 0x3800000000000011
	@test -s "$(ELF)" || { echo "ERROR: linker did not produce $(ELF)"; exit 1; }
	@test -s "$(OELF)" || { echo "ERROR: create-fself did not produce $(OELF)"; exit 1; }
	@test -s "$@" || { echo "ERROR: create-fself did not produce $(TARGET)"; exit 1; }
	@echo "SUCCESS: $(TARGET)"

$(HOST_TEST): tests/color_engine_tests.cpp $(SOURCE_HEADERS) | $(BUILD_DIR)
	$(HOST_CXX) $(HOST_TEST_FLAGS) -Isource "$<" -o "$@" -lm

host-syntax:
	$(HOST_CXX) $(HOST_SYNTAX_FLAGS) -I"$(HOST_API_STUBS)" -Isource "$(SOURCE)"

test: $(HOST_TEST) host-syntax
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 ./$(HOST_TEST)

clean:
	rm -rf "$(BUILD_DIR)"
	@if test -f "$(GOLDHEN_SDK)/Makefile"; then $(MAKE) -C "$(GOLDHEN_SDK)" clean; fi
