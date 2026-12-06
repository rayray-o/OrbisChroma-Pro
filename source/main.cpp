// OrbisChroma Pro - GoldHEN userland plugin
// OpenOrbis PS4 Toolchain + GoldHEN_Plugins_SDK
//
// This build enhances the game's requested DS4 lightbar color. It does not
// claim to capture the HDMI/display framebuffer. GPU buffer pointers are not
// treated as CPU-readable merely because an address or pixel format is known.

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <orbis/Pad.h>
#include <orbis/libkernel.h>

#include "Common.h"
#include "Detour.h"

#if defined(__GNUC__)
#define ORCHROMA_EXPORT __attribute__((visibility("default")))
#define ORCHROMA_HIDDEN __attribute__((weak, visibility("hidden")))
#else
#define ORCHROMA_EXPORT
#define ORCHROMA_HIDDEN
#endif

static const char kPluginIcon[] = "cxml://psnotification/tex_icon_system";
static const uint32_t kModeDebounceMs = 550;
static const uint32_t kLedUpdateHz = 60;
static const uint32_t kBlackThreshold = 7;
static const uint32_t kMaxPadReadCount = 64;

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

struct HookRecord {
    Detour detour;
    void *target;
    size_t patchedSize;
    int32_t originalProtection;
    uint32_t installed;
};

using KernelDlsymFn = int32_t (*)(int32_t, const char *, void **);
using KernelLoadStartModuleFn = uint32_t (*)(const char *, size_t, const void *, uint32_t, void *, void *);
using PadReadFn = int32_t (*)(int32_t, OrbisPadData *, int32_t);
using PadReadStateFn = int32_t (*)(int32_t, OrbisPadData *);
using PadSetLightBarFn = int32_t (*)(int32_t, OrbisPadColor *);
using PadResetLightBarFn = int32_t (*)(int32_t);

static volatile uint32_t g_mode = MODE_CINEMATIC;
static volatile uint32_t g_lastPadHandle = 0xFFFFFFFFu;
static volatile uint32_t g_hotkeyDown = 0;
static volatile uint32_t g_hasNativeColor = 0;
static volatile uint32_t g_nativeColor = 0;
static volatile uint32_t g_outputColor = 0x06152Fu;
static volatile uint32_t g_outputInitialized = 0;
static volatile uint64_t g_lastHotkeyTick = 0;
static volatile uint64_t g_lastLedTick = 0;
static uint64_t g_tickFrequency = 1;
static uint8_t g_gammaLut[256];
static uint32_t g_colorTablesReady = 0;

static KernelDlsymFn g_dlsym = nullptr;
static KernelLoadStartModuleFn g_loadStartModule = nullptr;
static int32_t g_padModuleHandle = -1;

static HookRecord g_padReadHook;
static HookRecord g_padReadStateHook;
static HookRecord g_padSetLightBarHook;
static HookRecord g_padResetLightBarHook;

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

static uint64_t NowTicks(void) {
    return sceKernelGetProcessTimeCounter();
}

static void InitializeColorTables(void) {
    if (g_colorTablesReady) return;

    // A precomputed LED response curve keeps floating-point power calls out
    // of all controller hooks. The DS4 LED response varies by hardware batch;
    // this conservative curve is a tunable starting point, not a calibration claim.
    for (uint32_t i = 0; i < 256; ++i) {
        const float linear = (float)i / 255.0f;
        g_gammaLut[i] = ClampByte(powf(linear, 1.0f / 2.2f) * 255.0f);
    }
    g_colorTablesReady = 1;
}

