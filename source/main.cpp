// OrbisChroma Pro - GoldHEN userland PRX
// Conservative symbol-based DS4 lightbar enhancement.
// This does NOT capture HDMI or the game framebuffer.

#include <sys/types.h>

// OpenOrbis' FreeBSD-derived kernel headers use BSD aliases that are not
// exposed by sys/types.h in the pinned CI toolchain configuration. Keep
// these compatibility typedefs before including any <orbis/...> headers.
typedef unsigned short u_short;
typedef unsigned int u_int;

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <orbis/Pad.h>
#include <orbis/libkernel.h>

#include "Common.h"
#include "Detour.h"
#include "HDE64.h"
#include "color_engine.h"
#include "pad_read_contract.h"
#include "hotkey_contract.h"
#include "notification_abi.h"

#if defined(__GNUC__)
#define ORCHROMA_EXPORT __attribute__((visibility("default")))
#define ORCHROMA_HIDDEN __attribute__((visibility("hidden")))
#else
#define ORCHROMA_EXPORT
#define ORCHROMA_HIDDEN
#endif

using orchroma::Rgb8;
using orchroma::MODE_CINEMATIC;
using orchroma::MODE_VIVID;
using orchroma::MODE_OFF;

static const uint32_t kModeDebounceMs = 550;
static const uint32_t kLedUpdateHz = 60;
static const uint32_t kBlackThreshold = 7;
// OpenOrbis Pad defines a 64-entry scePadRead buffer limit. Some older
// pinned toolchain images omit the public macro, so keep the ABI limit local.
static const uint32_t kMaxPadReadCount = ORBIS_CHROMA_PAD_MAX_DATA_NUM;
#ifdef ORBIS_PAD_MAX_DATA_NUM
static_assert(ORBIS_PAD_MAX_DATA_NUM == kMaxPadReadCount,
              "OpenOrbis Pad read limit differs from the documented 64 entries");
#endif
static const uint32_t kPadStateCount = 32;
static const size_t kAbsoluteJumpSize = 14;
static const size_t kMaximumPatchSize = 64;
static const uint32_t kUnloadWaitMs = 2000;
static const uint32_t kUnloadGraceMs = 100;

static_assert(ORBIS_CHROMA_MODE_HOTKEY_MASK ==
                  (ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD),
              "Hotkey mask must remain L1 + R1 + touchpad click");

struct HookRecord {
    Detour detour;
    void *target;
    size_t patchedSize;
    int32_t originalProtection;
    uint32_t installed;
};

struct PadState {
    // 0xFFFFFFFF = empty; 0xFFFFFFFE = being initialized/released.
    volatile uint32_t handle;
    volatile uint32_t hotkeyDown;
    volatile uint32_t hasNativeColor;
    volatile uint32_t nativeColor;
    volatile uint32_t outputColor;
    volatile uint32_t outputInitialized;
    volatile uint64_t lastHotkeyTick;
    volatile uint64_t lastLedTick;
};

using KernelDlsymFn = int32_t (*)(int32_t, const char *, void **);
using KernelLoadStartModuleFn = uint32_t (*)(const char *, size_t, const void *, uint32_t, void *, void *);
using KernelSendNotificationRequestFn = int32_t (*)(int32_t, void *, size_t, int32_t);
using PadReadFn = int32_t (*)(int32_t, OrbisPadData *, int32_t);
using PadReadStateFn = int32_t (*)(int32_t, OrbisPadData *);
using PadSetLightBarFn = int32_t (*)(int32_t, OrbisPadColor *);
using PadResetLightBarFn = int32_t (*)(int32_t);
using PadCloseFn = int32_t (*)(int32_t);

static volatile uint32_t g_mode = MODE_CINEMATIC;
static volatile uint32_t g_shuttingDown = 0;
static volatile uint32_t g_activeCallbacks = 0;
static volatile uint32_t g_padStateLock = 0;
static volatile uint32_t g_inputPollNotificationSent = 0;
static uint64_t g_tickFrequency = 1;
static uint8_t g_gammaLut[256];
static bool g_colorTablesReady = false;

static KernelDlsymFn g_dlsym = nullptr;
static KernelLoadStartModuleFn g_loadStartModule = nullptr;
static int32_t g_padModuleHandle = -1;
static PadState g_padStates[kPadStateCount];

