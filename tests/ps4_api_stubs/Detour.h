#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum _GHSDK_DetourMode {
    DetourMode_x64,
    DetourMode_x32
} DetourMode;

typedef struct _GHSDK_Detour {
    DetourMode Mode;
    void *StubPtr;
    size_t StubSize;
    void *FunctionPtr;
    void *TrampolinePtr;
    void *HookPtr;
    uint8_t JumpInstructions64[14];
    uint8_t JumpInstructions32[5];
} Detour;

#ifdef __cplusplus
extern "C" {
#endif
void *Detour_DetourFunction(Detour *detour, uint64_t function, void *hook);
void Detour_RestoreFunction(Detour *detour);
void Detour_Construct(Detour *detour, DetourMode mode);
#ifdef __cplusplus
}
#endif
