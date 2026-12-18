// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include "../Effect.hpp"

namespace bunker_dsp
{

/**
 * @brief Single mono channel for JunoChorusEffect.
 * Pure fixed-point Q15 / Q16.16 — zero divisions/modulos and zero heap allocations.
 * Uses a 512-sample (1 KB) power-of-2 ring buffer per channel (either caller work_buffer or
 * built-in storage) with dual-tap 3-voice Dimension/Ensemble, BBD feedback, analog LFO drift,
 * 1-pole BBD LPF, and DC-blocked feedback/output.
 */
class JunoChorusChannel
{
public:
    static constexpr size_t kBufSize = 512; // Must be power of 2 (~11.6 ms @ 44.1 kHz)
    static constexpr size_t kBufMask = kBufSize - 1;

    void Init(uint32_t sample_rate, int16_t *ext_buffer, uint32_t phase_offset, uint32_t drift_seed)
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
#if !defined(CITADEL_NO_LOCAL_CHORUS_BUF)
        buf_ = ext_buffer ? ext_buffer : local_buf_.data();
#else
        buf_ = ext_buffer;
#endif
        phase_offset_ = phase_offset;
        drift_seed_ = drift_seed;

        // Precompute base LFO scale: (2^32 / sample_rate) in Q32 per Hz
        // ~0.11 Hz drift LFO increment
        drift_inc_ = static_cast<uint32_t>((0x100000000ULL * 11ULL) / (static_cast<uint64_t>(sample_rate_) * 100ULL));
        // Convert ~1.0 ms..6.0 ms to sample counts for current sample rate
        center_q16_ = static_cast<uint32_t>(((sample_rate_ * 32ULL) / 10000ULL) << 16); // ~3.2 ms center
        max_sweep_q16_ = static_cast<uint32_t>(((sample_rate_ * 26ULL) / 10000ULL) << 16); // +/-2.6 ms max sweep

        Reset();
    }

    void Reset()
    {
        if (buf_)
        {
            std::fill(buf_, buf_ + kBufSize, int16_t(0));
        }
        write_pos_ = 0;
        lfo_phase_ = phase_offset_;
        drift_phase_ = drift_seed_;
        lpf_state_ = 0;
        fb_dc_.Reset();
        out_dc_.Reset();
        cur_rate_inc_ = target_rate_inc_;
        cur_depth_q16_ = target_depth_q16_;
        cur_ensemble_q15_ = target_ensemble_q15_;
        cur_feedback_q15_ = target_feedback_q15_;
        cur_drift_q15_ = target_drift_q15_;
    }