static HookRecord g_padReadHook;
static HookRecord g_padReadStateHook;
static HookRecord g_padSetLightBarHook;
static HookRecord g_padResetLightBarHook;
static HookRecord g_padCloseHook;

static inline uint32_t AtomicLoad32(const volatile uint32_t *value) {
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}
static inline void AtomicStore32(volatile uint32_t *target, uint32_t value) {
    __atomic_store_n(target, value, __ATOMIC_RELEASE);
}
static inline uint64_t AtomicLoad64(const volatile uint64_t *value) {
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}
static inline void AtomicStore64(volatile uint64_t *target, uint64_t value) {
    __atomic_store_n(target, value, __ATOMIC_RELEASE);
}

static inline void LockPadStates(void) {
    while (__atomic_exchange_n(&g_padStateLock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        // The critical section only scans/initializes a tiny fixed array.
    }
}
static inline void UnlockPadStates(void) {
    __atomic_store_n(&g_padStateLock, 0u, __ATOMIC_RELEASE);
}

class CallbackScope {
public:
    CallbackScope() : intercept_(false) {
        __atomic_add_fetch(&g_activeCallbacks, 1u, __ATOMIC_ACQ_REL);
        intercept_ = AtomicLoad32(&g_shuttingDown) == 0;
    }
    ~CallbackScope() {
        __atomic_sub_fetch(&g_activeCallbacks, 1u, __ATOMIC_ACQ_REL);
    }
    bool ShouldIntercept() const { return intercept_; }
private:
    bool intercept_;
    CallbackScope(const CallbackScope &) = delete;
    CallbackScope &operator=(const CallbackScope &) = delete;
};

static uint64_t NowTicks(void) {
    return sceKernelGetProcessTimeCounter();
}

static void LogText(const char *message) {
    if (message) klog("[OrbisChroma Pro] %s\n", message);
}

// Match the OpenOrbis notification ABI with a local, layout-checked request.
// Keep the request zero-initialized and bound all message writes.
static bool SendNotification(const char *message) {
    if (!message || !message[0]) return false;

    OrbisChromaNotificationRequest request = {};
    request.type = ORBIS_CHROMA_NOTIFICATION_REQUEST;
    request.unk3 = 0;
    request.useIconImageUri = 0;
    request.targetId = -1;
    snprintf(request.message, sizeof(request.message), "%s", message);

    // Cast the imported function to a stable ABI signature. This avoids
    // requiring the optional OrbisNotificationRequest declaration that is
    // absent from some older OpenOrbis SDK snapshots used by the build image.
    const KernelSendNotificationRequestFn sendRequest =
        reinterpret_cast<KernelSendNotificationRequestFn>(&sceKernelSendNotificationRequest);
    const int32_t result = sendRequest(0, &request, sizeof(request), 0);
    if (result < 0) {
        LogText("sceKernelSendNotificationRequest failed");
        return false;
    }
    return true;
}

static void NotifyInputPollOnce(void) {
    if (__atomic_exchange_n(&g_inputPollNotificationSent, 1u, __ATOMIC_ACQ_REL) == 0u) {
        SendNotification("OrbisChroma Pro: controller polling active");
    }
}

static void LogMode(uint32_t mode) {
    if (mode == MODE_CINEMATIC) LogText("Cinematic Mode");
    else if (mode == MODE_VIVID) LogText("Vivid Action Mode");
    else LogText("OFF - native lightbar");
}

static void NotifyMode(uint32_t mode) {
    if (mode == MODE_CINEMATIC) SendNotification("OrbisChroma Pro: CINEMATIC mode");
    else if (mode == MODE_VIVID) SendNotification("OrbisChroma Pro: VIVID mode");
    else SendNotification("OrbisChroma Pro: OFF - native lightbar");
}

static void LogHookFailure(const char *symbol, const char *reason) {
    char message[192];
    snprintf(message, sizeof(message), "%s hook failed: %s",
             symbol ? symbol : "unknown", reason ? reason : "unspecified error");
    LogText(message);
}

static void LogHookInstalled(const char *symbol) {
    char message[128];
    snprintf(message, sizeof(message), "%s hook installed", symbol ? symbol : "unknown");
    LogText(message);
}

static void InitializeColorTables(void) {
    if (g_colorTablesReady) return;
    for (uint32_t i = 0; i < 256; ++i) {
        const float linear = static_cast<float>(i) / 255.0f;
        g_gammaLut[i] = orchroma::ClampByte(powf(linear, 1.0f / 2.2f) * 255.0f);
    }
    g_colorTablesReady = true;
}

static void InitializePadStates(void) {
    for (uint32_t i = 0; i < kPadStateCount; ++i) {
        memset(&g_padStates[i], 0, sizeof(g_padStates[i]));
        AtomicStore32(&g_padStates[i].handle, 0xFFFFFFFFu);
    }
}

static PadState *FindPadState(int32_t handle, bool create) {
    if (handle < 0) return nullptr;
    const uint32_t key = static_cast<uint32_t>(handle);

    LockPadStates();
    PadState *freeSlot = nullptr;
    for (uint32_t i = 0; i < kPadStateCount; ++i) {
        const uint32_t slotHandle = AtomicLoad32(&g_padStates[i].handle);
        if (slotHandle == key) {
            UnlockPadStates();
            return &g_padStates[i];
        }
        if (slotHandle == 0xFFFFFFFFu && !freeSlot) freeSlot = &g_padStates[i];
    }

    if (!create || !freeSlot) {
        UnlockPadStates();
        return nullptr;
    }

    AtomicStore32(&freeSlot->handle, 0xFFFFFFFEu);
    AtomicStore32(&freeSlot->hotkeyDown, 0);
    AtomicStore32(&freeSlot->hasNativeColor, 0);
    AtomicStore32(&freeSlot->nativeColor, 0);
    AtomicStore32(&freeSlot->outputColor, 0x06152Fu);
    AtomicStore32(&freeSlot->outputInitialized, 0);
    AtomicStore64(&freeSlot->lastHotkeyTick, 0);
    AtomicStore64(&freeSlot->lastLedTick, 0);
    AtomicStore32(&freeSlot->handle, key);
    UnlockPadStates();
    return freeSlot;
}

static void ReleasePadState(int32_t handle) {
    if (handle < 0) return;
    const uint32_t key = static_cast<uint32_t>(handle);
    LockPadStates();
    for (uint32_t i = 0; i < kPadStateCount; ++i) {
        PadState *state = &g_padStates[i];
        if (AtomicLoad32(&state->handle) == key) {
            AtomicStore32(&state->handle, 0xFFFFFFFEu);
            AtomicStore32(&state->hotkeyDown, 0);
            AtomicStore32(&state->hasNativeColor, 0);
            AtomicStore32(&state->nativeColor, 0);
            AtomicStore32(&state->outputInitialized, 0);
            AtomicStore64(&state->lastHotkeyTick, 0);
            AtomicStore64(&state->lastLedTick, 0);
            AtomicStore32(&state->handle, 0xFFFFFFFFu);
            break;
        }
    }
    UnlockPadStates();
}

static bool ResolveKernelFunctions(void) {
    // These are normal OpenOrbis imports, not firmware-specific offsets.
    g_dlsym = &sceKernelDlsym;
    g_loadStartModule = &sceKernelLoadStartModule;
    return g_dlsym != nullptr && g_loadStartModule != nullptr;
}

static int32_t LoadSystemModule(const char *name) {
    if (!name || !g_loadStartModule) return -1;

    char path[256];
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    if (sandbox && sandbox[0]) {
        const int length = snprintf(path, sizeof(path), "/%s/common/lib/%s", sandbox, name);
        if (length > 0 && static_cast<size_t>(length) < sizeof(path)) {
            const int32_t handle = static_cast<int32_t>(g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr));
            if (handle > 0) return handle;
        }
    }

    const int length = snprintf(path, sizeof(path), "/system/common/lib/%s", name);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return -1;
    const int32_t handle = static_cast<int32_t>(g_loadStartModule(path, 0, nullptr, 0, nullptr, nullptr));
    return handle > 0 ? handle : -1;
}

