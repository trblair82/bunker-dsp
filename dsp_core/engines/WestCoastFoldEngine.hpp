// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief West Coast Wavefolder synth engine (Buchla/0-Coast inspired) in pure Q15/Q32 fixed-point.
 */
class WestCoastFoldEngine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "West Coast Fold",
            .category = "West Coast",
            .base_params = {{{"Pitch", 19000}, {"Fold", 28000}, {"Env/LPG", 24000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Symmetry", 0}, {"Sub Octave", 16000}, {"Fold Mode", 16000}, {"LPG Mod", 32000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {0, 16000, 16000, 32000};
        Reset();
    }

    void Reset() override
    {
        phase_ = 0;
        sub_phase_ = 0;
        lpg_env_q15_ = 0;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        lpg_env_q15_ = kQ15Max;
    }

    void Update(const SynthControls &c) override
    {
        phase_inc_ = ResolvePhaseIncQ32(c, sample_rate_);
        fold_drive_u16_ = c.timbre;
        gate_ = c.gate;

        symmetry_q15_ = static_cast<int32_t>(deep_params_[0] >> 2);
        sub_mix_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        fold_mode_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[2]) * 4U) >> 16);
        if (fold_mode_ > 3) fold_mode_ = 3;
        lpg_mod_q15_ = static_cast<int32_t>(deep_params_[3] >> 1);

        const uint32_t dec_norm = c.env >> 1;
        const int32_t dec_sq = static_cast<int32_t>((dec_norm * dec_norm) >> 15);
        lpg_decay_q15_ = 32580 + MulQ15(dec_sq, 182);
    }

    int32_t Process() override
    {
        phase_ += phase_inc_;
        sub_phase_ += (phase_inc_ >> 1);

        if (!gate_)
        {
            lpg_env_q15_ = MulQ15(lpg_env_q15_, lpg_decay_q15_);
        }
        else
        {
            lpg_env_q15_ = kQ15Max;
        }

        // Core sine/triangle blend
        const int32_t core = SinLutQ15(phase_);
        const int32_t sub = SinLutQ15(sub_phase_);
        const int32_t env_drive = MulQ15(lpg_env_q15_, lpg_mod_q15_);
        const int32_t total_drive = std::min<int32_t>(65535, static_cast<int32_t>(fold_drive_u16_ >> 1) + env_drive);

        // Gain from 1.0x up to ~6.5x
        const int32_t gain_q12 = 4096 + ((total_drive * 22000) >> 15);
        int32_t x = ((core * gain_q12) >> 12) + symmetry_q15_;

        const int32_t stages = (fold_mode_ == 0) ? 1 : (fold_mode_ == 1) ? 2 : 3;
        if (fold_mode_ == 3)
        {
            // Asymmetric diode fold
            if (x > kQ15Max) x = kQ15Max - ((x - kQ15Max) >> 1);
            if (x < -kQ15Max) x = -2 * kQ15Max - x;
        }
        for (int32_t s = 0; s < stages; ++s)
        {
            if (x > kQ15Max) x = 2 * kQ15Max - x;
            else if (x < -kQ15Max) x = -2 * kQ15Max - x;
        }
        x = ClampQ15(x);

        const int32_t mixed = x + MulQ15(sub, sub_mix_q15_ >> 1);
        return out_dc_.Process(ClampQ15((mixed * 24000) >> 15));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 2)
        {
            static constexpr const char *kNames[] = {"1-Stage", "2-Stage", "3-Stage", "Asymmetric"};
            const uint8_t m = std::min<uint8_t>(3, static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 4U) >> 16));
            std::snprintf(buf, size, "%s", kNames[m]);
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    uint32_t phase_ = 0, sub_phase_ = 0, phase_inc_ = 0;
    uint16_t fold_drive_u16_ = 28000;
    int32_t symmetry_q15_ = 0;
    int32_t sub_mix_q15_ = 8000;
    int32_t lpg_env_q15_ = 0;
    int32_t lpg_decay_q15_ = 32700;
    int32_t lpg_mod_q15_ = 16000;
    uint8_t fold_mode_ = 1;
    bool gate_ = true;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
