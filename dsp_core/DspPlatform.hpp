// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#if defined(PICO_RP2040) || defined(PICO_RP2350)
#define DSP_FASTCODE_ATTR __attribute__((section(".fastcode"))) __attribute__((noinline))
#else
#define DSP_FASTCODE_ATTR
#endif

namespace citadel_dsp
{

static constexpr int32_t kQ15Max = 32767;
static constexpr int32_t kQ15Min = -32768;

inline int16_t ClampQ15(int32_t x)
{
    if (x > kQ15Max)
    {
        return static_cast<int16_t>(kQ15Max);
    }
    if (x < kQ15Min)
    {
        return static_cast<int16_t>(kQ15Min);
    }
    return static_cast<int16_t>(x);
}

inline int32_t MulQ15(int32_t a, int32_t b)
{
    return (a * b) >> 15;
}

inline int32_t SoftClipQ15(int32_t x)
{
    if (x >= kQ15Max)
    {
        return kQ15Max;
    }
    if (x <= kQ15Min)
    {
        return kQ15Min;
    }
    // Smooth cubic soft-clipper: 1.5*x - 0.5*x^3 (scaled for headroom)
    const int32_t x2 = MulQ15(x, x);
    const int32_t x3 = MulQ15(x2, x);
    return ClampQ15(((3 * x) >> 1) - (x3 >> 1));
}

inline int32_t SoftClipUnityQ15(int32_t x)
{
    if (x >= kQ15Max)
    {
        return static_cast<int32_t>(kQ15Max * 3 / 4);
    }
    if (x <= kQ15Min)
    {
        return static_cast<int32_t>(kQ15Min * 3 / 4);
    }
    // Exact unity slope (1.0) at small signals: x - 0.25 * x^3
    const int32_t x2 = MulQ15(x, x);
    const int32_t x3 = MulQ15(x2, x);
    return ClampQ15(x - (x3 >> 2));
}

inline int32_t AsymmetricClipQ15(int32_t x)
{
    // Diode-style asymmetric saturation with unity small-signal slope
    if (x > 0)
    {
        return SoftClipUnityQ15(x);
    }
    const int32_t x_scaled = (x * 5) >> 2;
    return (SoftClipUnityQ15(x_scaled) * 13107) >> 14;
}

/**
 * @brief Lightweight fixed-point ~7 Hz (or ~14 Hz @ 2x OS) 1-pole DC blocker for Q15 audio.
 */
struct DcBlockerQ15
{
    int32_t x1 = 0;
    int32_t y1 = 0;

    void Reset()
    {
        x1 = 0;
        y1 = 0;
    }

    inline int32_t Process(int32_t x)
    {
        const int32_t leak = (y1 >= 0) ? (y1 >> 10) : -((-y1) >> 10);
        const int32_t y = ClampQ15(x - x1 + y1 - leak);
        x1 = x;
        y1 = y;
        return y;
    }
};

inline int32_t ApplyDriveQ15(int32_t x, uint16_t drive_u16)
{
    if (drive_u16 == 0)
    {
        return x;
    }
    // 1.0x to ~4.0x gain before soft clipping (fits in 32-bit int32_t)
    const int32_t gain_q12 = 4096 + (static_cast<int32_t>(drive_u16) >> 2);
    const int32_t driven = (x * gain_q12) >> 12;
    return SoftClipQ15(driven);
}

} // namespace citadel_dsp
