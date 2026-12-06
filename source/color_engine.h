#pragma once

#include <stdint.h>
#include <math.h>

namespace orchroma {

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

inline uint8_t ClampByte(float value) {
    if (value <= 0.0f) return 0;
    if (value >= 255.0f) return 255;
    return static_cast<uint8_t>(value + 0.5f);
}

inline uint32_t PackRgb(const Rgb8 &color) {
    return (static_cast<uint32_t>(color.r) << 16) |
           (static_cast<uint32_t>(color.g) << 8) |
           static_cast<uint32_t>(color.b);
}

inline Rgb8 UnpackRgb(uint32_t value) {
    return {
        static_cast<uint8_t>(value >> 16),
        static_cast<uint8_t>(value >> 8),
        static_cast<uint8_t>(value)
    };
}

inline Hsv RgbToHsv(const Rgb8 &color) {
    const float r = static_cast<float>(color.r) / 255.0f;
    const float g = static_cast<float>(color.g) / 255.0f;
    const float b = static_cast<float>(color.b) / 255.0f;
    const float maximum = fmaxf(r, fmaxf(g, b));
    const float minimum = fminf(r, fminf(g, b));
    const float delta = maximum - minimum;

    Hsv result = {0.0f, maximum <= 0.0001f ? 0.0f : delta / maximum, maximum};
    if (delta > 0.0001f) {
        if (maximum == r) result.h = 60.0f * fmodf((g - b) / delta, 6.0f);
        else if (maximum == g) result.h = 60.0f * (((b - r) / delta) + 2.0f);
        else result.h = 60.0f * (((r - g) / delta) + 4.0f);
        if (result.h < 0.0f) result.h += 360.0f;
    }
    return result;
}

inline Rgb8 HsvToRgb(const Hsv &hsv) {
    float hue = hsv.h;
    while (hue < 0.0f) hue += 360.0f;
    while (hue >= 360.0f) hue -= 360.0f;

    const float saturation = fminf(1.0f, fmaxf(0.0f, hsv.s));
    const float value = fminf(1.0f, fmaxf(0.0f, hsv.v));
    const float chroma = value * saturation;
    const float x = chroma * (1.0f - fabsf(fmodf(hue / 60.0f, 2.0f) - 1.0f));
    const float m = value - chroma;
    float r = 0.0f, g = 0.0f, b = 0.0f;

    if (hue < 60.0f) { r = chroma; g = x; }
    else if (hue < 120.0f) { r = x; g = chroma; }
    else if (hue < 180.0f) { g = chroma; b = x; }
    else if (hue < 240.0f) { g = x; b = chroma; }
    else if (hue < 300.0f) { r = x; b = chroma; }
    else { r = chroma; b = x; }

    return {
        ClampByte((r + m) * 255.0f),
        ClampByte((g + m) * 255.0f),
        ClampByte((b + m) * 255.0f)
    };
}

enum Mode : uint32_t {
    MODE_CINEMATIC = 1,
    MODE_VIVID = 2,
    MODE_OFF = 3
};

inline Rgb8 EnhanceNativeColor(const Rgb8 &input, uint32_t mode) {
    Hsv hsv = RgbToHsv(input);
    if (hsv.s >= 0.075f) {
        hsv.s *= mode == MODE_VIVID ? 1.55f : 1.18f;
        if (hsv.s > 1.0f) hsv.s = 1.0f;
    }
    hsv.v *= mode == MODE_VIVID ? 1.06f : 0.94f;
    if (hsv.v > 1.0f) hsv.v = 1.0f;
    return HsvToRgb(hsv);
}

inline Rgb8 MidnightBreathingColor(uint64_t ticks, uint64_t tickFrequency) {
    const uint64_t frequency = tickFrequency ? tickFrequency : 1;
    const uint64_t period = frequency > UINT64_MAX / 5u ? UINT64_MAX : frequency * 5u;
    const float phase = period ? static_cast<float>(ticks % period) / static_cast<float>(period) : 0.0f;
    const float triangle = phase < 0.5f ? phase * 2.0f : (1.0f - phase) * 2.0f;
    const float value = 0.14f + 0.34f * triangle;
    return {ClampByte(5.0f * value), ClampByte(15.0f * value), ClampByte(62.0f * value)};
}

inline bool IsNearBlack(const Rgb8 &color, uint32_t threshold = 7) {
    return color.r <= threshold && color.g <= threshold && color.b <= threshold;
}

inline Rgb8 ApplyGamma(const Rgb8 &color, const uint8_t (&gamma)[256]) {
    return {gamma[color.r], gamma[color.g], gamma[color.b]};
}

} // namespace orchroma