static bool ResolveSymbol(int32_t module, const char *name, void **address) {
    if (module <= 0 || !name || !address || !g_dlsym) return false;
    *address = nullptr;
    return g_dlsym(module, name, address) >= 0 && *address != nullptr;
}

// The pinned GoldHEN SDK detour copies the stolen instructions verbatim.
// It does not relocate RIP-relative operands or relative branches. Reject
// those prologues rather than creating a trampoline that may jump/read wrong.
static bool AnalyzeSafePrologue(void *target, void *regionEnd, size_t *patchSize,
                                const char **failureReason) {
    if (failureReason) *failureReason = "invalid arguments";
    if (!target || !regionEnd || !patchSize) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(target);
    const uintptr_t end = reinterpret_cast<uintptr_t>(regionEnd);
    if (end <= start) {
        if (failureReason) *failureReason = "invalid executable memory range";
        return false;
    }

    size_t total = 0;
    while (total < kAbsoluteJumpSize) {
        const uintptr_t cursor = start + total;
        // HDE64 can inspect up to 16 bytes while decoding one instruction.
        if (cursor > end || end - cursor < 16u) {
            if (failureReason) *failureReason = "not enough readable bytes before region boundary";
            return false;
        }
        hde64s instruction;
        const unsigned int length = hde64_disasm(reinterpret_cast<const void *>(cursor), &instruction);
        if (!length || length > 15u || (instruction.flags & F_ERROR)) {
            if (failureReason) *failureReason = "invalid x86-64 instruction in prologue";
            return false;
        }

        if (instruction.flags & F_RELATIVE) {
            if (failureReason) *failureReason = "relative branch/call cannot be relocated by pinned SDK";
            return false;
        }
        if ((instruction.flags & F_MODRM) &&
            instruction.modrm_mod == 0 && instruction.modrm_rm == 5 &&
            !(instruction.flags & F_PREFIX_67)) {
            if (failureReason) *failureReason = "RIP-relative operand cannot be relocated by pinned SDK";
            return false;
        }

        total += length;
        if (total > kMaximumPatchSize || total > end - start) {
            if (failureReason) *failureReason = "required patch exceeds safe function range";
            return false;
        }
    }

    *patchSize = total;
    if (failureReason) *failureReason = nullptr;
    return true;
}

