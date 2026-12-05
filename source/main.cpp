#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <orbis/Pad.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <orbis/_types/kernel.h>

#include "Common.h"
#include "Detour.h"

#ifndef ORCHROMA_EXPERIMENTAL_FB_READ
#define ORCHROMA_EXPERIMENTAL_FB_READ 0
#endif

#if defined(__GNUC__)
#define ORCHROMA_PUBLIC __attribute__((visibility("default")))
#define ORCHROMA_HIDDEN __attribute__((visibility("hidden")))
#else
#define ORCHROMA_PUBLIC
#define ORCHROMA_HIDDEN
#endif

static const char kSystemIcon[] = "cxml://psnotification/tex_icon_system";

// Modes are deliberately numbered 1..3 to match the on-controller cycle.
enum ChromaMode : uint32_t {
    MODE_CINEMATIC = 1,
    MODE_VIVID = 2,
    MODE_OFF = 3
};

struct Rgb8 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

struct Hsv {
    float h;
    float s;
    float v;
};

static volatile uint32_t g_mode = MODE_CINEMATIC;
static volatile uint32_t g_lastPadHandle = 0xFFFFFFFFu;
static volatile uint32_t g_lastNativeColor = 0;
static volatile uint32_t g_hasNativeColor = 0;
static volatile uint32_t g_targetColor = 0x06152Fu;
static volatile uint32_t g_hasFrame = 0;
static volatile uint32_t g_blackFrame = 0;
static volatile uint32_t g_hotkeyWasDown = 0;
static volatile uint64_t g_lastHotkeyTick = 0;
static volatile uint64_t g_lastLedTick = 0;
#if ORCHROMA_EXPERIMENTAL_FB_READ
static volatile uint64_t g_lastSampleTick = 0;
static uint8_t g_gammaLut[256];
static Rgb8 g_smoothedColor = { 6, 18, 48 };
static uint32_t g_colorTablesReady = 0;
#endif

using KernelDlsymFn = int32_t (*)(int32_t, const char *, void **);
using KernelLoadStartModuleFn = uint32_t (*)(const char *, size_t, const void *, uint32_t, void *, void *);
using PadReadStateFn = int32_t (*)(int32_t, OrbisPadData *);
using PadSetLightBarFn = int32_t (*)(int32_t, const OrbisPadColor *);

static KernelDlsymFn g_dlsym = nullptr;
static KernelLoadStartModuleFn g_loadStartModule = nullptr;
static int32_t g_kernelModuleHandle = -1;
static int32_t g_padModuleHandle = -1;
#if ORCHROMA_EXPERIMENTAL_FB_READ
static int32_t g_videoOutModuleHandle = -1;
#endif

static Detour g_padReadStateDetour;
static Detour g_padSetLightBarDetour;
static uint32_t g_padReadStateHooked = 0;
static uint32_t g_padSetLightBarHooked = 0;

#if ORCHROMA_EXPERIMENTAL_FB_READ
using VideoOutRegisterBuffersFn = int32_t (*)(int32_t, int32_t, void * const *, int32_t, const OrbisVideoOutBufferAttribute *);
using VideoOutUnregisterBuffersFn = int32_t (*)(int32_t, int32_t);
using VideoOutSubmitFlipFn = int32_t (*)(int32_t, int32_t, uint32_t, int64_t);

static Detour g_videoRegisterDetour;
static Detour g_videoUnregisterDetour;
static Detour g_videoFlipDetour;
static uint32_t g_videoRegisterHooked = 0;
static uint32_t g_videoUnregisterHooked = 0;
static uint32_t g_videoFlipHooked = 0;

struct VideoOutSlot {
    int32_t handle;
    int32_t count;
    int32_t lastSubmittedIndex;
    uint32_t width;
    uint32_t height;
    uint32_t pixelPitch;
    int32_t format;
    int32_t tilingMode;
    void *buffers[16];
    uint32_t inUse;
};

struct FrameDescriptor {
    const uint8_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t pixelPitch;
    int32_t format;
    int32_t tilingMode;
};

static VideoOutSlot g_videoSlots[4];
static volatile uint32_t g_videoSlotsLock = 0;
#endif