    void Update(uint16_t rate_u16, uint16_t depth_u16, uint16_t ensemble_u16,
                uint16_t tone_u16, uint16_t feedback_u16, uint16_t drift_u16)
    {
        // 1. Rate: ~0.12 Hz up to ~5.2 Hz with squared curve (Juno I/II sweet spot ~0.5-0.9 Hz around 30-45%)
        const uint32_t r_sq = (static_cast<uint32_t>(rate_u16) * rate_u16) >> 16;
        const uint32_t hz_x100 = 12U + ((r_sq * 508U) >> 16);
        target_rate_inc_ = static_cast<uint32_t>((0x100000000ULL * hz_x100) / (static_cast<uint64_t>(sample_rate_) * 100ULL));

        // 2. Depth: 0 .. max_sweep_q16_
        const uint32_t d_curve = (static_cast<uint32_t>(depth_u16) + ((static_cast<uint32_t>(depth_u16) * depth_u16) >> 16)) >> 1;
        target_depth_q16_ = static_cast<uint32_t>((static_cast<uint64_t>(max_sweep_q16_) * d_curve) >> 16);

        // 3. Ensemble (2-voice Juno -> 3-voice Dimension blend, 0..32767)
        target_ensemble_q15_ = static_cast<int32_t>(ensemble_u16 >> 1);

        // 4. BBD Tone LPF (Q15: ~0.08 dark vintage .. ~0.92 bright)
        const uint32_t t_sq = (static_cast<uint32_t>(tone_u16) * tone_u16) >> 16;
        lpf_coeff_q15_ = 2600 + static_cast<int32_t>((t_sq * 27500U) >> 16);

        // 5. BBD Feedback (0 .. ~0.48 in Q15, keeps chorus lush without harsh runaway)
        target_feedback_q15_ = static_cast<int32_t>((static_cast<uint32_t>(feedback_u16) * 15700U) >> 16);

        // 6. Analog Drift amount (0..32767)
        target_drift_q15_ = static_cast<int32_t>(drift_u16 >> 1);
    }

#if defined(CITADEL_SYNTH_FASTCODE) || defined(CITADEL_JUNO_FASTCODE)
    __attribute__((section(".fastcode.juno_chorus"))) __attribute__((noinline))
#endif
    int32_t Process(int32_t input)
    {
        // Smooth parameter slews (zero zipper noise on knob sweeps)
        if (target_rate_inc_ > cur_rate_inc_)
        {
            cur_rate_inc_ += std::max<uint32_t>(1U, (target_rate_inc_ - cur_rate_inc_) >> 7);
        }
        else if (target_rate_inc_ < cur_rate_inc_)
        {
            cur_rate_inc_ -= std::max<uint32_t>(1U, (cur_rate_inc_ - target_rate_inc_) >> 7);
        }

        if (target_depth_q16_ > cur_depth_q16_)
        {
            cur_depth_q16_ += std::max<uint32_t>(1U, (target_depth_q16_ - cur_depth_q16_) >> 7);
        }
        else if (target_depth_q16_ < cur_depth_q16_)
        {
            cur_depth_q16_ -= std::max<uint32_t>(1U, (cur_depth_q16_ - target_depth_q16_) >> 7);
        }

        cur_ensemble_q15_ += (target_ensemble_q15_ - cur_ensemble_q15_) >> 7;
        cur_feedback_q15_ += (target_feedback_q15_ - cur_feedback_q15_) >> 7;
        cur_drift_q15_ += (target_drift_q15_ - cur_drift_q15_) >> 7;

        // Analog drift LFO modulates LFO rate by up to +/-25%
        drift_phase_ += drift_inc_;
        const int32_t drift_tri = TriangleQ15(drift_phase_);
        const int32_t drift_mod_q15 = MulQ15(drift_tri, cur_drift_q15_);
        const int32_t rate_delta = (static_cast<int32_t>(cur_rate_inc_ >> 4) * drift_mod_q15) >> 13;
        const uint32_t eff_inc = static_cast<uint32_t>(std::max<int32_t>(1, static_cast<int32_t>(cur_rate_inc_) + rate_delta));

        lfo_phase_ += eff_inc;

        // Primary Juno triangle LFO
        const int32_t tri_a = TriangleQ15(lfo_phase_);
        int32_t wet = ReadTap(center_q16_, cur_depth_q16_, tri_a);

        // Optional 3rd Ensemble voice (120-degree offset tap from the same buffer)
        if (cur_ensemble_q15_ > 16)
        {
            const int32_t tri_b = TriangleQ15(lfo_phase_ + 0x55555555U);
            // Slightly tighter sweep on ensemble voice for thick Dimension swirl
            const int32_t tap_b = ReadTap(center_q16_ + (32U << 16), (cur_depth_q16_ * 3U) >> 2, tri_b);
            const int32_t ens_sum = (wet + tap_b) >> 1;
            wet = MulQ15(ens_sum, cur_ensemble_q15_) + MulQ15(wet, kQ15Max - cur_ensemble_q15_);
        }

        // BBD 1-pole LPF warmth + unity soft-clip
        lpf_state_ += MulQ15(wet - lpf_state_, lpf_coeff_q15_);
        const int32_t warm_wet = SoftClipUnityQ15(lpf_state_);

        // DC-blocked BBD feedback into ring buffer
        const int32_t fb_val = fb_dc_.Process(MulQ15(warm_wet, cur_feedback_q15_));
        buf_[write_pos_] = ClampQ15(SoftClipUnityQ15(input + fb_val));
        write_pos_ = (write_pos_ + 1U) & kBufMask;

        return out_dc_.Process(warm_wet);
    }

private:
    inline int32_t ReadTap(uint32_t center_q16, uint32_t depth_q16, int32_t tri_q15) const
    {
        const int32_t mod_q16 = (tri_q15 * static_cast<int32_t>(depth_q16 >> 8)) >> 7;
        int32_t delay_q16 = static_cast<int32_t>(center_q16) + mod_q16;
        constexpr int32_t min_q16 = 4 << 16;
        constexpr int32_t max_q16 = static_cast<int32_t>(kBufSize - 4) << 16;
        if (delay_q16 < min_q16)
        {
            delay_q16 = min_q16;
        }
        else if (delay_q16 > max_q16)
        {
            delay_q16 = max_q16;
        }

        const size_t int_d = static_cast<size_t>(delay_q16 >> 16);
        const size_t r0 = (write_pos_ - int_d) & kBufMask;
        const size_t r1 = (r0 - 1U) & kBufMask;
        const int32_t frac_q15 = static_cast<int32_t>(delay_q16 & 0xFFFF) >> 1;
        const int32_t s0 = buf_[r0];
        const int32_t s1 = buf_[r1];
        return s0 + (((s1 - s0) * frac_q15) >> 15);
    }

    static inline int32_t TriangleQ15(uint32_t phase)
    {
        const uint32_t top = phase >> 16;
        return top < 32768U
            ? static_cast<int32_t>(top << 1) - 32768
            : 32767 - static_cast<int32_t>((top - 32768U) << 1);
    }

