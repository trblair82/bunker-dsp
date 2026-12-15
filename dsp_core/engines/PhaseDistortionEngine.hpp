// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief Casio CZ-style Phase Distortion synth engine (Saw/Sqr/Pulse/DblSine/Resonant) in pure Q15/Q32.
 */
class PhaseDistortionEngine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "CZ Phase Dist",
            .category = "Phase Dist",
            .base_params = {{{"Pitch", 19000}, {"Distortion", 28000}, {"Env/Decay", 26000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Waveform", 0}, {"Resonance", 24000}, {"Env -> PD", 32000}, {"Sub Octave", 16000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {0, 24000, 32000, 16000};
        Reset();
    }

    void Reset() override
    {
        phase_ = 0;
        sub_phase_ = 0;
        pd_env_q15_ = 0;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        pd_env_q15_ = kQ15Max;
    }

    void Update(const SynthControls &c) override
    {
        phase_inc_ = ResolvePhaseIncQ32(c, sample_rate_);
        pd_base_q15_ = static_cast<int32_t>(c.timbre >> 1);
        gate_ = c.gate;

        wave_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[0]) * 5U) >> 16);
        if (wave_ > 4) wave_ = 4;
        res_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        env_mod_q15_ = static_cast<int32_t>(deep_params_[2] >> 1);
        sub_mix_q15_ = static_cast<int32_t>(deep_params_[3] >> 1);

        const uint32_t dec_norm = c.env >> 1;
        const int32_t dec_sq = static_cast<int32_t>((dec_norm * dec_norm) >> 15);
        pd_decay_q15_ = 32550 + MulQ15(dec_sq, 210);
    }

#if defined(PICO_RP2040) || defined(PICO_RP2350)
    __attribute__((section(".fastcode.phase_dist"))) __attribute__((noinline))
#endif
    int32_t Process() override
    {
        phase_ += phase_inc_;
        sub_phase_ += (phase_inc_ >> 1);

        if (!gate_)
        {
            pd_env_q15_ = MulQ15(pd_env_q15_, pd_decay_q15_);
        }
        else
        {
            pd_env_q15_ = kQ15Max;
        }

        const uint32_t pd_amt = static_cast<uint32_t>(std::min<int32_t>(
            32767, pd_base_q15_ + MulQ15(pd_env_q15_, env_mod_q15_)));
        // Breakpoint in 0..32767 (16384 = linear sine, down to 1024 = sharp distortion)
        const uint32_t p15 = phase_ >> 17; // 0..32767
        const uint32_t bp = std::max<uint32_t>(1024U, (16384U - ((pd_amt * 15000U) >> 15)) & ~31U);
        if (bp != last_bp_)
        {
            last_bp_ = bp;
            inv_bp_q16_ = (16384U << 16) / bp;
            inv_comp_q16_ = (16384U << 16) / (32768U - bp);
        }

        uint32_t warped15 = p15;
        if (wave_ == 0) // Saw
        {
            warped15 = (p15 < bp) ? ((p15 * inv_bp_q16_) >> 16) : (16384U + (((p15 - bp) * inv_comp_q16_) >> 16));
        }
        else if (wave_ == 1) // Square
        {
            const uint32_t p14 = p15 & 16383U;
            const uint32_t bp2 = bp >> 1;
            const uint32_t half_w = (p14 < bp2) ? ((p14 * inv_bp_q16_) >> 16) : (8192U + (((p14 - bp2) * inv_comp_q16_) >> 16));
            warped15 = (p15 & 16384U) ? (16384U + half_w) : half_w;
        }
        else if (wave_ == 2) // Pulse
        {
            warped15 = (p15 < bp) ? std::min<uint32_t>(32767U, (p15 * inv_bp_q16_) >> 15) : 32767U;
        }
        else if (wave_ == 3) // Double-Sine
        {
            warped15 = (p15 < bp) ? std::min<uint32_t>(32767U, (p15 * inv_bp_q16_) >> 15) : std::min<uint32_t>(32767U, ((p15 - bp) * inv_comp_q16_) >> 15);
        }

        int32_t out = SinLutQ15(warped15 << 17);

        if (wave_ == 4 || res_q15_ > 2048)
        {
            // Windowed CZ resonant harmonic
            const uint32_t res_mult = 1U + ((static_cast<uint32_t>(pd_amt) * 6U) >> 15);
            const int32_t res_osc = SinLutQ15((phase_ * res_mult));
            const int32_t win = 32767 - static_cast<int32_t>(p15);
            const int32_t res_sig = MulQ15(res_osc, win);
            const int32_t mix_res = (wave_ == 4) ? 26000 : (res_q15_ >> 1);
            out = out + MulQ15(res_sig - out, mix_res);
        }

        const int32_t sub = SinLutQ15(sub_phase_);
        out += MulQ15(sub, sub_mix_q15_ >> 1);
        return out_dc_.Process(ClampQ15((out * 24000) >> 15));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 0)
        {
            static constexpr const char *kNames[] = {"Saw", "Square", "Pulse", "Dbl-Sine", "Resonant"};
            const uint8_t m = std::min<uint8_t>(4, static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 5U) >> 16));
            std::snprintf(buf, size, "%s", kNames[m]);
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    uint32_t phase_ = 0, sub_phase_ = 0, phase_inc_ = 0;
    int32_t pd_base_q15_ = 14000;
    int32_t res_q15_ = 12000;
    int32_t env_mod_q15_ = 16000;
    int32_t sub_mix_q15_ = 8000;
    int32_t pd_env_q15_ = 0;
    int32_t pd_decay_q15_ = 32700;
    uint8_t wave_ = 0;
    bool gate_ = true;
    uint32_t last_bp_ = 0;
    uint32_t inv_bp_q16_ = 65536;
    uint32_t inv_comp_q16_ = 65536;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
