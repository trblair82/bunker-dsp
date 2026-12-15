// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief Karplus-Strong physical-modeled Plucked String engine (fixed static delay, zero heap).
 */
class KarplusStringEngine : public SynthEngine
{
public:
    static constexpr size_t kMaxStringLen = 1400; // ~31.5 Hz at 44.1 kHz (2.8 KB RAM)

    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "Plucked String",
            .category = "Physical",
            .base_params = {{{"Pitch", 22000}, {"Damping", 36000}, {"Env/Decay", 32000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Decay", 56000}, {"Pluck Hard", 40000}, {"Dispersion", 16000}, {"Pickup Pos", 22000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {56000, 40000, 16000, 22000};
        Reset();
    }

    void Reset() override
    {
        delay_.fill(0);
        write_idx_ = 0;
        excite_rem_ = 0;
        lp_state_ = 0;
        ap_state_ = 0;
        rng_ = 0x12345678U;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        excite_rem_ = std::max<size_t>(16, period_smp_);
    }

    void Update(const SynthControls &c) override
    {
        const uint32_t inc = ResolvePhaseIncQ32(c, sample_rate_);
        if (inc > 0)
        {
            const uint32_t sr = sample_rate_ > 0 ? sample_rate_ : 44100;
            const uint64_t period = (1ULL << 32) / inc;
            period_smp_ = static_cast<size_t>(std::clamp<uint64_t>(period, 8ULL, kMaxStringLen - 2ULL));
            (void)sr;
        }
        damp_q15_ = 6000 + ((static_cast<int32_t>(c.timbre >> 1) * 26000) >> 15);
        decay_q15_ = 30800 + ((static_cast<int32_t>(deep_params_[0] >> 1) * 1920) >> 15);
        hardness_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        dispersion_q15_ = static_cast<int32_t>(deep_params_[2] >> 2);
        pickup_off_ = 1 + ((static_cast<size_t>(deep_params_[3]) * (period_smp_ >> 1)) >> 16);
        excite_step_q14_ = static_cast<int32_t>(16384U / std::max<size_t>(1, period_smp_));
    }

    int32_t Process() override
    {
        int32_t excite = 0;
        if (excite_rem_ > 0)
        {
            rng_ = rng_ * 1664525U + 1013904223U;
            const int32_t noise = static_cast<int32_t>(rng_ >> 17) - 16384;
            const int32_t soft = static_cast<int32_t>(excite_rem_) * excite_step_q14_;
            excite = soft + MulQ15(noise - soft, hardness_q15_);
            --excite_rem_;
        }

        size_t read_idx = write_idx_ + kMaxStringLen - period_smp_;
        if (read_idx >= kMaxStringLen)
        {
            read_idx -= kMaxStringLen;
        }
        const int32_t delayed = delay_[read_idx];

        // 1-pole loop damping + gentle dispersion allpass
        lp_state_ += MulQ15(delayed - lp_state_, damp_q15_);
        const int32_t ap_in = lp_state_;
        const int32_t ap_out = ap_state_ + MulQ15(ap_in - ap_state_, dispersion_q15_);
        ap_state_ = ap_in;

        const int32_t next = ClampQ15(excite + MulQ15(ap_out, decay_q15_));
        delay_[write_idx_] = static_cast<int16_t>(next);

        size_t pick_idx = write_idx_ + kMaxStringLen - std::min(pickup_off_, period_smp_ - 1);
        if (pick_idx >= kMaxStringLen)
        {
            pick_idx -= kMaxStringLen;
        }
        const int32_t out = next - (delay_[pick_idx] >> 1);

        if (++write_idx_ >= kMaxStringLen)
        {
            write_idx_ = 0;
        }
        return out_dc_.Process(ClampQ15((out * 38000) >> 15));
    }

private:
    uint32_t sample_rate_ = 44100;
    std::array<int16_t, kMaxStringLen> delay_{};
    size_t write_idx_ = 0;
    size_t period_smp_ = 200;
    size_t pickup_off_ = 40;
    size_t excite_rem_ = 0;
    int32_t excite_step_q14_ = 80;
    int32_t lp_state_ = 0;
    int32_t ap_state_ = 0;
    int32_t damp_q15_ = 22000;
    int32_t decay_q15_ = 32400;
    int32_t hardness_q15_ = 20000;
    int32_t dispersion_q15_ = 4000;
    uint32_t rng_ = 0x12345678U;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
