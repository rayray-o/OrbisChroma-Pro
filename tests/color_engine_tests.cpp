#include "../source/color_engine.h"
#include "../source/pad_read_contract.h"
#include "../source/hotkey_contract.h"
#include "../source/notification_abi.h"

#include <cassert>
#include <cmath>
#include <cstdio>

using namespace orchroma;

static void TestPackRoundTrip() {
    const Rgb8 original = {17, 128, 244};
    const Rgb8 restored = UnpackRgb(PackRgb(original));
    assert(restored.r == original.r);
    assert(restored.g == original.g);
    assert(restored.b == original.b);
}

static void TestRgbHsvRoundTrip() {
    const Rgb8 samples[] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255},
        {255, 255, 255}, {0, 0, 0}, {17, 128, 244},
        {240, 180, 20}, {12, 12, 13}
    };
    for (const Rgb8 &sample : samples) {
        const Rgb8 result = HsvToRgb(RgbToHsv(sample));
        assert(std::abs(static_cast<int>(sample.r) - result.r) <= 1);
        assert(std::abs(static_cast<int>(sample.g) - result.g) <= 1);
        assert(std::abs(static_cast<int>(sample.b) - result.b) <= 1);
    }
}

static void TestEnhancementBounds() {
    const Rgb8 input = {80, 120, 180};
    const Rgb8 cinematic = EnhanceNativeColor(input, MODE_CINEMATIC);
    const Rgb8 vivid = EnhanceNativeColor(input, MODE_VIVID);
    assert(cinematic.r <= 255 && cinematic.g <= 255 && cinematic.b <= 255);
    assert(vivid.r <= 255 && vivid.g <= 255 && vivid.b <= 255);
    const Rgb8 black = EnhanceNativeColor({0, 0, 0}, MODE_VIVID);
    assert(black.r == 0 && black.g == 0 && black.b == 0);
}

static void TestBreathingAndBlackDetection() {
    const Rgb8 dark = MidnightBreathingColor(0, 1000000);
    const Rgb8 bright = MidnightBreathingColor(2500000, 1000000);
    assert(dark.b > dark.r);
    assert(bright.b > dark.b);
    assert(IsNearBlack({7, 7, 7}));
    assert(!IsNearBlack({7, 8, 7}));
}

static void TestPadReadReturnContract() {
    assert(ORBIS_CHROMA_PAD_MAX_DATA_NUM == 64);
    assert(OrbisChromaPadReadSampleCount(0, 1, 64) == 1);
    assert(OrbisChromaPadReadSampleCount(0, 64, 64) == 64);
    assert(OrbisChromaPadReadSampleCount(1, 1, 64) == 0);
    assert(OrbisChromaPadReadSampleCount(-1, 1, 64) == 0);
    assert(OrbisChromaPadReadSampleCount(0, 0, 64) == 0);
    assert(OrbisChromaPadReadSampleCount(0, 65, 64) == 0);
}

static void TestNotificationRequestAbi() {
    assert(sizeof(OrbisChromaNotificationRequest) == 0xC30);
    assert(offsetof(OrbisChromaNotificationRequest, useIconImageUri) == 0x2C);
    assert(offsetof(OrbisChromaNotificationRequest, message) == 0x2D);
    assert(ORBIS_CHROMA_NOTIFICATION_REQUEST == 0);
}

static void TestModeHotkeyMask() {
    assert(ORBIS_CHROMA_MODE_HOTKEY_MASK == 0x00100C00u);
    assert(OrbisChromaModeHotkeyPressed(0x00100C00u));
    assert(OrbisChromaModeHotkeyPressed(0x00100C08u)); // Other buttons may also be held.
    assert(!OrbisChromaModeHotkeyPressed(0x00000C00u)); // No touchpad click.
    assert(!OrbisChromaModeHotkeyPressed(0x00100400u)); // No R1.
    assert(!OrbisChromaModeHotkeyPressed(0x00100800u)); // No L1.
    assert(!OrbisChromaModeHotkeyPressed(0x00000000u));
}

static void TestGammaMonotonicity() {
    uint8_t gamma[256];
    for (unsigned i = 0; i < 256; ++i) {
        const float linear = static_cast<float>(i) / 255.0f;
        gamma[i] = ClampByte(powf(linear, 1.0f / 2.2f) * 255.0f);
        if (i) assert(gamma[i] >= gamma[i - 1]);
    }
    const Rgb8 corrected = ApplyGamma({0, 128, 255}, gamma);
    assert(corrected.r == 0);
    assert(corrected.g >= 128);
    assert(corrected.b == 255);
}

int main() {
    TestPackRoundTrip();
    TestRgbHsvRoundTrip();
    TestEnhancementBounds();
    TestBreathingAndBlackDetection();
    TestPadReadReturnContract();
    TestNotificationRequestAbi();
    TestModeHotkeyMask();
    TestGammaMonotonicity();
    std::puts("OrbisChroma Pro tests: PASS");
    return 0;
}