static void RestoreDetourPatch(HookRecord *record) {
    if (!record || !record->installed) return;
    if (record->detour.StubPtr) {
        Detour_RestoreFunction(&record->detour);
        if (record->target && record->patchedSize) {
            sceKernelMprotect(record->target, record->patchedSize, record->originalProtection);
        }
    }
    record->installed = 0;
}

static void FreeDetourStorage(HookRecord *record) {
    if (!record) return;
    Detour *detour = &record->detour;
    if (detour->StubPtr && detour->StubSize) {
        sceKernelMunmap(detour->StubPtr, detour->StubSize);
    }
    if (detour->TrampolinePtr) {
        sceKernelMunmap(detour->TrampolinePtr, sizeof(detour->JumpInstructions64));
    }
    memset(record, 0, sizeof(*record));
}

static bool InstallDetour(HookRecord *record, void *target, void *hook, const char *symbol) {
    if (!record || !target || !hook) {
        LogHookFailure(symbol, "invalid hook arguments");
        return false;
    }
    memset(record, 0, sizeof(*record));

    void *regionStart = nullptr;
    void *regionEnd = nullptr;
    int32_t protection = 0;
    if (sceKernelQueryMemoryProtection(target, &regionStart, &regionEnd, &protection) < 0) {
        LogHookFailure(symbol, "sceKernelQueryMemoryProtection failed");
        return false;
    }
    if (!regionStart || !regionEnd ||
        reinterpret_cast<uintptr_t>(target) < reinterpret_cast<uintptr_t>(regionStart) ||
        reinterpret_cast<uintptr_t>(regionEnd) <= reinterpret_cast<uintptr_t>(target) ||
        !(protection & VM_PROT_EXECUTE) || !(protection & VM_PROT_READ)) {
        LogHookFailure(symbol, "target is not inside a readable executable region");
        return false;
    }

    size_t safePatchSize = 0;
    const char *prologueFailure = nullptr;
    if (!AnalyzeSafePrologue(target, regionEnd, &safePatchSize, &prologueFailure)) {
        LogHookFailure(symbol, prologueFailure);
        return false;
    }

    record->target = target;
    record->originalProtection = protection;
    Detour_Construct(&record->detour, DetourMode_x64);
    void *stub = Detour_DetourFunction(&record->detour, reinterpret_cast<uint64_t>(target), hook);

    if (!stub) {
        // The SDK changes target protection before allocating its stub.
        sceKernelMprotect(target, safePatchSize, protection);
        FreeDetourStorage(record);
        LogHookFailure(symbol, "GoldHEN SDK detour allocation/install failed");
        return false;
    }

    const size_t sdkPatchSize = record->detour.StubSize > kAbsoluteJumpSize
        ? record->detour.StubSize - kAbsoluteJumpSize : 0;
    const uintptr_t targetAddress = reinterpret_cast<uintptr_t>(target);
    const uintptr_t regionEndAddress = reinterpret_cast<uintptr_t>(regionEnd);
    const bool validRange = sdkPatchSize == safePatchSize &&
        sdkPatchSize >= kAbsoluteJumpSize &&
        targetAddress < regionEndAddress &&
        sdkPatchSize <= static_cast<size_t>(regionEndAddress - targetAddress);

    if (stub != record->detour.StubPtr || !validRange) {
        Detour_RestoreFunction(&record->detour);
        sceKernelMprotect(target, safePatchSize, protection);
        FreeDetourStorage(record);
        LogHookFailure(symbol, "SDK trampoline size did not match validated prologue");
        return false;
    }

    record->patchedSize = sdkPatchSize;
    record->installed = 1;

    // Do not leave game code writable/executable after the SDK patch operation.
    if (sceKernelMprotect(target, record->patchedSize, protection) < 0) {
        RestoreDetourPatch(record);
        FreeDetourStorage(record);
        LogHookFailure(symbol, "could not restore original memory protection");
        return false;
    }
    LogHookInstalled(symbol);
    return true;
}

