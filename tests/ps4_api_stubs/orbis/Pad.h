#pragma once

#include <stdint.h>

enum {
    ORBIS_PAD_BUTTON_L1 = 0x0400,
    ORBIS_PAD_BUTTON_R1 = 0x0800,
    ORBIS_PAD_BUTTON_TOUCH_PAD = 0x100000
};

typedef struct OrbisPadData {
    uint32_t buttons;
} OrbisPadData;

typedef struct OrbisPadColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} OrbisPadColor;