static Hsv RgbToHsv(const Rgb8 &color) {
    const float r = (float)color.r / 255.0f;
    const float g = (float)color.g / 255.0f;
    const float b = (float)color.b / 255.0f;
    const float maxValue = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    const float minValue = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    const float delta = maxValue - minValue;

    Hsv hsv;
    hsv.h = 0.0f;
    hsv.s = maxValue <= 0.0001f ? 0.0f : delta / maxValue;
    hsv.v = maxValue;

    if (delta > 0.0001f) {
        if (maxValue == r) {
            hsv.h = 60.0f * fmodf((g - b) / delta, 6.0f);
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
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;

    if (hsv.h < 60.0f)       { r = c; g = x; }
    else if (hsv.h < 120.0f) { r = x; g = c; }
    else if (hsv.h < 180.0f) { g = c; b = x; }
    else if (hsv.h < 240.0f) { g = x; b = c; }
    else if (hsv.h < 300.0f) { r = x; b = c; }
    else                    { r = c; b = x; }

    Rgb8 result;
    result.r = ClampByte((r + m) * 255.0f);
    result.g = ClampByte((g + m) * 255.0f);
    result.b = ClampByte((b + m) * 255.0f);
    return result;
}

static Rgb8 EnhanceNativeColor(const Rgb8 &input, uint32_t mode) {
    Hsv hsv = RgbToHsv(input);

    // Keep neutral game colours neutral; boost genuinely coloured effects.
    if (hsv.s >= 0.075f) {
        const float saturationScale = mode == MODE_VIVID ? 1.55f : 1.18f;
        hsv.s *= saturationScale;
        if (hsv.s > 1.0f) hsv.s = 1.0f;
    }

    const float valueScale = mode == MODE_VIVID ? 1.06f : 0.94f;
    hsv.v *= valueScale;
    if (hsv.v > 1.0f) hsv.v = 1.0f;
    return HsvToRgb(hsv);
}

static Rgb8 MidnightBreathingColor(uint64_t nowTicks) {
    const uint64_t frequency = g_tickFrequency == 0 ? 1 : g_tickFrequency;
    const uint64_t period = frequency > UINT64_MAX / 5u ? UINT64_MAX : frequency * 5u;
    const uint64_t phaseTicks = period == 0 ? 0 : (nowTicks % period);
    const float phase = period == 0 ? 0.0f : (float)phaseTicks / (float)period;
    const float triangle = phase < 0.5f ? phase * 2.0f : (1.0f - phase) * 2.0f;
    const float brightness = 0.14f + (0.34f * triangle);

    Rgb8 color;
    color.r = ClampByte(5.0f * brightness);
    color.g = ClampByte(15.0f * brightness);
    color.b = ClampByte(62.0f * brightness);
    return color;
}

static bool IsNearBlack(const Rgb8 &color) {
    return color.r <= kBlackThreshold && color.g <= kBlackThreshold && color.b <= kBlackThreshold;
}

static Rgb8 ApplyGamma(const Rgb8 &input) {
    Rgb8 result;
    result.r = g_gammaLut[input.r];
    result.g = g_gammaLut[input.g];
    result.b = g_gammaLut[input.b];
    return result;
}

static void NotifyText(const char *message) {
    if (message == nullptr) return;

    OrbisNotificationRequest request;
    memset(&request, 0, sizeof(request));
    request.type = NotificationRequest;
    request.targetId = -1;
    request.useIconImageUri = 1;
    strncpy(request.message, message, sizeof(request.message) - 1);
    strncpy(request.iconUri, kPluginIcon, sizeof(request.iconUri) - 1);
    sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
}

static void NotifyMode(uint32_t mode) {
    if (mode == MODE_CINEMATIC) {
        NotifyText("OrbisChroma Pro: Cinematic Mode");
    } else if (mode == MODE_VIVID) {
        NotifyText("OrbisChroma Pro: Vivid Action Mode");
    } else {
        NotifyText("OrbisChroma Pro: OFF - native lightbar");
    }
}

static bool ResolveKernelFunctions(void) {
    // These imported libkernel exports bootstrap dlsym-based resolution of
    // optional system-library entry points. No firmware offsets are used.
    g_dlsym = &sceKernelDlsym;
    g_loadStartModule = &sceKernelLoadStartModule;
    return g_dlsym != nullptr && g_loadStartModule != nullptr;
}

static int32_t LoadSystemModule(const char *moduleName) {
    if (moduleName == nullptr || g_loadStartModule == nullptr) return -1;

    char path[256];
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    if (sandbox != nullptr && sandbox[0] != '\0') {
        const int written = snprintf(path, sizeof(path), "/%s/common/lib/%s", sandbox, moduleName);
        if (written > 0 && (size_t)written < sizeof(path)) {
            const int32_t handle = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
            if (handle > 0) return handle;
        }
    }

    const int written = snprintf(path, sizeof(path), "/system/common/lib/%s", moduleName);
    if (written <= 0 || (size_t)written >= sizeof(path)) return -1;
    const int32_t handle = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
    return handle > 0 ? handle : -1;
}

static bool ResolveSymbol(int32_t moduleHandle, const char *symbolName, void **symbolAddress) {
    if (moduleHandle <= 0 || symbolName == nullptr || symbolAddress == nullptr || g_dlsym == nullptr) {
        return false;
    }

    *symbolAddress = nullptr;
    const int32_t result = g_dlsym(moduleHandle, symbolName, symbolAddress);
    return result >= 0 && *symbolAddress != nullptr;
}

static void ReleaseDetourStorage(HookRecord *record, bool restoreCode) {
    if (record == nullptr) return;

    Detour *detour = &record->detour;
    if (restoreCode && record->installed && detour->StubPtr != nullptr) {
        Detour_RestoreFunction(detour);
        if (record->target != nullptr && record->patchedSize != 0) {
            // The SDK detour helper changes the target page to RWX. Restore the
            // protection observed before installing this hook.
            sceKernelMprotect(record->target, record->patchedSize, record->originalProtection);
        }
    }

    if (detour->StubPtr != nullptr && detour->StubSize != 0) {
        sceKernelMunmap(detour->StubPtr, detour->StubSize);
    }
    if (detour->TrampolinePtr != nullptr) {
        sceKernelMunmap(detour->TrampolinePtr, sizeof(detour->JumpInstructions64));
    }
    memset(record, 0, sizeof(*record));
}

static bool InstallDetour(HookRecord *record, void *target, void *hook) {
    if (record == nullptr || target == nullptr || hook == nullptr) return false;
    memset(record, 0, sizeof(*record));

    void *regionStart = nullptr;
    void *regionEnd = nullptr;
    int32_t protection = 0;
    if (sceKernelQueryMemoryProtection(target, &regionStart, &regionEnd, &protection) < 0) {
        return false;
    }
    if (regionStart == nullptr || regionEnd == nullptr || (uintptr_t)regionEnd <= (uintptr_t)target) {
        return false;
    }

    Detour_Construct(&record->detour, DetourMode_x64);
    void *stub = Detour_DetourFunction(&record->detour, (uint64_t)target, hook);
    if (stub == nullptr) {
        // A failed SDK detour may already have allocated its trampoline page.
        ReleaseDetourStorage(record, false);
        return false;
    }

    record->target = target;
    record->patchedSize = record->detour.StubSize > sizeof(record->detour.JumpInstructions64)
        ? record->detour.StubSize - sizeof(record->detour.JumpInstructions64) : 0;
    record->originalProtection = protection;
    record->installed = 1;
    return record->patchedSize >= sizeof(record->detour.JumpInstructions64);
}

static int32_t OriginalPadRead(int32_t handle, OrbisPadData *data, int32_t count) {
    if (g_padReadHook.detour.StubPtr == nullptr) return -1;
    const PadReadFn original = reinterpret_cast<PadReadFn>(g_padReadHook.detour.StubPtr);
    return original(handle, data, count);
}

static int32_t OriginalPadReadState(int32_t handle, OrbisPadData *data) {
    if (g_padReadStateHook.detour.StubPtr == nullptr) return -1;
    const PadReadStateFn original = reinterpret_cast<PadReadStateFn>(g_padReadStateHook.detour.StubPtr);
    return original(handle, data);
}

static int32_t OriginalPadSetLightBar(int32_t handle, OrbisPadColor *color) {
    if (g_padSetLightBarHook.detour.StubPtr == nullptr) return -1;
    const PadSetLightBarFn original = reinterpret_cast<PadSetLightBarFn>(g_padSetLightBarHook.detour.StubPtr);
    return original(handle, color);
}

static int32_t OriginalPadResetLightBar(int32_t handle) {
    if (g_padResetLightBarHook.detour.StubPtr == nullptr) return -1;
    const PadResetLightBarFn original = reinterpret_cast<PadResetLightBarFn>(g_padResetLightBarHook.detour.StubPtr);
    return original(handle);
}

static void RestoreNativeLightBar(int32_t handle) {
    if (handle < 0) return;

    if (AtomicLoad32(&g_hasNativeColor)) {
        const Rgb8 native = UnpackRgb(AtomicLoad32(&g_nativeColor));
        OrbisPadColor color = { native.r, native.g, native.b, 0 };
        OriginalPadSetLightBar(handle, &color);
    } else if (g_padResetLightBarHook.installed) {
        OriginalPadResetLightBar(handle);
    }
}

static void ApplyCurrentLedColor(int32_t handle, uint64_t nowTicks) {
    if (handle < 0 || AtomicLoad32(&g_mode) == MODE_OFF || g_padSetLightBarHook.detour.StubPtr == nullptr) {
        return;
    }

    const uint64_t frequency = g_tickFrequency == 0 ? 1 : g_tickFrequency;
    const uint64_t interval = frequency / kLedUpdateHz;
    const uint64_t previousTick = AtomicLoad64(&g_lastLedTick);
    if (previousTick != 0 && nowTicks >= previousTick && (nowTicks - previousTick) < interval) {
        return;
    }
    AtomicStore64(&g_lastLedTick, nowTicks);

    const uint32_t mode = AtomicLoad32(&g_mode);
    Rgb8 target;
    const bool hasNative = AtomicLoad32(&g_hasNativeColor) != 0;
    const Rgb8 native = UnpackRgb(AtomicLoad32(&g_nativeColor));
    const bool useIdlePulse = !hasNative || IsNearBlack(native);

    if (useIdlePulse) {
        target = MidnightBreathingColor(nowTicks);
    } else {
        target = EnhanceNativeColor(native, mode);
    }

    Rgb8 output = target;
    if (AtomicLoad32(&g_outputInitialized)) {
        const Rgb8 previous = UnpackRgb(AtomicLoad32(&g_outputColor));
        const int dr = abs((int)target.r - (int)previous.r);
        const int dg = abs((int)target.g - (int)previous.g);
        const int db = abs((int)target.b - (int)previous.b);
        const int delta = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);

        float alpha;
        if (mode == MODE_VIVID) alpha = 0.92f;
        else if (delta >= 88) alpha = 0.88f; // flash / abrupt game-lightbar transition
        else if (useIdlePulse) alpha = 0.22f;
        else alpha = 0.12f;                  // slower cinematic fade

        output.r = ClampByte((float)previous.r + ((float)target.r - (float)previous.r) * alpha);
        output.g = ClampByte((float)previous.g + ((float)target.g - (float)previous.g) * alpha);
        output.b = ClampByte((float)previous.b + ((float)target.b - (float)previous.b) * alpha);
    } else {
        AtomicStore32(&g_outputInitialized, 1);
    }

    AtomicStore32(&g_outputColor, PackRgb(output));
    const Rgb8 ledOutput = ApplyGamma(output);
    OrbisPadColor color = { ledOutput.r, ledOutput.g, ledOutput.b, 0 };
    OriginalPadSetLightBar(handle, &color);
}

static void CycleMode(int32_t handle) {
    uint32_t mode = AtomicLoad32(&g_mode);
    mode = mode >= MODE_OFF ? MODE_CINEMATIC : mode + 1u;
    AtomicStore32(&g_mode, mode);
    AtomicStore64(&g_lastLedTick, 0);
    AtomicStore32(&g_outputInitialized, 0);

    if (mode == MODE_OFF) {
        RestoreNativeLightBar(handle);
    } else {
        ApplyCurrentLedColor(handle, NowTicks());
    }
    NotifyMode(mode);
}

static void ProcessPadSample(int32_t handle, const OrbisPadData *data) {
    if (handle < 0 || data == nullptr) return;
    AtomicStore32(&g_lastPadHandle, (uint32_t)handle);

    const uint32_t required = ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD;
    const bool pressed = (data->buttons & required) == required;
    const uint32_t wasDown = __atomic_exchange_n(&g_hotkeyDown, pressed ? 1u : 0u, __ATOMIC_ACQ_REL);

    if (pressed && wasDown == 0) {
        const uint64_t now = NowTicks();
        const uint64_t previous = AtomicLoad64(&g_lastHotkeyTick);
        const uint64_t debounce = (g_tickFrequency * kModeDebounceMs) / 1000u;
        if (previous == 0 || now < previous || (now - previous) >= debounce) {
            AtomicStore64(&g_lastHotkeyTick, now);
            CycleMode(handle);
        }
    }

    if (AtomicLoad32(&g_mode) != MODE_OFF) {
        ApplyCurrentLedColor(handle, NowTicks());
    }
}

static int32_t PadReadHook(int32_t handle, OrbisPadData *data, int32_t count) {
    const int32_t result = OriginalPadRead(handle, data, count);
    if (result > 0 && data != nullptr && count > 0 && count <= (int32_t)kMaxPadReadCount) {
        const int32_t available = result < count ? result : count;
        for (int32_t i = 0; i < available; ++i) {
            ProcessPadSample(handle, &data[i]);
        }
    }
    return result;
}

static int32_t PadReadStateHook(int32_t handle, OrbisPadData *data) {
    const int32_t result = OriginalPadReadState(handle, data);
    if (result == 0 && data != nullptr) {
        ProcessPadSample(handle, data);
    }
    return result;
}

static int32_t PadSetLightBarHook(int32_t handle, OrbisPadColor *color) {
    if (color == nullptr) return OriginalPadSetLightBar(handle, color);

    const Rgb8 native = { color->r, color->g, color->b };
    AtomicStore32(&g_nativeColor, PackRgb(native));
    AtomicStore32(&g_hasNativeColor, 1);
    if (handle >= 0) AtomicStore32(&g_lastPadHandle, (uint32_t)handle);

    if (AtomicLoad32(&g_mode) == MODE_OFF) {
        return OriginalPadSetLightBar(handle, color);
    }

    ApplyCurrentLedColor(handle, NowTicks());
    return 0;
}

static int32_t PadResetLightBarHook(int32_t handle) {
    AtomicStore32(&g_hasNativeColor, 0);
    AtomicStore32(&g_outputInitialized, 0);
    if (handle >= 0) AtomicStore32(&g_lastPadHandle, (uint32_t)handle);

    if (AtomicLoad32(&g_mode) == MODE_OFF) {
        return OriginalPadResetLightBar(handle);
    }

    ApplyCurrentLedColor(handle, NowTicks());
    return 0;
}

static bool InstallPadHooks(void) {
    void *readAddress = nullptr;
    void *readStateAddress = nullptr;
    void *setLightBarAddress = nullptr;
    void *resetLightBarAddress = nullptr;

    const bool haveRead = ResolveSymbol(g_padModuleHandle, "scePadRead", &readAddress);
    const bool haveReadState = ResolveSymbol(g_padModuleHandle, "scePadReadState", &readStateAddress);
    if (!ResolveSymbol(g_padModuleHandle, "scePadSetLightBar", &setLightBarAddress)) {
        return false;
    }
    const bool haveReset = ResolveSymbol(g_padModuleHandle, "scePadResetLightBar", &resetLightBarAddress);

    if (!InstallDetour(&g_padSetLightBarHook, setLightBarAddress, (void *)&PadSetLightBarHook)) {
        return false;
    }

    if (haveRead) {
        InstallDetour(&g_padReadHook, readAddress, (void *)&PadReadHook);
    }
    if (haveReadState) {
        InstallDetour(&g_padReadStateHook, readStateAddress, (void *)&PadReadStateHook);
    }
    if (haveReset) {
        InstallDetour(&g_padResetLightBarHook, resetLightBarAddress, (void *)&PadResetLightBarHook);
    }

    if (!g_padReadHook.installed && !g_padReadStateHook.installed) {
        ReleaseDetourStorage(&g_padSetLightBarHook, true);
        ReleaseDetourStorage(&g_padResetLightBarHook, true);
        return false;
    }
    return true;
}

static void UninstallPadHooks(void) {
    // Restore the most recently observed game-requested colour before removing
    // the lightbar hook, so the title resumes owning the DS4 LED.
    const int32_t handle = (int32_t)AtomicLoad32(&g_lastPadHandle);
    if (handle >= 0) RestoreNativeLightBar(handle);

    ReleaseDetourStorage(&g_padResetLightBarHook, true);
    ReleaseDetourStorage(&g_padSetLightBarHook, true);
    ReleaseDetourStorage(&g_padReadStateHook, true);
    ReleaseDetourStorage(&g_padReadHook, true);
}

extern "C" {

ORCHROMA_EXPORT const char *g_pluginName = "OrbisChromaPro";
ORCHROMA_EXPORT const char *g_pluginDesc = "Adaptive DualShock 4 lightbar enhancement";
ORCHROMA_EXPORT const char *g_pluginAuth = "OrbisChromaPro contributors";
ORCHROMA_EXPORT uint32_t g_pluginVersion = 0x00020000;

ORCHROMA_EXPORT int32_t plugin_load(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;

    InitializeColorTables();
    g_tickFrequency = sceKernelGetProcessTimeCounterFrequency();
    if (g_tickFrequency == 0) g_tickFrequency = 1;

    if (!ResolveKernelFunctions()) {
        NotifyText("OrbisChroma Pro: libkernel resolver unavailable");
        return -1;
    }

    g_padModuleHandle = LoadSystemModule("libScePad.sprx");
    if (g_padModuleHandle <= 0) {
        NotifyText("OrbisChroma Pro: could not load libScePad");
        return -1;
    }

    if (!InstallPadHooks()) {
        NotifyText("OrbisChroma Pro: controller hook setup failed");
        UninstallPadHooks();
        return -1;
    }

    AtomicStore32(&g_mode, MODE_CINEMATIC);
    AtomicStore64(&g_lastLedTick, 0);
    AtomicStore32(&g_outputInitialized, 0);
    NotifyText("OrbisChroma Pro loaded: adaptive native-colour mode");
    return 0;
}

ORCHROMA_EXPORT int32_t plugin_unload(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;

    AtomicStore32(&g_mode, MODE_OFF);
    UninstallPadHooks();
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
