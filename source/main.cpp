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

// OpenOrbis' FreeBSD-derived headers use these BSD aliases, but the selected
// toolchain configuration does not expose them through sys/types.h.
typedef unsigned short u_short;
typedef unsigned int u_int;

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

static const uint32_t kModeDebounceMs = 550;
static const uint32_t kLedUpdateHz = 60;
static const uint32_t kBlackThreshold = 7;
static const uint32_t kMaxPadReadCount = 64;

enum ChromaMode : uint32_t { MODE_CINEMATIC = 1, MODE_VIVID = 2, MODE_OFF = 3 };

struct Rgb8 { uint8_t r, g, b; };
struct Hsv { float h, s, v; };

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
static HookRecord g_padReadHook, g_padReadStateHook, g_padSetLightBarHook, g_padResetLightBarHook;

static inline uint32_t AtomicLoad32(const volatile uint32_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static inline void AtomicStore32(volatile uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static inline uint64_t AtomicLoad64(const volatile uint64_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static inline void AtomicStore64(volatile uint64_t *p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static inline uint32_t PackRgb(const Rgb8 &c) { return ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b; }
static inline Rgb8 UnpackRgb(uint32_t v) { return {(uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; }
static inline uint8_t ClampByte(float v) { if (v <= 0) return 0; if (v >= 255) return 255; return (uint8_t)(v + 0.5f); }
static uint64_t NowTicks(void) { return sceKernelGetProcessTimeCounter(); }

static void InitializeColorTables(void) {
    if (g_colorTablesReady) return;
    for (uint32_t i = 0; i < 256; ++i) {
        const float linear = (float)i / 255.0f;
        g_gammaLut[i] = ClampByte(powf(linear, 1.0f / 2.2f) * 255.0f);
    }
    g_colorTablesReady = 1;
}

static Hsv RgbToHsv(const Rgb8 &c) {
    const float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    const float mx = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    const float mn = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    const float d = mx - mn;
    Hsv h = {0.0f, mx <= 0.0001f ? 0.0f : d / mx, mx};
    if (d > 0.0001f) {
        if (mx == r) h.h = 60.0f * fmodf((g - b) / d, 6.0f);
        else if (mx == g) h.h = 60.0f * (((b - r) / d) + 2.0f);
        else h.h = 60.0f * (((r - g) / d) + 4.0f);
        if (h.h < 0) h.h += 360.0f;
    }
    return h;
}

static Rgb8 HsvToRgb(const Hsv &h) {
    const float c = h.v * h.s;
    const float x = c * (1.0f - fabsf(fmodf(h.h / 60.0f, 2.0f) - 1.0f));
    const float m = h.v - c;
    float r = 0, g = 0, b = 0;
    if (h.h < 60) { r=c; g=x; }
    else if (h.h < 120) { r=x; g=c; }
    else if (h.h < 180) { g=c; b=x; }
    else if (h.h < 240) { g=x; b=c; }
    else if (h.h < 300) { r=x; b=c; }
    else { r=c; b=x; }
    return {ClampByte((r+m)*255), ClampByte((g+m)*255), ClampByte((b+m)*255)};
}

static Rgb8 EnhanceNativeColor(const Rgb8 &input, uint32_t mode) {
    Hsv h = RgbToHsv(input);
    if (h.s >= 0.075f) {
        h.s *= mode == MODE_VIVID ? 1.55f : 1.18f;
        if (h.s > 1) h.s = 1;
    }
    h.v *= mode == MODE_VIVID ? 1.06f : 0.94f;
    if (h.v > 1) h.v = 1;
    return HsvToRgb(h);
}

static Rgb8 MidnightBreathingColor(uint64_t ticks) {
    const uint64_t f = g_tickFrequency ? g_tickFrequency : 1;
    const uint64_t period = f > UINT64_MAX / 5u ? UINT64_MAX : f * 5u;
    const float phase = period ? (float)(ticks % period) / (float)period : 0;
    const float tri = phase < 0.5f ? phase * 2.0f : (1.0f - phase) * 2.0f;
    const float v = 0.14f + 0.34f * tri;
    return {ClampByte(5*v), ClampByte(15*v), ClampByte(62*v)};
}

static bool IsNearBlack(const Rgb8 &c) { return c.r <= kBlackThreshold && c.g <= kBlackThreshold && c.b <= kBlackThreshold; }
static Rgb8 ApplyGamma(const Rgb8 &c) { return {g_gammaLut[c.r], g_gammaLut[c.g], g_gammaLut[c.b]}; }

// The pinned OpenOrbis headers used by CI do not declare the newer debug
// output helper. GoldHEN's Common.h exposes klog through stdio instead.
// These are debug-log messages, not on-screen PlayStation notifications.
static void LogText(const char *message) {
    if (message) klog("[OrbisChroma Pro] %s\n", message);
}
static void LogMode(uint32_t mode) {
    if (mode == MODE_CINEMATIC) LogText("Cinematic Mode");
    else if (mode == MODE_VIVID) LogText("Vivid Action Mode");
    else LogText("OFF - native lightbar");
}

static bool ResolveKernelFunctions(void) {
    g_dlsym = &sceKernelDlsym;
    g_loadStartModule = &sceKernelLoadStartModule;
    return g_dlsym && g_loadStartModule;
}

static int32_t LoadSystemModule(const char *name) {
    if (!name || !g_loadStartModule) return -1;
    char path[256];
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    if (sandbox && sandbox[0]) {
        int n = snprintf(path, sizeof(path), "/%s/common/lib/%s", sandbox, name);
        if (n > 0 && (size_t)n < sizeof(path)) {
            int32_t h = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
            if (h > 0) return h;
        }
    }
    int n = snprintf(path, sizeof(path), "/system/common/lib/%s", name);
    if (n <= 0 || (size_t)n >= sizeof(path)) return -1;
    int32_t h = (int32_t)g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
    return h > 0 ? h : -1;
}

static bool ResolveSymbol(int32_t module, const char *name, void **address) {
    if (module <= 0 || !name || !address || !g_dlsym) return false;
    *address = nullptr;
    return g_dlsym(module, name, address) >= 0 && *address != nullptr;
}

static void ReleaseDetourStorage(HookRecord *r, bool restoreCode) {
    if (!r) return;
    Detour *d = &r->detour;
    if (restoreCode && r->installed && d->StubPtr) {
        Detour_RestoreFunction(d);
        if (r->target && r->patchedSize)
            sceKernelMprotect(r->target, r->patchedSize, r->originalProtection);
    }
    if (d->StubPtr && d->StubSize) sceKernelMunmap(d->StubPtr, d->StubSize);
    if (d->TrampolinePtr) sceKernelMunmap(d->TrampolinePtr, sizeof(d->JumpInstructions64));
    memset(r, 0, sizeof(*r));
}

static bool InstallDetour(HookRecord *r, void *target, void *hook) {
    if (!r || !target || !hook) return false;
    memset(r, 0, sizeof(*r));

    void *regionStart = nullptr, *regionEnd = nullptr;
    int32_t protection = 0;
    if (sceKernelQueryMemoryProtection(target, &regionStart, &regionEnd, &protection) < 0)
        return false;
    if (!regionStart || !regionEnd ||
        (uintptr_t)target < (uintptr_t)regionStart ||
        (uintptr_t)regionEnd <= (uintptr_t)target ||
        !(protection & VM_PROT_EXECUTE))
        return false;

    // Save these before calling the SDK: its detour routine changes the
    // target page protection before it allocates the executable stub.
    r->target = target;
    r->originalProtection = protection;
    Detour_Construct(&r->detour, DetourMode_x64);
    void *stub = Detour_DetourFunction(&r->detour, (uint64_t)target, hook);

    if (!stub) {
        // Stub allocation can fail after the SDK has already changed the
        // target to RWX. No code patch was written in that failure path.
        const size_t attemptedPatchSize = r->detour.StubSize > sizeof(r->detour.JumpInstructions64)
            ? r->detour.StubSize - sizeof(r->detour.JumpInstructions64)
            : sizeof(r->detour.JumpInstructions64);
        sceKernelMprotect(target, attemptedPatchSize, protection);
        ReleaseDetourStorage(r, false);
        return false;
    }

    r->patchedSize = r->detour.StubSize > sizeof(r->detour.JumpInstructions64)
        ? r->detour.StubSize - sizeof(r->detour.JumpInstructions64) : 0;
    const uintptr_t targetAddress = (uintptr_t)target;
    const uintptr_t regionEndAddress = (uintptr_t)regionEnd;
    const bool patchRangeValid = regionEndAddress > targetAddress &&
        r->patchedSize > 0 && r->patchedSize <= (size_t)(regionEndAddress - targetAddress);
    if (stub != r->detour.StubPtr ||
        r->patchedSize < sizeof(r->detour.JumpInstructions64) || !patchRangeValid) {
        Detour_RestoreFunction(&r->detour);
        sceKernelMprotect(target, r->patchedSize ? r->patchedSize : sizeof(r->detour.JumpInstructions64), protection);
        ReleaseDetourStorage(r, false);
        return false;
    }

    r->installed = 1;
    // The SDK leaves the patched target page RWX. Restore the protection
    // captured before installation immediately, not only during unload.
    if (sceKernelMprotect(target, r->patchedSize, protection) < 0) {
        Detour_RestoreFunction(&r->detour);
        sceKernelMprotect(target, r->patchedSize, protection);
        r->installed = 0;
        ReleaseDetourStorage(r, false);
        return false;
    }
    return true;
}

static int32_t OriginalPadRead(int32_t h, OrbisPadData *d, int32_t n) {
    if (!g_padReadHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadReadFn>(g_padReadHook.detour.StubPtr)(h,d,n);
}
static int32_t OriginalPadReadState(int32_t h, OrbisPadData *d) {
    if (!g_padReadStateHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadReadStateFn>(g_padReadStateHook.detour.StubPtr)(h,d);
}
static int32_t OriginalPadSetLightBar(int32_t h, OrbisPadColor *c) {
    if (!g_padSetLightBarHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadSetLightBarFn>(g_padSetLightBarHook.detour.StubPtr)(h,c);
}
static int32_t OriginalPadResetLightBar(int32_t h) {
    if (!g_padResetLightBarHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadResetLightBarFn>(g_padResetLightBarHook.detour.StubPtr)(h);
}

static void RestoreNativeLightBar(int32_t handle) {
    if (handle < 0) return;
    if (AtomicLoad32(&g_hasNativeColor)) {
        Rgb8 c = UnpackRgb(AtomicLoad32(&g_nativeColor));
        OrbisPadColor color = {c.r,c.g,c.b,0};
        OriginalPadSetLightBar(handle,&color);
    } else if (g_padResetLightBarHook.installed) OriginalPadResetLightBar(handle);
}

static int32_t ApplyCurrentLedColor(int32_t handle, uint64_t now) {
    if (handle < 0 || AtomicLoad32(&g_mode) == MODE_OFF || !g_padSetLightBarHook.detour.StubPtr)
        return -1;
    const uint64_t f = g_tickFrequency ? g_tickFrequency : 1;
    const uint64_t rawInterval = f / kLedUpdateHz;
    const uint64_t interval = rawInterval ? rawInterval : 1;
    const uint64_t previousTick = AtomicLoad64(&g_lastLedTick);
    if (previousTick && now >= previousTick && now - previousTick < interval) return 0;
    AtomicStore64(&g_lastLedTick, now);

    const uint32_t mode = AtomicLoad32(&g_mode);
    const bool hasNative = AtomicLoad32(&g_hasNativeColor) != 0;
    const Rgb8 native = UnpackRgb(AtomicLoad32(&g_nativeColor));
    const bool idle = !hasNative || IsNearBlack(native);
    const Rgb8 target = idle ? MidnightBreathingColor(now) : EnhanceNativeColor(native,mode);
    Rgb8 output = target;

    if (AtomicLoad32(&g_outputInitialized)) {
        const Rgb8 prev = UnpackRgb(AtomicLoad32(&g_outputColor));
        const int dr=abs((int)target.r-prev.r), dg=abs((int)target.g-prev.g), db=abs((int)target.b-prev.b);
        const int delta = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
        const float alpha = mode == MODE_VIVID ? 0.92f : delta >= 88 ? 0.88f : idle ? 0.22f : 0.12f;
        output = {ClampByte(prev.r+(target.r-prev.r)*alpha),
                  ClampByte(prev.g+(target.g-prev.g)*alpha),
                  ClampByte(prev.b+(target.b-prev.b)*alpha)};
    } else AtomicStore32(&g_outputInitialized,1);

    AtomicStore32(&g_outputColor,PackRgb(output));
    Rgb8 led = ApplyGamma(output);
    OrbisPadColor color = {led.r,led.g,led.b,0};
    return OriginalPadSetLightBar(handle,&color);
}

static void CycleMode(int32_t handle) {
    uint32_t mode = AtomicLoad32(&g_mode);
    mode = mode >= MODE_OFF ? MODE_CINEMATIC : mode + 1u;
    AtomicStore32(&g_mode,mode);
    AtomicStore64(&g_lastLedTick,0);
    AtomicStore32(&g_outputInitialized,0);
    if (mode == MODE_OFF) RestoreNativeLightBar(handle);
    else ApplyCurrentLedColor(handle,NowTicks());
    LogMode(mode);
}

static void ProcessPadSample(int32_t handle, const OrbisPadData *data) {
    if (handle < 0 || !data) return;
    AtomicStore32(&g_lastPadHandle,(uint32_t)handle);
    const uint32_t required = ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD;
    const bool pressed = (data->buttons & required) == required;
    const uint32_t wasDown = __atomic_exchange_n(&g_hotkeyDown,pressed?1u:0u,__ATOMIC_ACQ_REL);
    if (pressed && !wasDown) {
        const uint64_t now=NowTicks(), previous=AtomicLoad64(&g_lastHotkeyTick);
        const uint64_t debounce = g_tickFrequency > UINT64_MAX / kModeDebounceMs
            ? UINT64_MAX
            : (g_tickFrequency * kModeDebounceMs) / 1000u;
        if (!previous || now<previous || now-previous>=debounce) {
            AtomicStore64(&g_lastHotkeyTick,now);
            CycleMode(handle);
        }
    }
    if (AtomicLoad32(&g_mode)!=MODE_OFF) ApplyCurrentLedColor(handle,NowTicks());
}

static int32_t PadReadHook(int32_t h, OrbisPadData *d, int32_t count) {
    int32_t result=OriginalPadRead(h,d,count);
    if (result>0 && d && count>0 && count<=(int32_t)kMaxPadReadCount) {
        int32_t available=result<count?result:count;
        for(int32_t i=0;i<available;++i) ProcessPadSample(h,&d[i]);
    }
    return result;
}
static int32_t PadReadStateHook(int32_t h, OrbisPadData *d) {
    int32_t result=OriginalPadReadState(h,d);
    if(result==0 && d) ProcessPadSample(h,d);
    return result;
}
static int32_t PadSetLightBarHook(int32_t h, OrbisPadColor *c) {
    if(!c) return OriginalPadSetLightBar(h,c);
    AtomicStore32(&g_nativeColor,PackRgb({c->r,c->g,c->b}));
    AtomicStore32(&g_hasNativeColor,1);
    if(h>=0) AtomicStore32(&g_lastPadHandle,(uint32_t)h);
    if(AtomicLoad32(&g_mode)==MODE_OFF) return OriginalPadSetLightBar(h,c);
    return ApplyCurrentLedColor(h,NowTicks());
}
static int32_t PadResetLightBarHook(int32_t h) {
    AtomicStore32(&g_hasNativeColor,0);
    AtomicStore32(&g_outputInitialized,0);
    if(h>=0) AtomicStore32(&g_lastPadHandle,(uint32_t)h);
    if(AtomicLoad32(&g_mode)==MODE_OFF) return OriginalPadResetLightBar(h);
    return ApplyCurrentLedColor(h,NowTicks());
}

static bool InstallPadHooks(void) {
    void *readAddress=nullptr,*readStateAddress=nullptr,*setAddress=nullptr,*resetAddress=nullptr;
    const bool haveRead=ResolveSymbol(g_padModuleHandle,"scePadRead",&readAddress);
    const bool haveReadState=ResolveSymbol(g_padModuleHandle,"scePadReadState",&readStateAddress);
    if(!ResolveSymbol(g_padModuleHandle,"scePadSetLightBar",&setAddress)) return false;
    const bool haveReset=ResolveSymbol(g_padModuleHandle,"scePadResetLightBar",&resetAddress);

    if(!InstallDetour(&g_padSetLightBarHook,setAddress,(void *)&PadSetLightBarHook)) return false;
    if(haveRead) InstallDetour(&g_padReadHook,readAddress,(void *)&PadReadHook);
    if(haveReadState) InstallDetour(&g_padReadStateHook,readStateAddress,(void *)&PadReadStateHook);
    if(haveReset) InstallDetour(&g_padResetLightBarHook,resetAddress,(void *)&PadResetLightBarHook);

    if(!g_padReadHook.installed && !g_padReadStateHook.installed) {
        ReleaseDetourStorage(&g_padSetLightBarHook,true);
        ReleaseDetourStorage(&g_padResetLightBarHook,true);
        return false;
    }
    return true;
}

static void UninstallPadHooks(void) {
    int32_t handle=(int32_t)AtomicLoad32(&g_lastPadHandle);
    if(handle>=0) RestoreNativeLightBar(handle);
    ReleaseDetourStorage(&g_padResetLightBarHook,true);
    ReleaseDetourStorage(&g_padSetLightBarHook,true);
    ReleaseDetourStorage(&g_padReadStateHook,true);
    ReleaseDetourStorage(&g_padReadHook,true);
}

extern "C" {
ORCHROMA_EXPORT const char *g_pluginName="OrbisChromaPro";
ORCHROMA_EXPORT const char *g_pluginDesc="Adaptive DualShock 4 lightbar enhancement";
ORCHROMA_EXPORT const char *g_pluginAuth="OrbisChromaPro contributors";
ORCHROMA_EXPORT uint32_t g_pluginVersion=0x00020000;

ORCHROMA_EXPORT int32_t plugin_load(int32_t argc,const char *argv[]) {
    (void)argc; (void)argv;
    InitializeColorTables();
    g_tickFrequency=sceKernelGetProcessTimeCounterFrequency();
    if(!g_tickFrequency) g_tickFrequency=1;
    if(!ResolveKernelFunctions()) { LogText("libkernel resolver unavailable"); return -1; }
    g_padModuleHandle=LoadSystemModule("libScePad.sprx");
    if(g_padModuleHandle<=0) { LogText("could not load libScePad"); return -1; }
    if(!InstallPadHooks()) {
        LogText("controller hook setup failed");
        UninstallPadHooks();
        return -1;
    }
    AtomicStore32(&g_mode,MODE_CINEMATIC);
    AtomicStore64(&g_lastLedTick,0);
    AtomicStore32(&g_outputInitialized,0);
    LogText("loaded: adaptive native-colour mode");
    return 0;
}
ORCHROMA_EXPORT int32_t plugin_unload(int32_t argc,const char *argv[]) {
    (void)argc; (void)argv;
    AtomicStore32(&g_mode,MODE_OFF);
    UninstallPadHooks();
    LogText("unloaded");
    return 0;
}
ORCHROMA_HIDDEN int32_t module_start(int64_t argc,const void *args) { (void)argc; (void)args; return 0; }
ORCHROMA_HIDDEN int32_t module_stop(int64_t argc,const void *args) { (void)argc; (void)args; return 0; }
}
