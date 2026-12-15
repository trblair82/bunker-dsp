// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief DX7-inspired Multi-Operator FM synth engine in pure fixed-point Q15/Q32.
 * Uses a 256-entry integer sine LUT (zero float/sinf in audio loop) with 4 algorithms,
 * musical harmonic ratios, operator feedback, and dynamic mod-index decay.
 */
class Dx7FmEngine : public SynthEngine
{
public:
    static const char *AlgoName(uint16_t v)
    {
        const uint8_t idx = static_cast<uint8_t>((static_cast<uint32_t>(v) * 4U) >> 16);
        switch (idx)
        {
        case 0: return "2-Op";
        case 1: return "3-Op Stk";
        case 2: return "Dual Mod";
        default: return "E.Piano";
        }
    }

    static const char *RatioName(uint16_t v)
    {
        static constexpr std::array<const char *, 8> kNames = {"0.5x", "1.0x", "1.5x", "2.0x", "3.0x", "4.0x", "5.0x", "7.0x"};
        const uint8_t idx = static_cast<uint8_t>((static_cast<uint32_t>(v) * 8U) >> 16);
        return kNames[idx & 7U];
    }

    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "DX7 FM",
            .category = "FM / Metallic",
            .base_params = {{{"Pitch", 26000}, {"FM Index", 36000}, {"Env/Decay", 32000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Ratio", 16000}, {"Op FB", 18000}, {"Mod Decay", 38000}, {"Algo", 0}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {16000, 18000, 38000, 0};
        Reset();
    }

    void Reset() override
    {
        p_car_ = p_mod1_ = p_mod2_ = 0;
        mod1_prev_ = 0;
        mod_env_q15_ = 0;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        mod_env_q15_ = kQ15Max;
    }

    void Update(const SynthControls &c) override
    {
        car_inc_ = ResolvePhaseIncQ32(c, sample_rate_);

        // Musical FM ratios in Q8 (0.5, 1.0, 1.5, 2.0, 3.0, 4.0, 5.0, 7.0)
        static constexpr std::array<uint32_t, 8> kRatiosQ8 = {128U, 256U, 384U, 512U, 768U, 1024U, 1280U, 1792U};
        const uint8_t r_idx = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[0]) * 8U) >> 16) & 7U;
        mod1_inc_ = static_cast<uint32_t>((static_cast<uint64_t>(car_inc_) * kRatiosQ8[r_idx]) >> 8);
        // Op 3 runs at 2x or 0.5x for 3-op / dual-mod richness
        mod2_inc_ = (r_idx & 1U) ? (car_inc_ >> 1) : (car_inc_ * 3U);