static int32_t OriginalPadRead(int32_t handle, OrbisPadData *data, int32_t count) {
    if (!g_padReadHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadReadFn>(g_padReadHook.detour.StubPtr)(handle, data, count);
}
static int32_t OriginalPadReadState(int32_t handle, OrbisPadData *data) {
    if (!g_padReadStateHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadReadStateFn>(g_padReadStateHook.detour.StubPtr)(handle, data);
}
static int32_t OriginalPadSetLightBar(int32_t handle, OrbisPadColor *color) {
    if (!g_padSetLightBarHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadSetLightBarFn>(g_padSetLightBarHook.detour.StubPtr)(handle, color);
}
static int32_t OriginalPadResetLightBar(int32_t handle) {
    if (!g_padResetLightBarHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadResetLightBarFn>(g_padResetLightBarHook.detour.StubPtr)(handle);
}
static int32_t OriginalPadClose(int32_t handle) {
    if (!g_padCloseHook.detour.StubPtr) return -1;
    return reinterpret_cast<PadCloseFn>(g_padCloseHook.detour.StubPtr)(handle);
}

static void RestoreNativeLightBar(PadState *state, int32_t handle) {
    if (!state || handle < 0) return;
    if (AtomicLoad32(&state->hasNativeColor)) {
        const Rgb8 native = orchroma::UnpackRgb(AtomicLoad32(&state->nativeColor));
        OrbisPadColor color = {native.r, native.g, native.b, 0};
        OriginalPadSetLightBar(handle, &color);
    } else if (g_padResetLightBarHook.installed) {
        OriginalPadResetLightBar(handle);
    }
}

static int32_t ApplyCurrentLedColor(PadState *state, int32_t handle, uint64_t now) {
    if (!state || handle < 0 || !g_padSetLightBarHook.detour.StubPtr) return -1;

    const uint32_t mode = AtomicLoad32(&g_mode);
    if (mode == MODE_OFF) {
        if (AtomicLoad32(&state->hasNativeColor)) {
            const Rgb8 native = orchroma::UnpackRgb(AtomicLoad32(&state->nativeColor));
            OrbisPadColor color = {native.r, native.g, native.b, 0};
            return OriginalPadSetLightBar(handle, &color);
        }
        if (g_padResetLightBarHook.installed) return OriginalPadResetLightBar(handle);
        return 0;
    }

    const uint64_t frequency = g_tickFrequency ? g_tickFrequency : 1;
    const uint64_t rawInterval = frequency / kLedUpdateHz;
    const uint64_t interval = rawInterval ? rawInterval : 1;

    // Claim this controller's LED update slot atomically; no controller can
    // throttle another controller's output.
    bool claimed = false;
    for (uint32_t attempt = 0; attempt < 4; ++attempt) {
        uint64_t previous = AtomicLoad64(&state->lastLedTick);
        if (previous && now >= previous && now - previous < interval) return 0;
        if (__atomic_compare_exchange_n(&state->lastLedTick, &previous, now, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            claimed = true;
            break;
        }
    }
    if (!claimed) return 0;

    const bool hasNative = AtomicLoad32(&state->hasNativeColor) != 0;
    const Rgb8 native = orchroma::UnpackRgb(AtomicLoad32(&state->nativeColor));
    const bool idle = !hasNative || orchroma::IsNearBlack(native, kBlackThreshold);
    const Rgb8 target = idle
        ? orchroma::MidnightBreathingColor(now, frequency)
        : orchroma::EnhanceNativeColor(native, mode);

    Rgb8 output = target;
    if (AtomicLoad32(&state->outputInitialized)) {
        const Rgb8 previous = orchroma::UnpackRgb(AtomicLoad32(&state->outputColor));
        const int dr = abs(static_cast<int>(target.r) - previous.r);
        const int dg = abs(static_cast<int>(target.g) - previous.g);
        const int db = abs(static_cast<int>(target.b) - previous.b);
        const int delta = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
        const float alpha = mode == MODE_VIVID ? 0.92f
            : delta >= 88 ? 0.88f : idle ? 0.22f : 0.12f;
        output = {
            orchroma::ClampByte(previous.r + (target.r - previous.r) * alpha),
            orchroma::ClampByte(previous.g + (target.g - previous.g) * alpha),
            orchroma::ClampByte(previous.b + (target.b - previous.b) * alpha)
        };
    } else {
        AtomicStore32(&state->outputInitialized, 1);
    }

    AtomicStore32(&state->outputColor, orchroma::PackRgb(output));
    const Rgb8 led = orchroma::ApplyGamma(output, g_gammaLut);
    OrbisPadColor color = {led.r, led.g, led.b, 0};
    return OriginalPadSetLightBar(handle, &color);
}

static void CycleMode(PadState *state, int32_t handle) {
    uint32_t previous = AtomicLoad32(&g_mode);
    uint32_t next = previous;
    bool changed = false;
    for (uint32_t attempt = 0; attempt < 16; ++attempt) {
        next = previous >= MODE_OFF ? MODE_CINEMATIC : previous + 1u;
        if (__atomic_compare_exchange_n(&g_mode, &previous, next, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            changed = true;
            break;
        }
    }
    if (!changed) return;
    AtomicStore64(&state->lastLedTick, 0);
    AtomicStore32(&state->outputInitialized, 0);
    if (next == MODE_OFF) RestoreNativeLightBar(state, handle);
    else ApplyCurrentLedColor(state, handle, NowTicks());
    LogMode(next);
    NotifyMode(next);
}

static void ProcessPadSample(int32_t handle, const OrbisPadData *data) {
    if (handle < 0 || !data) return;
    PadState *state = FindPadState(handle, true);
    if (!state) return; // Fail open: keep the game's native lightbar behaviour.

    const bool pressed = OrbisChromaModeHotkeyPressed(data->buttons);
    const uint32_t wasDown = __atomic_exchange_n(&state->hotkeyDown, pressed ? 1u : 0u,
                                                  __ATOMIC_ACQ_REL);
    if (pressed && !wasDown) {
        const uint64_t now = NowTicks();
        const uint64_t previous = AtomicLoad64(&state->lastHotkeyTick);
        const uint64_t debounce = g_tickFrequency > UINT64_MAX / kModeDebounceMs
            ? UINT64_MAX : (g_tickFrequency * kModeDebounceMs) / 1000u;
        if (!previous || now < previous || now - previous >= debounce) {
            AtomicStore64(&state->lastHotkeyTick, now);
            CycleMode(state, handle);
        }
    }

    if (AtomicLoad32(&g_mode) != MODE_OFF) {
        ApplyCurrentLedColor(state, handle, NowTicks());
    }
}

static int32_t PadReadHook(int32_t handle, OrbisPadData *data, int32_t count) {
    CallbackScope callback;
    const int32_t result = OriginalPadRead(handle, data, count);
    const int32_t sampleCount = OrbisChromaPadReadSampleCount(
        result, count, static_cast<int32_t>(kMaxPadReadCount));
    if (!callback.ShouldIntercept() || !data || sampleCount == 0) return result;

    NotifyInputPollOnce();
    for (int32_t i = 0; i < sampleCount; ++i) {
        ProcessPadSample(handle, &data[i]);
    }
    return result;
}

static int32_t PadReadStateHook(int32_t handle, OrbisPadData *data) {
    CallbackScope callback;
    const int32_t result = OriginalPadReadState(handle, data);
    if (callback.ShouldIntercept() && result == 0 && data) {
        NotifyInputPollOnce();
        ProcessPadSample(handle, data);
    }
    return result;
}

static int32_t PadSetLightBarHook(int32_t handle, OrbisPadColor *color) {
    CallbackScope callback;
    if (!color || !callback.ShouldIntercept()) {
        return OriginalPadSetLightBar(handle, color);
    }

    PadState *state = FindPadState(handle, true);
    if (!state) return OriginalPadSetLightBar(handle, color);

    // Keep the game's latest requested colour even while the user has selected
    // OFF, so switching back restores/enhances the current request, not stale data.
    AtomicStore32(&state->nativeColor, orchroma::PackRgb({color->r, color->g, color->b}));
    AtomicStore32(&state->hasNativeColor, 1);
    if (AtomicLoad32(&g_mode) == MODE_OFF) return OriginalPadSetLightBar(handle, color);
    return ApplyCurrentLedColor(state, handle, NowTicks());
}

static int32_t PadResetLightBarHook(int32_t handle) {
    CallbackScope callback;
    if (!callback.ShouldIntercept()) return OriginalPadResetLightBar(handle);

    PadState *state = FindPadState(handle, true);
    if (!state) return OriginalPadResetLightBar(handle);

    AtomicStore32(&state->hasNativeColor, 0);
    AtomicStore32(&state->outputInitialized, 0);
    if (AtomicLoad32(&g_mode) == MODE_OFF) return OriginalPadResetLightBar(handle);
    return ApplyCurrentLedColor(state, handle, NowTicks());
}

static int32_t PadCloseHook(int32_t handle) {
    CallbackScope callback;
    const int32_t result = OriginalPadClose(handle);
    if (callback.ShouldIntercept() && result == 0) {
        ReleasePadState(handle);
    }
    return result;
}

static void RestoreAllNativeLightBars(void) {
    for (uint32_t i = 0; i < kPadStateCount; ++i) {
        const uint32_t handle = AtomicLoad32(&g_padStates[i].handle);
        if (handle != 0xFFFFFFFFu && handle != 0xFFFFFFFEu && handle <= 0x7FFFFFFFu) {
            RestoreNativeLightBar(&g_padStates[i], static_cast<int32_t>(handle));
        }
    }
}

static void RestoreAllDetourPatches(void) {
    // Restore output and input hooks before freeing any trampoline memory.
    RestoreDetourPatch(&g_padCloseHook);
    RestoreDetourPatch(&g_padResetLightBarHook);
    RestoreDetourPatch(&g_padSetLightBarHook);
    RestoreDetourPatch(&g_padReadStateHook);
    RestoreDetourPatch(&g_padReadHook);
}

static bool WaitForCallbacksToDrain(void) {
    const uint32_t steps = kUnloadWaitMs / 10u;
    for (uint32_t i = 0; i < steps; ++i) {
        if (AtomicLoad32(&g_activeCallbacks) == 0) break;
        sceKernelUsleep(10000);
    }
    if (AtomicLoad32(&g_activeCallbacks) != 0) return false;
    // A short grace interval catches callbacks that had already branched to
    // the PRX entry but had not yet incremented the active-callback counter.
    sceKernelUsleep(kUnloadGraceMs * 1000u);
    return AtomicLoad32(&g_activeCallbacks) == 0;
}

static void FreeAllDetourStorage(void) {
    FreeDetourStorage(&g_padCloseHook);
    FreeDetourStorage(&g_padResetLightBarHook);
    FreeDetourStorage(&g_padSetLightBarHook);
    FreeDetourStorage(&g_padReadStateHook);
    FreeDetourStorage(&g_padReadHook);
}

static void UninstallPadHooks(void) {
    AtomicStore32(&g_shuttingDown, 1);
    AtomicStore32(&g_mode, MODE_OFF);
    RestoreAllNativeLightBars();
    RestoreAllDetourPatches();

    if (!WaitForCallbacksToDrain()) {
        LogText("callback drain timed out; trampoline storage retained");
        return;
    }
    FreeAllDetourStorage();
}

static bool InstallPadHooks(void) {
    void *readAddress = nullptr;
    void *readStateAddress = nullptr;
    void *setAddress = nullptr;
    void *resetAddress = nullptr;
    void *closeAddress = nullptr;

    const bool haveRead = ResolveSymbol(g_padModuleHandle, "scePadRead", &readAddress);
    const bool haveReadState = ResolveSymbol(g_padModuleHandle, "scePadReadState", &readStateAddress);
    if (!ResolveSymbol(g_padModuleHandle, "scePadSetLightBar", &setAddress)) {
        LogHookFailure("scePadSetLightBar", "required export not found");
        return false;
    }
    const bool haveReset = ResolveSymbol(g_padModuleHandle, "scePadResetLightBar", &resetAddress);
    const bool haveClose = ResolveSymbol(g_padModuleHandle, "scePadClose", &closeAddress);

    if (!InstallDetour(&g_padSetLightBarHook, setAddress,
                       reinterpret_cast<void *>(&PadSetLightBarHook), "scePadSetLightBar")) {
        return false;
    }

    if (haveReset) {
        InstallDetour(&g_padResetLightBarHook, resetAddress,
                      reinterpret_cast<void *>(&PadResetLightBarHook), "scePadResetLightBar");
    }
    if (haveClose) {
        InstallDetour(&g_padCloseHook, closeAddress,
                      reinterpret_cast<void *>(&PadCloseHook), "scePadClose");
    }

    if (haveRead) {
        InstallDetour(&g_padReadHook, readAddress,
                      reinterpret_cast<void *>(&PadReadHook), "scePadRead");
    } else {
        LogHookFailure("scePadRead", "export not found in libScePad");
    }
    if (haveReadState) {
        InstallDetour(&g_padReadStateHook, readStateAddress,
                      reinterpret_cast<void *>(&PadReadStateHook), "scePadReadState");
    } else {
        LogHookFailure("scePadReadState", "export not found in libScePad");
    }

    if (!g_padReadHook.installed && !g_padReadStateHook.installed) {
        LogText("lightbar active; no safe input hook; mode hotkey unavailable");
    }
    return true;
}

static void NotifyStartupStatus(void) {
    char message[160];
    if (g_padReadHook.installed && g_padReadStateHook.installed) {
        snprintf(message, sizeof(message),
                 "OrbisChroma Pro loaded - hotkey READY (Read + ReadState)");
    } else if (g_padReadHook.installed) {
        snprintf(message, sizeof(message),
                 "OrbisChroma Pro loaded - hotkey READY (scePadRead)");
    } else if (g_padReadStateHook.installed) {
        snprintf(message, sizeof(message),
                 "OrbisChroma Pro loaded - hotkey READY (ReadState)");
    } else {
        snprintf(message, sizeof(message),
                 "OrbisChroma Pro loaded - HOTKEY UNAVAILABLE");
    }
    SendNotification(message);
}

extern "C" {
ORCHROMA_EXPORT const char *g_pluginName = "OrbisChromaPro";
ORCHROMA_EXPORT const char *g_pluginDesc = "Adaptive DualShock 4 lightbar enhancement";
ORCHROMA_EXPORT const char *g_pluginAuth = "OrbisChromaPro contributors";
ORCHROMA_EXPORT uint32_t g_pluginVersion = 0x00020200;

ORCHROMA_EXPORT int32_t plugin_load(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;

    AtomicStore32(&g_shuttingDown, 0);
    AtomicStore32(&g_activeCallbacks, 0);
    AtomicStore32(&g_inputPollNotificationSent, 0);
    AtomicStore32(&g_mode, MODE_CINEMATIC);
    InitializePadStates();
    InitializeColorTables();

    g_tickFrequency = sceKernelGetProcessTimeCounterFrequency();
    if (!g_tickFrequency) g_tickFrequency = 1;

    if (!ResolveKernelFunctions()) {
        LogText("kernel resolver unavailable");
        SendNotification("OrbisChroma Pro failed: kernel resolver unavailable");
        return -1;
    }

    g_padModuleHandle = LoadSystemModule("libScePad.sprx");
    if (g_padModuleHandle <= 0) {
        LogText("could not load libScePad");
        SendNotification("OrbisChroma Pro failed: libScePad unavailable");
        return -1;
    }

    if (!InstallPadHooks()) {
        LogText("controller hook setup failed");
        UninstallPadHooks();
        SendNotification("OrbisChroma Pro failed: lightbar hook unavailable");
        return -1;
    }

    NotifyStartupStatus();
    LogText("loaded: symbol-resolved adaptive lightbar mode");
    return 0;
}

ORCHROMA_EXPORT int32_t plugin_unload(int32_t argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    UninstallPadHooks();
    LogText("unloaded");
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
