# OrbisChroma Pro - OpenOrbis + GoldHEN Plugin SDK
# The GoldHEN SDK Makefile selects llvm-ar itself. Do not pass AR from this
# Makefile: doing so can override the SDK's correct tool selection with empty.

OO_PS4_TOOLCHAIN ?= /lib/OpenOrbisSDK
GOLDHEN_SDK ?= $(CURDIR)/deps/GoldHEN_Plugins_SDK

CXX = clang++
LD = ld.lld

BUILD_DIR := build
SOURCE := source/main.cpp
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

LIBS := -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule -lm
TARGET_FLAGS := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables \
                -fno-exceptions -fno-rtti -fno-threadsafe-statics \
                -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter \
                -isysroot $(OO_PS4_TOOLCHAIN) \
                -isystem $(OO_PS4_TOOLCHAIN)/include \
                -isystem $(OO_PS4_TOOLCHAIN)/include/c++/v1 \
                -I$(GOLDHEN_SDK)/include
CXXFLAGS := $(TARGET_FLAGS) -std=c++17
LDFLAGS := -m elf_x86_64 -pie --script $(OO_PS4_TOOLCHAIN)/link.x \
           -e _init --eh-frame-hdr -L$(OO_PS4_TOOLCHAIN)/lib \
           -L$(GOLDHEN_SDK) $(LIBS)

.PHONY: all sdk clean verify-tools
.DEFAULT_GOAL := all

all: $(TARGET)

verify-tools:
	@test -f "$(OO_PS4_TOOLCHAIN)/link.x" || (echo "OpenOrbis linker script not found: $(OO_PS4_TOOLCHAIN)/link.x"; exit 1)
	@test -x "$(CREATE_FSELF)" || (echo "create-fself not found or not executable: $(CREATE_FSELF)"; exit 1)
	@test -f "$(GOLDHEN_SDK)/Makefile" || (echo "GoldHEN SDK not found: $(GOLDHEN_SDK)"; exit 1)

sdk: verify-tools
	$(MAKE) -C "$(GOLDHEN_SDK)" all PRINTF=1 OO_PS4_TOOLCHAIN="$(OO_PS4_TOOLCHAIN)"
	@test -f "$(GOLDHEN_SDK)/libGoldHEN_Hook.a" || (echo "GoldHEN static library was not produced"; exit 1)
	@test -f "$(GOLDHEN_SDK)/build/crtprx.o" || (echo "GoldHEN PRX CRT object was not produced"; exit 1)

$(BUILD_DIR):
	mkdir -p "$@"

$(OBJECT): $(SOURCE) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c "$<" -o "$@"

$(TARGET): sdk $(OBJECT)
	$(LD) "$(GOLDHEN_SDK)/build/crtprx.o" "$(OBJECT)" -o "$(ELF)" $(LDFLAGS)
	$(CREATE_FSELF) -in="$(ELF)" -out="$(OELF)" --lib="$@" --paid 0x3800000000000011
	@test -s "$(OELF)" || (echo "create-fself did not produce $(OELF)"; exit 1)
	@test -s "$@" || (echo "create-fself did not produce $(TARGET)"; exit 1)
	@echo "SUCCESS: $(TARGET)"

clean:
	rm -rf "$(BUILD_DIR)"
	@if test -f "$(GOLDHEN_SDK)/Makefile"; then $(MAKE) -C "$(GOLDHEN_SDK)" clean || true; fi
