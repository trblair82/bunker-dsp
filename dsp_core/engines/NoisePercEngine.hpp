// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief Analog/Digital Percussion & Industrial Noise engine (FM Kick/Tom, Snare, Metallic Hat, Glitch).
 */
class NoisePercEngine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "Noise Perc",
            .category = "Percussion",
            .base_params = {{{"Pitch", 16000}, {"Noise/Metal", 20000}, {"Decay", 20000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Voice Mode", 0}, {"Pitch Sweep", 36000}, {"Crunch", 12000}, {"Snap", 28000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {0, 36000, 12000, 28000};
        Reset();
    }

    void Reset() override
    {
        phase_ = 0;
        metal_phases_.fill(0);
        pitch_env_q15_ = 0;
        amp_env_q15_ = 0;
        hold_cnt_ = 0;
        held_sample_ = 0;
        rng_ = 0x9E3779B9U;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        pitch_env_q15_ = kQ15Max;
        amp_env_q15_ = kQ15Max;
    }

    void Update(const SynthControls &c) override
    {
        base_inc_ = ResolvePhaseIncQ32(c, sample_rate_);
        static constexpr std::array<uint32_t, 4> kMetalMult = {1024, 1511, 2147, 3319};
        for (size_t i = 0; i < 4; ++i)
        {
            metal_incs_[i] = static_cast<uint32_t>((static_cast<uint64_t>(base_inc_) * kMetalMult[i]) >> 9);
        }
        noise_mix_q15_ = static_cast<int32_t>(c.timbre >> 1);
        gate_ = c.gate;

        mode_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[0]) * 4U) >> 16);
        if (mode_ > 3) mode_ = 3;
        sweep_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        crunch_hold_ = 1U + (deep_params_[2] >> 12); // 1..16 sample-hold
        snap_q15_ = static_cast<int32_t>(deep_params_[3] >> 1);

        const uint32_t dec_norm = c.env >> 1;
        const int32_t dec_sq = static_cast<int32_t>((dec_norm * dec_norm) >> 15);
        amp_decay_q15_ = 32400 + MulQ15(dec_sq, 355);
        pitch_decay_q15_ = 32000 + MulQ15(snap_q15_, 600);
    }

    int32_t Process() override
    {
        pitch_env_q15_ = MulQ15(pitch_env_q15_, pitch_decay_q15_);
        if (!gate_)
        {
            amp_env_q15_ = MulQ15(amp_env_q15_, amp_decay_q15_);
        }
        else
        {
            amp_env_q15_ = kQ15Max;
        }

        // Exponential-feel pitch sweep (up to ~6x base pitch)
        const uint32_t sweep_mult_q12 = 4096U + ((static_cast<uint32_t>(MulQ15(pitch_env_q15_, sweep_q15_)) * 20480U) >> 15);
        const uint32_t inc = ((base_inc_ >> 13) * sweep_mult_q12) << 1;
        phase_ += inc;

        const int32_t body = SinLutQ15(phase_);

        // 4-oscillator metallic XOR + LFSR noise
        uint32_t xor_bits = 0;
        for (size_t i = 0; i < 4; ++i)
        {
            metal_phases_[i] += metal_incs_[i];
            xor_bits ^= (metal_phases_[i] >> 31);
        }
        rng_ = rng_ * 1664525U + 1013904223U;
        const int32_t lfsr = static_cast<int32_t>(rng_ >> 17) - 16384;
        const int32_t metal = xor_bits ? 16384 : -16384;

        int32_t raw = body;
        if (mode_ == 0) // FM Kick/Tom
        {
            raw = body + MulQ15(lfsr, MulQ15(noise_mix_q15_, pitch_env_q15_));
        }
        else if (mode_ == 1) // Snare
        {
            raw = MulQ15(body, 22000) + MulQ15(lfsr, noise_mix_q15_);
        }
        else if (mode_ == 2) // Metallic Hat
        {
            raw = MulQ15(metal, 24000) + MulQ15(lfsr, noise_mix_q15_ >> 1);
        }
        else // Industrial Glitch
        {
            raw = (body ^ lfsr) + MulQ15(metal, noise_mix_q15_);
        }

        if (++hold_cnt_ >= crunch_hold_)
        {
            hold_cnt_ = 0;
            held_sample_ = MulQ15(raw, amp_env_q15_);
        }

        return out_dc_.Process(ClampQ15((held_sample_ * 28000) >> 15));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 0)
        {
            static constexpr const char *kNames[] = {"FM Kick", "Snare", "Metal Hat", "Glitch"};
            const uint8_t m = std::min<uint8_t>(3, static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 4U) >> 16));
            std::snprintf(buf, size, "%s", kNames[m]);
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    uint32_t phase_ = 0, base_inc_ = 0;
    std::array<uint32_t, 4> metal_phases_{};
    std::array<uint32_t, 4> metal_incs_{};
    int32_t pitch_env_q15_ = 0, amp_env_q15_ = 0;
    int32_t amp_decay_q15_ = 32600, pitch_decay_q15_ = 32300;
    int32_t noise_mix_q15_ = 10000, sweep_q15_ = 18000, snap_q15_ = 14000;
    uint32_t crunch_hold_ = 1, hold_cnt_ = 0;
    int32_t held_sample_ = 0;
    uint32_t rng_ = 0x9E3779B9U;
    uint8_t mode_ = 0;
    bool gate_ = true;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
