#pragma once

#include <stdint.h>

// OpenOrbis OrbisPadButton values: L1 0x0400, R1 0x0800,
// touchpad click 0x100000. Keep the existing three-button shortcut.
static constexpr uint32_t ORBIS_CHROMA_MODE_HOTKEY_MASK = 0x00100C00u;

inline bool OrbisChromaModeHotkeyPressed(uint32_t buttons) {
    return (buttons & ORBIS_CHROMA_MODE_HOTKEY_MASK) == ORBIS_CHROMA_MODE_HOTKEY_MASK;
}