        // FM index (0..3.5x phase modulation depth in Q15)
        fm_index_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.timbre) * 52000U) >> 16);

        // Operator self-feedback (0..0.45 in Q15 — brass/saw-like harmonics without noise chaos)
        op_fb_q15_ = static_cast<int32_t>((static_cast<uint32_t>(deep_params_[1]) * 14500U) >> 16);

        // Modulator decay rate
        const uint32_t inv_m = 65535U - deep_params_[2];
        const uint32_t sq = (inv_m * inv_m) >> 16;
        mod_decay_q15_ = 32764 - static_cast<int32_t>((sq * 180U) >> 16);

        algo_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[3]) * 4U) >> 16) & 3U;
    }

    int32_t Process() override
    {
        p_car_ += car_inc_;
        p_mod1_ += mod1_inc_;
        p_mod2_ += mod2_inc_;

        mod_env_q15_ = MulQ15(mod_env_q15_, mod_decay_q15_);
        const int32_t eff_idx = MulQ15(fm_index_q15_, (mod_env_q15_ >> 1) + 16384);

        // Self-feedback on Mod1 (DX7 Op6 style)
        const uint32_t fb_phase = static_cast<uint32_t>(MulQ15(mod1_prev_, op_fb_q15_)) << 16;
        const int32_t mod1 = SinLutQ15(p_mod1_ + fb_phase);
        mod1_prev_ = (mod1_prev_ + mod1) >> 1;

        const int32_t mod2 = SinLutQ15(p_mod2_);

        int32_t out = 0;
        if (algo_ == 0)
        {
            // Classic 2-Op stack: Mod1 -> Carrier
            const uint32_t pm = static_cast<uint32_t>(MulQ15(mod1, eff_idx)) << 16;
            out = SinLutQ15(p_car_ + pm);
        }
        else if (algo_ == 1)
        {
            // 3-Op serial stack: Mod2 -> Mod1 -> Carrier
            const uint32_t pm2 = static_cast<uint32_t>(MulQ15(mod2, eff_idx >> 1)) << 16;
            const int32_t m1_casc = SinLutQ15(p_mod1_ + fb_phase + pm2);
            const uint32_t pm1 = static_cast<uint32_t>(MulQ15(m1_casc, eff_idx)) << 16;
            out = SinLutQ15(p_car_ + pm1);
        }
        else if (algo_ == 2)
        {
            // Dual Mod: (Mod1 + Mod2) -> Carrier
            const int32_t sum_m = (mod1 + mod2) >> 1;
            const uint32_t pm = static_cast<uint32_t>(MulQ15(sum_m, eff_idx)) << 16;
            out = SinLutQ15(p_car_ + pm);
        }
        else
        {
            // E.Piano / Bell: (Mod1 -> Carrier) + subtle Mod2 body
            const uint32_t pm = static_cast<uint32_t>(MulQ15(mod1, eff_idx)) << 16;
            const int32_t c1 = SinLutQ15(p_car_ + pm);
            const int32_t c2 = SinLutQ15(p_car_ + (static_cast<uint32_t>(MulQ15(mod2, eff_idx >> 2)) << 16));
            out = (c1 + c2) >> 1;
        }
        return out_dc_.Process(ClampQ15(out));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 0)
        {
            std::snprintf(buf, size, "%s", RatioName(value_u16));
            return true;
        }
        if (index == 3)
        {
            std::snprintf(buf, size, "%s", AlgoName(value_u16));
            return true;
        }
        return false;
    }

private:
    static inline int32_t SinLutQ15(uint32_t phase_q32)
    {
        // 64-entry quarter-wave Q15 sine table with linear interpolation (256-entry full wave)
        static constexpr std::array<int16_t, 65> kSinQtr = {
            0,     804,   1608,  2410,  3212,  4011,  4808,  5602,
            6393,  7179,  7962,  8739,  9512,  10278, 11039, 11793,
            12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
            18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
            23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
            27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
            30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
            32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
            32767};
        const uint32_t idx_full = phase_q32 >> 24;          // 0..255
        const uint32_t quad = (idx_full >> 6) & 3U;         // 0..3
        const uint32_t pos = idx_full & 63U;                // 0..63
        const int32_t frac = static_cast<int32_t>((phase_q32 >> 9) & 0x7FFFU);
        const uint32_t lut_i = (quad & 1U) ? (64U - pos) : pos;
        const int32_t a = kSinQtr[lut_i];
        const int32_t b = (quad & 1U) ? kSinQtr[lut_i - 1] : kSinQtr[lut_i + 1];
        const int32_t val = a + MulQ15(b - a, frac);
        return (quad >= 2U) ? -val : val;
    }

    uint32_t sample_rate_ = 44100;
    uint32_t p_car_ = 0, p_mod1_ = 0, p_mod2_ = 0;
    uint32_t car_inc_ = 0, mod1_inc_ = 0, mod2_inc_ = 0;
    int32_t mod1_prev_ = 0;
    int32_t mod_env_q15_ = 0;
    int32_t mod_decay_q15_ = 32720;
    int32_t fm_index_q15_ = 24000;
    int32_t op_fb_q15_ = 4000;
    uint8_t algo_ = 0;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
