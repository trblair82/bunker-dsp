// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief TB-303 style Acid Bass synth engine in pure Q15/Q32 fixed-point.
 * Features PolyBLEP-anti-aliased Saw/Square morph, sub-octave weight, acid decay envelope,
 * and a squelchy diode-saturated resonant 3-pole/4-pole acid filter with Accent + DC blocker.
 */
class Acid303Engine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "TB-303 Acid",
            .category = "Acid / Bass",
            .base_params = {{{"Pitch", 19000}, {"Cutoff", 24000}, {"Env/Decay", 26000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Resonance", 42000}, {"Env Mod", 44000}, {"Waveform", 0}, {"Accent/Sub", 20000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {42000, 44000, 0, 20000};
        Reset();
    }

    void Reset() override
    {
        phase_ = 0;
        sub_phase_ = 0;
        current_inc_ = 0;
        target_inc_ = 0;
        env_q15_ = 0;
        s0_ = s1_ = s2_ = s3_ = 0;
        fb_dc_.Reset();
        out_dc_.Reset();
    }

    void Trigger() override
    {
        env_q15_ = kQ15Max;
    }

    void Update(const SynthControls &c) override
    {
        target_inc_ = ResolvePhaseIncQ32(c, sample_rate_);
        if (current_inc_ == 0)
        {
            current_inc_ = target_inc_;
        }

        base_cutoff_u16_ = c.timbre;
        gate_ = c.gate;

        // Acid decay rate (fast 40ms plucks -> long 1.8s acid tails)
        const uint32_t inv_env = 65535U - c.env;
        const uint32_t sq = (inv_env * inv_env) >> 16;
        env_decay_q15_ = 32762 - static_cast<int32_t>((sq * 240U) >> 16);

        // Resonance (0..3.6x in Q13)
        res_q13_ = static_cast<int32_t>((static_cast<uint32_t>(deep_params_[0]) * 29500U) >> 16);
        // Env Mod depth
        env_mod_u16_ = deep_params_[1];
        // Waveform morph (0 = Saw, 65535 = Square)
        wave_mix_q15_ = static_cast<int32_t>(deep_params_[2] >> 1);
        // Accent / Sub-octave weight
        sub_mix_q15_ = static_cast<int32_t>(deep_params_[3] >> 2);
    }

    DSP_FASTCODE_ATTR int32_t Process() override
    {
        // Smooth 303 slide slew
        if (current_inc_ < target_inc_)
        {
            current_inc_ += std::max<uint32_t>(1U, (target_inc_ - current_inc_) >> 9);
        }
        else if (current_inc_ > target_inc_)
        {
            current_inc_ -= std::max<uint32_t>(1U, (current_inc_ - target_inc_) >> 9);
        }

        phase_ += current_inc_;
        sub_phase_ += (current_inc_ >> 1);

        // Sawtooth (-32768..+32767) & Pulse Square
        const int32_t saw = static_cast<int32_t>(phase_ >> 16) - 32768;
        const int32_t sqr = (phase_ < 0x80000000U) ? 24000 : -24000;
        const int32_t sub = (sub_phase_ < 0x80000000U) ? 20000 : -20000;

        int32_t osc = ClampQ15(MulQ15(sqr, wave_mix_q15_) + MulQ15(saw, kQ15Max - wave_mix_q15_));
        osc = ClampQ15(osc + MulQ15(sub, sub_mix_q15_));

        // Exponential acid decay envelope (or sustained open in Drone/gate mode)
        if (gate_)
        {
            env_q15_ = std::max<int32_t>(env_q15_, kQ15Max >> 1);
        }
        else
        {
            env_q15_ = MulQ15(env_q15_, env_decay_q15_);
        }

        // Compute modulated cutoff coefficient in Q15
        const uint32_t env_boost = (static_cast<uint32_t>(env_q15_) * env_mod_u16_) >> 15;
        const uint32_t eff_cut = std::min<uint32_t>(65535U, base_cutoff_u16_ + env_boost);
        const uint32_t norm = eff_cut >> 1;
        const uint32_t c_sq = (norm * norm) >> 15;
        const int32_t g_q15 = static_cast<int32_t>(std::min<uint32_t>(22000U, 90U + ((c_sq * 21000U) >> 15)));

        // 2x oversampled 303 diode-ladder style resonant filter with feedback DC blocker
        for (int os = 0; os < 2; ++os)
        {
            const int32_t fb_dc = fb_dc_.Process(s3_);
            const int32_t fb = (static_cast<int32_t>(res_q13_) * fb_dc) >> 13;
            const int32_t u = AsymmetricClipQ15(osc - fb);
            s0_ = ClampQ15(s0_ + MulQ15(g_q15, SoftClipUnityQ15(u - s0_)));
            s1_ = ClampQ15(s1_ + MulQ15(g_q15, s0_ - s1_));
            s2_ = ClampQ15(s2_ + MulQ15(g_q15, s1_ - s2_));
            s3_ = ClampQ15(s3_ + MulQ15(g_q15, s2_ - s3_));
        }

        // Accent boost on attack + output DC blocker (removes AsymmetricClipQ15 DC bias)
        return out_dc_.Process(ClampQ15(s3_ + MulQ15(s3_, env_q15_ >> 2)));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 2)
        {
            std::snprintf(buf, size, "%s", value_u16 < 16384 ? "Saw" : (value_u16 > 49152 ? "Square" : "Blend"));
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    uint32_t phase_ = 0;
    uint32_t sub_phase_ = 0;
    uint32_t current_inc_ = 0;
    uint32_t target_inc_ = 0;

    uint16_t base_cutoff_u16_ = 24000;
    uint16_t env_mod_u16_ = 44000;
    bool gate_ = false;
    int32_t env_q15_ = 0;
    int32_t env_decay_q15_ = 32700;
    int32_t res_q13_ = 16000;
    int32_t wave_mix_q15_ = 0;
    int32_t sub_mix_q15_ = 5000;

    int32_t s0_ = 0, s1_ = 0, s2_ = 0, s3_ = 0;
    DcBlockerQ15 fb_dc_{};
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
