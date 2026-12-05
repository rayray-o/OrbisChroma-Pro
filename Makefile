# OrbisChroma Pro - OpenOrbis + GoldHEN Plugin SDK build
# Usage: make GOLDHEN_SDK=deps/GoldHEN_Plugins_SDK
# Experimental CPU framebuffer sampling is opt-in: make FB_READ=1

OO_PS4_TOOLCHAIN ?= /opt/OpenOrbis/PS4Toolchain
GOLDHEN_SDK ?= $(CURDIR)/deps/GoldHEN_Plugins_SDK
FB_READ ?= 0

TARGET := OrbisChromaPro.prx
BUILD_DIR := build
SOURCE := source/main.cpp
OBJECT := $(BUILD_DIR)/main.o
ELF := $(BUILD_DIR)/OrbisChromaPro.elf

CC := $(shell command -v clang-12 2>/dev/null || command -v clang)
CXX := $(shell command -v clang++-12 2>/dev/null || command -v clang++)
LD := $(shell command -v ld.lld-12 2>/dev/null || command -v ld.lld)
AR := $(shell command -v llvm-ar-12 2>/dev/null || command -v llvm-ar)

LIBS := -lSceLibcInternal -lkernel -lSceSysmodule -lGoldHEN_Hook -lm
COMMON_FLAGS := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables \
                -fno-exceptions -fno-rtti -fno-threadsafe-statics \
                -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter \
                -isysroot $(OO_PS4_TOOLCHAIN) \
                -isystem $(OO_PS4_TOOLCHAIN)/include \
                -isystem $(OO_PS4_TOOLCHAIN)/include/c++/v1 \
                -I$(GOLDHEN_SDK)/include
CXXFLAGS := $(COMMON_FLAGS) -std=c++17 -DORCHROMA_EXPERIMENTAL_FB_READ=$(FB_READ)
LDFLAGS := -m elf_x86_64 -pie --script $(OO_PS4_TOOLCHAIN)/link.x \
           -e _init --eh-frame-hdr -L$(OO_PS4_TOOLCHAIN)/lib -L$(GOLDHEN_SDK) $(LIBS)

ifeq ($(shell uname -s),Darwin)
  TOOLCHAIN_BIN := $(OO_PS4_TOOLCHAIN)/bin/macos
else
  TOOLCHAIN_BIN := $(OO_PS4_TOOLCHAIN)/bin/linux
endif

.PHONY: all clean sdk
.DEFAULT_GOAL := all

all: $(BUILD_DIR)/$(TARGET)

sdk:
	@test -f "$(GOLDHEN_SDK)/Makefile" || (echo "GoldHEN SDK not found at $(GOLDHEN_SDK)"; exit 1)
	$(MAKE) -C "$(GOLDHEN_SDK)" all PRINTF=1 CC=$(CC) CCX=$(CXX) LD=$(LD) AR=$(AR) OO_PS4_TOOLCHAIN=$(OO_PS4_TOOLCHAIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(OBJECT): $(SOURCE) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/$(TARGET): sdk $(OBJECT)
	$(LD) $(GOLDHEN_SDK)/build/crtprx.o $(OBJECT) -o $(ELF) $(LDFLAGS)
	$(TOOLCHAIN_BIN)/create-fself -in=$(ELF) -out=$@ --lib=$(TARGET) --paid 0x3800000000000011
	@test -s "$@" || (echo "create-fself did not produce $(TARGET)"; exit 1)
	@echo "Built $@"

clean:
	rm -rf $(BUILD_DIR)
	$(MAKE) -C "$(GOLDHEN_SDK)" clean 2>/dev/null || true