static inline uint32_t AtomicLoad32(const volatile uint32_t *value) {
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

static inline void AtomicStore32(volatile uint32_t *value, uint32_t next) {
    __atomic_store_n(value, next, __ATOMIC_RELEASE);
}

static inline uint64_t AtomicLoad64(const volatile uint64_t *value) {
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

static inline void AtomicStore64(volatile uint64_t *value, uint64_t next) {
    __atomic_store_n(value, next, __ATOMIC_RELEASE);
}

static inline uint32_t PackRgb(const Rgb8 &color) {
    return ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | (uint32_t)color.b;
}

static inline Rgb8 UnpackRgb(uint32_t packed) {
    Rgb8 color;
    color.r = (uint8_t)((packed >> 16) & 0xFFu);
    color.g = (uint8_t)((packed >> 8) & 0xFFu);
    color.b = (uint8_t)(packed & 0xFFu);
    return color;
}

static inline uint8_t ClampByte(float value) {
    if (value <= 0.0f) return 0;
    if (value >= 255.0f) return 255;
    return (uint8_t)(value + 0.5f);
}

static uint64_t GetTickFrequency(void) {
    const uint64_t frequency = sceKernelGetProcessTimeCounterFrequency();
    return frequency == 0 ? 1 : frequency;
}

static uint64_t GetTicks(void) {
    return sceKernelGetProcessTimeCounter();
}

#if ORCHROMA_EXPERIMENTAL_FB_READ
static void InitializeColorTables(void) {
    if (AtomicLoad32(&g_colorTablesReady)) return;
    for (uint32_t i = 0; i < 256; ++i) {
        const float linear = (float)i / 255.0f;
        const float corrected = powf(linear, 1.0f / 2.2f) * 255.0f;
        g_gammaLut[i] = ClampByte(corrected);
    }
    AtomicStore32(&g_colorTablesReady, 1);
}
#endif

static Hsv RgbToHsv(const Rgb8 &color) {
    const float r = (float)color.r / 255.0f;
    const float g = (float)color.g / 255.0f;
    const float b = (float)color.b / 255.0f;
    const float maxValue = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    const float minValue = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    const float delta = maxValue - minValue;

    Hsv hsv;
    hsv.v = maxValue;
    hsv.s = (maxValue <= 0.0001f) ? 0.0f : (delta / maxValue);
    hsv.h = 0.0f;

    if (delta > 0.0001f) {
        if (maxValue == r) {
            hsv.h = 60.0f * fmodf(((g - b) / delta), 6.0f);
        } else if (maxValue == g) {
            hsv.h = 60.0f * (((b - r) / delta) + 2.0f);
        } else {
            hsv.h = 60.0f * (((r - g) / delta) + 4.0f);
        }
        if (hsv.h < 0.0f) hsv.h += 360.0f;
    }
    return hsv;
}

static Rgb8 HsvToRgb(const Hsv &hsv) {
    const float c = hsv.v * hsv.s;
    const float x = c * (1.0f - fabsf(fmodf(hsv.h / 60.0f, 2.0f) - 1.0f));
    const float m = hsv.v - c;
    float r = 0.0f, g = 0.0f, b = 0.0f;

    if (hsv.h < 60.0f)      { r = c; g = x; }
    else if (hsv.h < 120.0f) { r = x; g = c; }
    else if (hsv.h < 180.0f) { g = c; b = x; }
    else if (hsv.h < 240.0f) { g = x; b = c; }
    else if (hsv.h < 300.0f) { r = x; b = c; }
    else                     { r = c; b = x; }

    Rgb8 result;
    result.r = ClampByte((r + m) * 255.0f);
    result.g = ClampByte((g + m) * 255.0f);
    result.b = ClampByte((b + m) * 255.0f);
    return result;
}

#if ORCHROMA_EXPERIMENTAL_FB_READ
static Rgb8 ApplyGamma(const Rgb8 &input) {
    Rgb8 result;
    result.r = g_gammaLut[input.r];
    result.g = g_gammaLut[input.g];
    result.b = g_gammaLut[input.b];
    return result;
}
#endif

static Rgb8 BoostSaturation(const Rgb8 &input, float saturationScale, float valueScale) {
    Hsv hsv = RgbToHsv(input);
    hsv.s *= saturationScale;
    if (hsv.s > 1.0f) hsv.s = 1.0f;
    hsv.v *= valueScale;
    if (hsv.v > 1.0f) hsv.v = 1.0f;
    return HsvToRgb(hsv);
}

static void NotifyText(const char *message) {
    if (message == nullptr) return;

    OrbisNotificationRequest request;
    memset(&request, 0, sizeof(request));
    request.type = NotificationRequest;
    request.targetId = -1;
    request.unk3 = 0;
    request.useIconImageUri = 1;

    strncpy(request.message, message, sizeof(request.message) - 1);
    strncpy(request.iconUri, kSystemIcon, sizeof(request.iconUri) - 1);
    sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
}

static void NotifyCurrentMode(uint32_t mode) {
    switch (mode) {
        case MODE_CINEMATIC:
            NotifyText("OrbisChroma Pro: Cinematic Smart Ambilight");
            break;
        case MODE_VIVID:
            NotifyText("OrbisChroma Pro: Vivid Action Mode");
            break;
        default:
            NotifyText("OrbisChroma Pro: OFF - native lightbar restored");
            break;
    }
}

static bool ResolveKernelFunctions(void) {
    OrbisKernelModuleInfoEx moduleInfo;
    memset(&moduleInfo, 0, sizeof(moduleInfo));
    moduleInfo.size = sizeof(moduleInfo);

    if (sceKernelGetModuleInfoFromAddr((void *)&sceKernelDlsym, 0, &moduleInfo) == 0 && moduleInfo.id > 0) {
        g_kernelModuleHandle = moduleInfo.id;
        void *resolved = nullptr;
        if (sceKernelDlsym(g_kernelModuleHandle, "sceKernelDlsym", &resolved) == 0 && resolved != nullptr) {
            g_dlsym = reinterpret_cast<KernelDlsymFn>(resolved);
        }
        resolved = nullptr;
        if (sceKernelDlsym(g_kernelModuleHandle, "sceKernelLoadStartModule", &resolved) == 0 && resolved != nullptr) {
            g_loadStartModule = reinterpret_cast<KernelLoadStartModuleFn>(resolved);
        }
    }

    // The imported libkernel symbols are the bootstrap fallback if a firmware
    // does not expose its module metadata through the public OpenOrbis headers.
    if (g_dlsym == nullptr) g_dlsym = &sceKernelDlsym;
    if (g_loadStartModule == nullptr) g_loadStartModule = &sceKernelLoadStartModule;
    return g_dlsym != nullptr && g_loadStartModule != nullptr;
}

static int32_t LoadSystemModule(const char *moduleName) {
    if (moduleName == nullptr || g_loadStartModule == nullptr) return -1;

    char path[256];
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    if (sandbox != nullptr && sandbox[0] != '\0') {
        snprintf(path, sizeof(path), "/%s/common/lib/%s", sandbox, moduleName);
        const int32_t sandboxHandle = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
        if (sandboxHandle > 0) return sandboxHandle;
    }

    snprintf(path, sizeof(path), "/system/common/lib/%s", moduleName);
    const int32_t systemHandle = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
    return systemHandle > 0 ? systemHandle : -1;
}

static bool ResolveSymbol(int32_t moduleHandle, const char *symbolName, void **symbolAddress) {
    if (moduleHandle <= 0 || symbolName == nullptr || symbolAddress == nullptr || g_dlsym == nullptr) return false;
    *symbolAddress = nullptr;
    if (g_dlsym(moduleHandle, symbolName, symbolAddress) < 0) return false;
    return *symbolAddress != nullptr;
}

static bool InstallDetour(Detour *detour, void *target, void *hook) {
    if (detour == nullptr || target == nullptr || hook == nullptr) return false;
    Detour_Construct(detour, DetourMode_x64);
    void *stub = Detour_DetourFunction(detour, (uint64_t)target, hook);
    if (stub == nullptr) {
        if (detour->StubPtr != nullptr) Detour_Destroy(detour);
        return false;
    }
    return true;
}

static void RestoreDetour(Detour *detour) {
    if (detour != nullptr && detour->StubPtr != nullptr) {
        Detour_Destroy(detour);
    }
}

static int32_t OriginalPadReadState(int32_t handle, OrbisPadData *data) {
    if (g_padReadStateDetour.StubPtr == nullptr) return -1;
    const PadReadStateFn original = reinterpret_cast<PadReadStateFn>(g_padReadStateDetour.StubPtr);
    return original(handle, data);
}

static int32_t OriginalPadSetLightBar(int32_t handle, const OrbisPadColor *color) {
    if (g_padSetLightBarDetour.StubPtr == nullptr) return -1;
    const PadSetLightBarFn original = reinterpret_cast<PadSetLightBarFn>(g_padSetLightBarDetour.StubPtr);
    return original(handle, color);
}

static void RestoreNativeLightBar(int32_t handle) {
    if (!AtomicLoad32(&g_hasNativeColor) || handle < 0) return;
    const Rgb8 native = UnpackRgb(AtomicLoad32(&g_lastNativeColor));
    const OrbisPadColor color = { native.r, native.g, native.b, 0 };
    OriginalPadSetLightBar(handle, &color);
}

static Rgb8 MidnightBreathingColor(uint64_t nowTicks) {
    const uint64_t frequency = GetTickFrequency();
    const uint64_t period = (frequency > UINT64_MAX / 5u) ? UINT64_MAX : frequency * 5u;
    const uint64_t phaseTicks = period == 0 ? 0 : (nowTicks % period);
    const float phase = period == 0 ? 0.0f : (float)phaseTicks / (float)period;
    const float triangle = (phase < 0.5f) ? (phase * 2.0f) : ((1.0f - phase) * 2.0f);
    const float brightness = 0.17f + (0.36f * triangle);

    Rgb8 color;
    color.r = ClampByte(7.0f * brightness);
    color.g = ClampByte(18.0f * brightness);
    color.b = ClampByte(66.0f * brightness);
    return color;
}

static void ApplyCurrentLedColor(int32_t handle, uint64_t nowTicks) {
    const uint32_t mode = AtomicLoad32(&g_mode);
    if (mode == MODE_OFF || handle < 0 || g_padSetLightBarDetour.StubPtr == nullptr) return;

    const uint64_t frequency = GetTickFrequency();
    const uint64_t lastApply = AtomicLoad64(&g_lastLedTick);
    const uint64_t interval = frequency / 30u;
    if (lastApply != 0 && nowTicks >= lastApply && (nowTicks - lastApply) < interval) return;
    AtomicStore64(&g_lastLedTick, nowTicks);

    Rgb8 output;
    if (AtomicLoad32(&g_hasFrame) && !AtomicLoad32(&g_blackFrame)) {
        output = UnpackRgb(AtomicLoad32(&g_targetColor));
    } else {
        output = MidnightBreathingColor(nowTicks);
    }

    if (mode == MODE_VIVID) {
        output = BoostSaturation(output, 1.42f, 1.12f);
    }

    const OrbisPadColor led = { output.r, output.g, output.b, 0 };
    OriginalPadSetLightBar(handle, &led);
}

static void CycleMode(int32_t handle) {
    uint32_t mode = AtomicLoad32(&g_mode);
    mode = (mode >= MODE_OFF) ? MODE_CINEMATIC : (mode + 1u);
    AtomicStore32(&g_mode, mode);

    if (mode == MODE_OFF) {
        RestoreNativeLightBar(handle);
    } else {
        AtomicStore64(&g_lastLedTick, 0);
        ApplyCurrentLedColor(handle, GetTicks());
    }
    NotifyCurrentMode(mode);
}

static void UpdateHotkeyAndLed(int32_t handle, const OrbisPadData *data) {
    if (data == nullptr) return;
    AtomicStore32(&g_lastPadHandle, (uint32_t)handle);

    const uint32_t required = ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD;
    const bool pressed = (data->buttons & required) == required;
    const uint32_t wasDown = AtomicLoad32(&g_hotkeyWasDown);
    const uint64_t now = GetTicks();
    const uint64_t frequency = GetTickFrequency();
    const uint64_t debounce = (frequency / 2u);

    if (pressed && !wasDown) {
        const uint64_t lastToggle = AtomicLoad64(&g_lastHotkeyTick);
        if (lastToggle == 0 || now < lastToggle || (now - lastToggle) >= debounce) {
            AtomicStore64(&g_lastHotkeyTick, now);
            CycleMode(handle);
        }
    }
    AtomicStore32(&g_hotkeyWasDown, pressed ? 1u : 0u);

    if (AtomicLoad32(&g_mode) != MODE_OFF) {
        ApplyCurrentLedColor(handle, now);
    }
}

static int32_t PadReadStateHook(int32_t handle, OrbisPadData *data) {
    const int32_t result = OriginalPadReadState(handle, data);
    if (result == 0 && data != nullptr) {
        UpdateHotkeyAndLed(handle, data);
    }
    return result;
}

static int32_t PadSetLightBarHook(int32_t handle, const OrbisPadColor *color) {
    if (color == nullptr) return OriginalPadSetLightBar(handle, color);

    const Rgb8 native = { color->r, color->g, color->b };
    AtomicStore32(&g_lastNativeColor, PackRgb(native));
    AtomicStore32(&g_hasNativeColor, 1);
    AtomicStore32(&g_lastPadHandle, (uint32_t)handle);

    if (AtomicLoad32(&g_mode) == MODE_OFF) {
        return OriginalPadSetLightBar(handle, color);
    }

    ApplyCurrentLedColor(handle, GetTicks());
    return 0;
}

#if ORCHROMA_EXPERIMENTAL_FB_READ
static bool TryLockVideoSlots(void) {
    return !__atomic_test_and_set(&g_videoSlotsLock, __ATOMIC_ACQUIRE);
}

static void UnlockVideoSlots(void) {
    __atomic_clear(&g_videoSlotsLock, __ATOMIC_RELEASE);
}

static VideoOutSlot *FindVideoSlotLocked(int32_t handle, bool allocate) {
    VideoOutSlot *empty = nullptr;
    for (uint32_t i = 0; i < 4; ++i) {
        if (g_videoSlots[i].inUse && g_videoSlots[i].handle == handle) return &g_videoSlots[i];
        if (!g_videoSlots[i].inUse && empty == nullptr) empty = &g_videoSlots[i];
    }
    if (allocate && empty != nullptr) {
        memset(empty, 0, sizeof(*empty));
        empty->inUse = 1;
        empty->handle = handle;
        empty->lastSubmittedIndex = -1;
        return empty;
    }
    return nullptr;
}

static bool IsReadableRange(const void *address, size_t length) {
    if (address == nullptr || length == 0) return false;
    const uintptr_t begin = (uintptr_t)address;
    if (begin > UINTPTR_MAX - length) return false;
    const uintptr_t end = begin + length;
    uintptr_t cursor = begin;

    // Query each contiguous mapping; a failed or unreadable page is rejected.
    for (uint32_t regionCount = 0; cursor < end && regionCount < 256; ++regionCount) {
        void *regionStart = nullptr;
        void *regionEnd = nullptr;
        int32_t protection = 0;
        if (sceKernelQueryMemoryProtection((void *)cursor, &regionStart, &regionEnd, &protection) < 0) return false;

        const uintptr_t mappedStart = (uintptr_t)regionStart;
        const uintptr_t mappedEnd = (uintptr_t)regionEnd;
        if (mappedStart > cursor || mappedEnd <= cursor || (protection & VM_PROT_READ) == 0) return false;
        cursor = mappedEnd < end ? mappedEnd : end;
    }
    return cursor == end;
}

static bool IsFrameDescriptorValid(const FrameDescriptor &frame, size_t *totalBytes) {
    if (frame.pixels == nullptr || totalBytes == nullptr) return false;
    if (frame.tilingMode != ORBIS_VIDEO_OUT_TILING_MODE_LINEAR) return false;
    if (frame.format != (int32_t)ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB) return false;
    if (frame.width < 320 || frame.width > 3840) return false;
    if (frame.height < 200 || frame.height > 2160) return false;
    if (frame.pixelPitch < frame.width || frame.pixelPitch > 8192) return false;

    const uint64_t rowBytes = (uint64_t)frame.pixelPitch * 4u;
    const uint64_t byteCount = rowBytes * (uint64_t)frame.height;
    if (rowBytes < (uint64_t)frame.width * 4u || byteCount == 0 || byteCount > (64u * 1024u * 1024u)) return false;
    if (byteCount > SIZE_MAX) return false;

    *totalBytes = (size_t)byteCount;
    return true;
}

static bool TryAcquireSampleSlot(uint64_t nowTicks, uint64_t frequency) {
    const uint64_t interval = frequency / 30u;
    uint64_t previous = AtomicLoad64(&g_lastSampleTick);
    for (;;) {
        if (previous != 0 && nowTicks >= previous && (nowTicks - previous) < interval) return false;
        if (__atomic_compare_exchange_n(&g_lastSampleTick, &previous, nowTicks, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return true;
        }
    }
}

static void ProcessFrame(const FrameDescriptor &frame) {
    size_t totalBytes = 0;
    if (!IsFrameDescriptorValid(frame, &totalBytes)) return;
    if (!IsReadableRange(frame.pixels, totalBytes)) return;

    float sumR = 0.0f;
    float sumG = 0.0f;
    float sumB = 0.0f;
    float totalWeight = 0.0f;
    uint32_t accepted = 0;

    // Sparse 8x5 sampling over the central 70% of the image.
    for (uint32_t row = 0; row < 5; ++row) {
        const float yf = 0.15f + (((float)row + 0.5f) * 0.70f / 5.0f);
        const uint32_t y = (uint32_t)(yf * (float)frame.height);
        for (uint32_t column = 0; column < 8; ++column) {
            const float xf = 0.15f + (((float)column + 0.5f) * 0.70f / 8.0f);
            const uint32_t x = (uint32_t)(xf * (float)frame.width);
            if (x >= frame.width || y >= frame.height) continue;

            const uint64_t offset = ((uint64_t)y * (uint64_t)frame.pixelPitch + x) * 4u;
            if (offset + 4u > totalBytes) continue;
            const volatile uint8_t *pixel = frame.pixels + offset;

            // A8B8G8R8 on the supported little-endian surface is R,G,B,A in memory.
            const Rgb8 sample = { pixel[0], pixel[1], pixel[2] };
            const Hsv hsv = RgbToHsv(sample);
            if (hsv.v < 0.045f) continue;

            float weight = (1.0f + (4.0f * hsv.s)) * (0.25f + (0.75f * hsv.v));
            if (hsv.s < 0.10f) weight *= 0.08f;
            sumR += ((float)sample.r / 255.0f) * weight;
            sumG += ((float)sample.g / 255.0f) * weight;
            sumB += ((float)sample.b / 255.0f) * weight;
            totalWeight += weight;
            ++accepted;
        }
    }

    AtomicStore32(&g_hasFrame, 1);
    if (accepted == 0 || totalWeight <= 0.0001f) {
        AtomicStore32(&g_blackFrame, 1);
        return;
    }

    AtomicStore32(&g_blackFrame, 0);
    Rgb8 average;
    average.r = ClampByte((sumR / totalWeight) * 255.0f);
    average.g = ClampByte((sumG / totalWeight) * 255.0f);
    average.b = ClampByte((sumB / totalWeight) * 255.0f);

    const uint32_t mode = AtomicLoad32(&g_mode);
    average = BoostSaturation(average, mode == MODE_VIVID ? 1.55f : 1.16f, 0.92f);
    average = ApplyGamma(average);

    const int deltaR = abs((int)average.r - (int)g_smoothedColor.r);
    const int deltaG = abs((int)average.g - (int)g_smoothedColor.g);
    const int deltaB = abs((int)average.b - (int)g_smoothedColor.b);
    const int maxDelta = (deltaR > deltaG) ? ((deltaR > deltaB) ? deltaR : deltaB) : ((deltaG > deltaB) ? deltaG : deltaB);

    float alpha;
    if (mode == MODE_VIVID) alpha = 0.94f;
    else if (maxDelta >= 96) alpha = 0.90f;
    else if (maxDelta >= 40) alpha = 0.38f;
    else alpha = 0.13f;

    g_smoothedColor.r = ClampByte((float)g_smoothedColor.r + (((float)average.r - (float)g_smoothedColor.r) * alpha));
    g_smoothedColor.g = ClampByte((float)g_smoothedColor.g + (((float)average.g - (float)g_smoothedColor.g) * alpha));
    g_smoothedColor.b = ClampByte((float)g_smoothedColor.b + (((float)average.b - (float)g_smoothedColor.b) * alpha));
    AtomicStore32(&g_targetColor, PackRgb(g_smoothedColor));
}

static int32_t VideoOutRegisterBuffersHook(int32_t handle, int32_t startIndex, void * const *buffers, int32_t bufferCount, const OrbisVideoOutBufferAttribute *attribute) {
    using Function = VideoOutRegisterBuffersFn;
    const Function original = reinterpret_cast<Function>(g_videoRegisterDetour.StubPtr);
    if (original == nullptr) return -1;

    const int32_t result = original(handle, startIndex, buffers, bufferCount, attribute);
    if (result < 0 || buffers == nullptr || attribute == nullptr || bufferCount <= 0 || startIndex < 0) return result;
    if (bufferCount > 16 || startIndex > 15 || (startIndex + bufferCount) > 16) return result;
    if (!TryLockVideoSlots()) return result;

    VideoOutSlot *slot = FindVideoSlotLocked(handle, true);
    if (slot != nullptr) {
        slot->width = attribute->width;
        slot->height = attribute->height;
        slot->pixelPitch = attribute->pixelPitch;
        slot->format = attribute->format;
        slot->tilingMode = attribute->tmode;
        const int32_t newCount = startIndex + bufferCount;
        if (newCount > slot->count) slot->count = newCount;
        for (int32_t i = 0; i < bufferCount; ++i) slot->buffers[startIndex + i] = buffers[i];
    }
    UnlockVideoSlots();
    return result;
}

static int32_t VideoOutUnregisterBuffersHook(int32_t handle, int32_t startIndex) {
    using Function = VideoOutUnregisterBuffersFn;
    const Function original = reinterpret_cast<Function>(g_videoUnregisterDetour.StubPtr);
    if (original == nullptr) return -1;
    const int32_t result = original(handle, startIndex);
    if (result >= 0 && TryLockVideoSlots()) {
        VideoOutSlot *slot = FindVideoSlotLocked(handle, false);
        if (slot != nullptr) {
            memset(slot, 0, sizeof(*slot));
            slot->lastSubmittedIndex = -1;
        }
        UnlockVideoSlots();
    }
    return result;
}

static int32_t VideoOutSubmitFlipHook(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg) {
    using Function = VideoOutSubmitFlipFn;
    const Function original = reinterpret_cast<Function>(g_videoFlipDetour.StubPtr);
    if (original == nullptr) return -1;

    const int32_t result = original(handle, bufferIndex, flipMode, flipArg);
    if (result < 0 || bufferIndex < 0 || bufferIndex > 15) return result;

    FrameDescriptor frame;
    memset(&frame, 0, sizeof(frame));
    bool shouldSample = false;

    if (TryLockVideoSlots()) {
        VideoOutSlot *slot = FindVideoSlotLocked(handle, false);
        if (slot != nullptr) {
            const int32_t previousIndex = slot->lastSubmittedIndex;
            if (previousIndex >= 0 && previousIndex < slot->count && previousIndex < 16 && slot->buffers[previousIndex] != nullptr) {
                frame.pixels = reinterpret_cast<const uint8_t *>(slot->buffers[previousIndex]);
                frame.width = slot->width;
                frame.height = slot->height;
                frame.pixelPitch = slot->pixelPitch;
                frame.format = slot->format;
                frame.tilingMode = slot->tilingMode;
                shouldSample = true;
            }
            slot->lastSubmittedIndex = bufferIndex;
        }
        UnlockVideoSlots();
    }

    if (shouldSample) {
        const uint64_t now = GetTicks();
        const uint64_t frequency = GetTickFrequency();
        if (TryAcquireSampleSlot(now, frequency)) ProcessFrame(frame);
    }
    return result;
}
#endif

static bool InstallPadHooks(void) {
    void *readStateAddress = nullptr;
    void *setLightBarAddress = nullptr;

    if (!ResolveSymbol(g_padModuleHandle, "scePadReadState", &readStateAddress)) return false;
    if (!ResolveSymbol(g_padModuleHandle, "scePadSetLightBar", &setLightBarAddress)) return false;

    if (!InstallDetour(&g_padReadStateDetour, readStateAddress, (void *)&PadReadStateHook)) return false;
    g_padReadStateHooked = 1;

    if (!InstallDetour(&g_padSetLightBarDetour, setLightBarAddress, (void *)&PadSetLightBarHook)) {
        RestoreDetour(&g_padReadStateDetour);
        g_padReadStateHooked = 0;
        return false;
    }
    g_padSetLightBarHooked = 1;
    return true;
}

#if ORCHROMA_EXPERIMENTAL_FB_READ
static bool InstallVideoOutHooks(void) {
    void *registerAddress = nullptr;
    void *unregisterAddress = nullptr;
    void *flipAddress = nullptr;

    if (!ResolveSymbol(g_videoOutModuleHandle, "sceVideoOutRegisterBuffers", &registerAddress)) return false;
    if (!ResolveSymbol(g_videoOutModuleHandle, "sceVideoOutUnregisterBuffers", &unregisterAddress)) return false;
    if (!ResolveSymbol(g_videoOutModuleHandle, "sceVideoOutSubmitFlip", &flipAddress)) return false;

    if (!InstallDetour(&g_videoRegisterDetour, registerAddress, (void *)&VideoOutRegisterBuffersHook)) return false;
    g_videoRegisterHooked = 1;
    if (!InstallDetour(&g_videoUnregisterDetour, unregisterAddress, (void *)&VideoOutUnregisterBuffersHook)) {
        RestoreDetour(&g_videoRegisterDetour);
        g_videoRegisterHooked = 0;
        return false;
    }
    g_videoUnregisterHooked = 1;
    if (!InstallDetour(&g_videoFlipDetour, flipAddress, (void *)&VideoOutSubmitFlipHook)) {
        RestoreDetour(&g_videoUnregisterDetour);
        RestoreDetour(&g_videoRegisterDetour);
        g_videoUnregisterHooked = 0;
        g_videoRegisterHooked = 0;
        return false;
    }
    g_videoFlipHooked = 1;
    return true;
}
#endif

extern "C" {

ORCHROMA_PUBLIC const char *g_pluginName = "OrbisChromaPro";
ORCHROMA_PUBLIC const char *g_pluginDesc = "DualShock 4 lightbar color engine";
ORCHROMA_PUBLIC const char *g_pluginAuth = "OrbisChromaPro contributors";
ORCHROMA_PUBLIC uint32_t g_pluginVersion = 0x00010000;

ORCHROMA_PUBLIC int32_t plugin_load(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;

#if ORCHROMA_EXPERIMENTAL_FB_READ
    InitializeColorTables();
#endif
    if (!ResolveKernelFunctions()) {
        NotifyText("OrbisChroma Pro: libkernel resolver unavailable");
        return -1;
    }

    g_padModuleHandle = LoadSystemModule("libScePad.sprx");
    if (g_padModuleHandle <= 0) {
        NotifyText("OrbisChroma Pro: unable to load libScePad");
        return -1;
    }

    if (!InstallPadHooks()) {
        NotifyText("OrbisChroma Pro: controller hook setup failed");
        return -1;
    }

#if ORCHROMA_EXPERIMENTAL_FB_READ
    g_videoOutModuleHandle = LoadSystemModule("libSceVideoOut.sprx");
    if (g_videoOutModuleHandle > 0 && InstallVideoOutHooks()) {
        NotifyText("OrbisChroma Pro loaded: experimental framebuffer sampling enabled");
    } else {
        NotifyText("OrbisChroma Pro loaded: framebuffer adapter unavailable; using idle pulse");
    }
#else
    // The safe default deliberately does not dereference GPU-owned display buffers.
    NotifyText("OrbisChroma Pro loaded: controller hooks active; framebuffer reads disabled");
#endif

    return 0;
}

ORCHROMA_PUBLIC int32_t plugin_unload(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;

    const int32_t lastHandle = (int32_t)AtomicLoad32(&g_lastPadHandle);
    AtomicStore32(&g_mode, MODE_OFF);
    if (lastHandle >= 0) RestoreNativeLightBar(lastHandle);

#if ORCHROMA_EXPERIMENTAL_FB_READ
    if (g_videoFlipHooked) RestoreDetour(&g_videoFlipDetour);
    if (g_videoUnregisterHooked) RestoreDetour(&g_videoUnregisterDetour);
    if (g_videoRegisterHooked) RestoreDetour(&g_videoRegisterDetour);
    g_videoFlipHooked = 0;
    g_videoUnregisterHooked = 0;
    g_videoRegisterHooked = 0;
#endif

    if (g_padSetLightBarHooked) RestoreDetour(&g_padSetLightBarDetour);
    if (g_padReadStateHooked) RestoreDetour(&g_padReadStateDetour);
    g_padSetLightBarHooked = 0;
    g_padReadStateHooked = 0;

    NotifyText("OrbisChroma Pro unloaded");
    return 0;
}

ORCHROMA_HIDDEN int32_t module_start(int64_t argc, const void *args) {
    (void)argc;
    (void)args;
    return 0;
}

ORCHROMA_HIDDEN int32_t module_stop(int64_t argc, const void *args) {
    (void)argc;
    (void)args;
    return 0;
}

}