    uint32_t sample_rate_ = 44100;
#if !defined(CITADEL_NO_LOCAL_CHORUS_BUF)
    std::array<int16_t, kBufSize> local_buf_{};
#endif
    int16_t *buf_ = nullptr;
    size_t write_pos_ = 0;

    uint32_t phase_offset_ = 0;
    uint32_t drift_seed_ = 0;
    uint32_t lfo_phase_ = 0;
    uint32_t drift_phase_ = 0;
    uint32_t drift_inc_ = 10700U;
    uint32_t center_q16_ = 141U << 16;
    uint32_t max_sweep_q16_ = 115U << 16;

    uint32_t target_rate_inc_ = 50000U;
    uint32_t cur_rate_inc_ = 50000U;
    uint32_t target_depth_q16_ = 60U << 16;
    uint32_t cur_depth_q16_ = 60U << 16;

    int32_t target_ensemble_q15_ = 10000;
    int32_t cur_ensemble_q15_ = 10000;
    int32_t lpf_coeff_q15_ = 18000;
    int32_t lpf_state_ = 0;
    int32_t target_feedback_q15_ = 2000;
    int32_t cur_feedback_q15_ = 2000;
    int32_t target_drift_q15_ = 10000;
    int32_t cur_drift_q15_ = 10000;

    DcBlockerQ15 fb_dc_;
    DcBlockerQ15 out_dc_;
};

/**
 * @brief Portable fixed-point Juno-60 style BBD Stereo Chorus with 3-Voice Ensemble,
 * BBD Tone, Feedback sheen, and Analog LFO Drift.
 * Uses only 2 KB total delay memory (512 samples/ch), either from work_buffer or built-in.
 */
class JunoChorusEffect : public Effect
{
public:
    const EffectTraits &GetTraits() const override
    {
        static constexpr EffectTraits kTraits{
            .name = "Juno Chorus",
            .category = "Chorus / BBD",
            .supports_mono = true,
            .supports_stereo = true,
            .base_params = {{{"Rate", 22000}, {"Depth", 34000}, {"Mix", 32768}}},
            .deep_param_count = 4,
            .deep_params = {{{"Ensemble", 20000}, {"BBD Tone", 38000}, {"Feedback", 8000}, {"Drift", 20000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) override
    {
        int16_t *buf_l = nullptr;
        int16_t *buf_r = nullptr;
        if (work_buffer && buffer_samples >= JunoChorusChannel::kBufSize * 2U)
        {
            buf_l = work_buffer;
            buf_r = work_buffer + JunoChorusChannel::kBufSize;
        }
        ch_l_.Init(sample_rate, buf_l, 0U, 0U);
        // Classic 180-degree opposing LFO phase on R + offset drift seed
        ch_r_.Init(sample_rate, buf_r, 0x80000000U, 0x6A09E667U);
        deep_params_ = {20000, 38000, 8000, 20000};
    }

    void Reset() override
    {
        ch_l_.Reset();
        ch_r_.Reset();
        cur_dry_wet_q15_ = target_dry_wet_q15_;
    }

    void Update(const EffectControls &c) override
    {
        target_dry_wet_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.param_c) * c.dry_wet) >> 17);
        ch_l_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[2], deep_params_[3]);
        ch_r_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[2], deep_params_[3]);
    }

    int32_t ProcessMono(int32_t input) override
    {
        cur_dry_wet_q15_ += (target_dry_wet_q15_ - cur_dry_wet_q15_) >> 7;
        const int32_t wet = ch_l_.Process(input);
        const int32_t dry = kQ15Max - cur_dry_wet_q15_;
        return ClampQ15(MulQ15(wet, cur_dry_wet_q15_) + MulQ15(input, dry));
    }

#if defined(CITADEL_SYNTH_FASTCODE)
    __attribute__((section(".fastcode.juno_chorus"))) __attribute__((noinline))
#endif
    void ProcessStereo(int32_t &left, int32_t &right) override
    {
        cur_dry_wet_q15_ += (target_dry_wet_q15_ - cur_dry_wet_q15_) >> 7;
        const int32_t wet_l = ch_l_.Process(left);
        const int32_t wet_r = ch_r_.Process(right);
        const int32_t dry = kQ15Max - cur_dry_wet_q15_;
        left = ClampQ15(MulQ15(wet_l, cur_dry_wet_q15_) + MulQ15(left, dry));
        right = ClampQ15(MulQ15(wet_r, cur_dry_wet_q15_) + MulQ15(right, dry));
    }

private:
    JunoChorusChannel ch_l_;
    JunoChorusChannel ch_r_;
    int32_t target_dry_wet_q15_ = 16384;
    int32_t cur_dry_wet_q15_ = 16384;
};

} // namespace bunker_dsp
