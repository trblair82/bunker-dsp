// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
#include <vector>
#endif
#include "../Effect.hpp"

namespace citadel_dsp
{

/**
 * @brief Single mono channel for Gloomclock (dark clock-sagging repeater, decimator + feedback bit-rot,
 * dirty LPF, ~14 Hz DC blocker, 4-stage allpass diffuser, and multi-interval pitch shimmer).
 * Pure fixed-point Q15 / Q16.16 — zero divisions/modulos and zero heap allocations inside Process().
 */
class GloomclockChannel
{
public:
    static constexpr size_t kAllpassCount = 4;
    static constexpr size_t kShimmerSize = 1024; // Must be power of 2

    void Init(uint32_t sample_rate, int16_t *work_buffer, size_t buffer_samples, uint32_t detune_q16 = 0)
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        detune_q16_ = detune_q16;
        buffer_ = work_buffer;

        static constexpr std::array<size_t, kAllpassCount> kDesiredApLens = {149, 211, 293, 389};
        size_t total_ap = 0;
        for (size_t l : kDesiredApLens)
        {
            total_ap += l;
        }

        if (buffer_ && buffer_samples > total_ap + 256)
        {
            delay_len_ = buffer_samples - total_ap;
            size_t off = delay_len_;
            for (size_t i = 0; i < kAllpassCount; ++i)
            {
                ap_buf_[i] = buffer_ + off;
                ap_len_[i] = kDesiredApLens[i];
                off += ap_len_[i];
            }
        }
        else
        {
            delay_len_ = 0;
            for (size_t i = 0; i < kAllpassCount; ++i)
            {
                ap_buf_[i] = nullptr;
                ap_len_[i] = 0;
            }
        }
        Reset();
    }

    void Reset()
    {
        if (buffer_ && delay_len_ > 0)
        {
            std::fill(buffer_, buffer_ + delay_len_, int16_t(0));
            for (size_t i = 0; i < kAllpassCount; ++i)
            {
                if (ap_buf_[i])
                {
                    std::fill(ap_buf_[i], ap_buf_[i] + ap_len_[i], int16_t(0));
                }
                ap_pos_[i] = 0;
            }
        }
        shimmer_buf_.fill(0);
        delay_write_ = 0;
        delay_pos_q16_ = static_cast<uint32_t>(delay_samples_) << 16;
        shimmer_write_ = 0;
        shimmer_read_q16_ = 0;
        clock_phase_q16_ = 0;
        held_sample_ = 0;
        sag_phase_ = detune_q16_ * 100000U;
        lpf_state_ = 0;
        shimmer_lpf_state_ = 0;
        dc_x1_ = 0;
        dc_y1_ = 0;
        last_fb_out_ = 0;
    }

    void Update(uint16_t clock_time_u16, uint16_t fb_gloom_u16, uint16_t crush_u16,
                uint16_t tone_u16, uint16_t diffuse_u16, uint8_t pitch_mode)
    {
        // 1. Delay length: ~680ms down to ~24ms with balanced curve
        if (delay_len_ > 64)
        {
            const uint32_t max_d = static_cast<uint32_t>(std::min<size_t>(delay_len_ - 2, (sample_rate_ * 68U) / 100U));
            const uint32_t min_d = static_cast<uint32_t>(std::max<size_t>(256U, (sample_rate_ * 24U) / 1000U));
            const uint32_t inv = 65535U - clock_time_u16;
            const uint32_t inv_sq = (inv * inv) >> 16;
            const uint32_t curve = (inv + inv_sq) >> 1;
            delay_samples_ = min_d + ((curve * (max_d - min_d)) >> 16);
        }
        else
        {
            delay_samples_ = 1;
        }

        // Sample-and-hold clock increment in Q16.16 (~220 Hz floor up to ~22 kHz)
        const uint32_t sq = (static_cast<uint32_t>(clock_time_u16) * clock_time_u16) >> 16;
        clock_inc_q16_ = 330U + ((sq * 32400U) >> 16) + detune_q16_;

        // 2. Feedback (0..0.94 in Q15) & Gloom Pitch Blend (0..0.70 in Q15)
        feedback_q15_ = static_cast<int32_t>((static_cast<uint32_t>(fb_gloom_u16) * 30800U) >> 16);
        shimmer_q15_ = fb_gloom_u16 > 10000
            ? static_cast<int32_t>(((static_cast<uint32_t>(fb_gloom_u16) - 10000U) * 22937U) / 55535U)
            : 0;

        // 3. Crush: decimation mix + symmetric bit reduction (0..10 bits) + feedback bit-rot grit
        crush_mix_q15_ = static_cast<int32_t>(crush_u16 >> 1);
        const uint32_t shift_amt = (static_cast<uint32_t>(crush_u16) * 10U) >> 16;
        bit_step_ = 1 << shift_amt;
        bit_mask_ = static_cast<int32_t>(~(bit_step_ - 1));
        grit_q15_ = static_cast<int32_t>(crush_u16 >> 2); // 0..0.50 asymmetric grit in feedback

        // 4. Dirty 1-pole LPF tone in feedback (1200 -> 26000, darker default range for Gloomclock)
        const uint32_t t_sq = (static_cast<uint32_t>(tone_u16) * tone_u16) >> 16;
        lpf_g_q15_ = 1200 + static_cast<int32_t>((t_sq * 24800U) >> 16);

        // 5. Allpass diffuser wet blend (0..32767) & stereo cross-feedback (0..0.38)
        diffuse_q15_ = static_cast<int32_t>(diffuse_u16 >> 1);
        xfeed_q15_ = static_cast<int32_t>((static_cast<uint32_t>(diffuse_u16) * 12450U) >> 16);

        // 6. Multi-interval shimmer step in Q16.16:
        //    0 = Sub -12 (0.5x), 1 = 4th -5 (0.749x), 2 = 5th +7 (1.498x), 3 = Oct +12 (2.0x)
        static constexpr std::array<uint32_t, 4> kPitchStepsQ16 = {32768U, 49098U, 98196U, 131072U};
        shimmer_inc_q16_ = kPitchStepsQ16[pitch_mode & 3U];
    }

    inline int32_t LastFeedback() const { return last_fb_out_; }

    int32_t Process(int32_t input, int32_t cross_fb_in = 0)
    {
        // Slow dying-quartz clock sag LFO (~0.32 Hz triangle)
        sag_phase_ += 31000U;
        const uint32_t tri_raw = sag_phase_ >> 16; // 0..65535
        const int32_t sag_bipolar = static_cast<int32_t>(tri_raw < 32768U ? tri_raw : (65535U - tri_raw)) - 16384; // -16384..+16383
        const int32_t sag_delay_q16 = sag_bipolar * 28; // ~ +/-7 samples drift in Q16.16
        const int32_t sag_clk_mod = sag_bipolar >> 5;   // subtle S&H clock drift

        // 1. Clock-stepped Sample & Hold + Rounded Bit Reduction
        const int32_t eff_inc = std::max<int32_t>(220, static_cast<int32_t>(clock_inc_q16_) + sag_clk_mod);
        clock_phase_q16_ += static_cast<uint32_t>(eff_inc);
        if (clock_phase_q16_ >= 65536U)
        {
            clock_phase_q16_ &= 0xFFFFU;
            held_sample_ = input;
        }
        const int32_t half_step = bit_step_ >> 1;
        const int32_t bit_crushed = (held_sample_ + half_step) & bit_mask_;
        const int32_t crushed_in = ClampQ15(
            MulQ15(bit_crushed, crush_mix_q15_) + MulQ15(input, kQ15Max - crush_mix_q15_));

        if (!buffer_ || delay_len_ < 4)
        {
            return crushed_in;
        }

        // 2. Smooth delay_pos_q16_ + clock sag drift (no % or / in audio loop)
        const uint32_t target_q16 = static_cast<uint32_t>(delay_samples_) << 16;
        if (delay_pos_q16_ < target_q16)
        {
            const uint32_t diff = target_q16 - delay_pos_q16_;
            delay_pos_q16_ += std::max<uint32_t>(1U, diff >> 7);
        }
        else if (delay_pos_q16_ > target_q16)
        {
            const uint32_t diff = delay_pos_q16_ - target_q16;
            delay_pos_q16_ -= std::max<uint32_t>(1U, diff >> 7);
        }

        const int32_t mod_pos_q16 = std::max<int32_t>(65536, static_cast<int32_t>(delay_pos_q16_) + sag_delay_q16);
        const size_t d_int = std::min<size_t>(delay_len_ - 2, static_cast<size_t>(mod_pos_q16 >> 16));
        const int32_t frac_q15 = static_cast<int32_t>((mod_pos_q16 & 0xFFFF) >> 1);
        const size_t read_a = (delay_write_ >= d_int) ? (delay_write_ - d_int) : (delay_write_ + delay_len_ - d_int);
        const size_t read_b = (read_a == 0) ? (delay_len_ - 1) : (read_a - 1);
        const int32_t s_a = buffer_[read_a];
        const int32_t s_b = buffer_[read_b];
        const int32_t delayed = s_a + MulQ15(s_b - s_a, frac_q15);

        // 3. Multi-interval pitch tap from linearly interpolated, triangle-crossfaded ring buffer
        shimmer_buf_[shimmer_write_] = static_cast<int16_t>(delayed);
        shimmer_write_ = (shimmer_write_ + 1) & (kShimmerSize - 1);

        shimmer_read_q16_ = (shimmer_read_q16_ + shimmer_inc_q16_) & ((kShimmerSize << 16) - 1);
        const size_t idx_a = (shimmer_read_q16_ >> 16) & (kShimmerSize - 1);
        const size_t idx_a1 = (idx_a + 1) & (kShimmerSize - 1);
        const size_t idx_b = (idx_a + (kShimmerSize >> 1)) & (kShimmerSize - 1);
        const size_t idx_b1 = (idx_b + 1) & (kShimmerSize - 1);
        const int32_t s_frac = static_cast<int32_t>((shimmer_read_q16_ & 0xFFFFU) >> 1);

        const int32_t tap_a = shimmer_buf_[idx_a] + MulQ15(shimmer_buf_[idx_a1] - shimmer_buf_[idx_a], s_frac);
        const int32_t tap_b = shimmer_buf_[idx_b] + MulQ15(shimmer_buf_[idx_b1] - shimmer_buf_[idx_b], s_frac);

        // Triangle crossfade between two 180-deg out-of-phase read heads (half = 512 -> >> 9, zero division)
        const size_t dist = (shimmer_write_ + kShimmerSize - idx_a) & (kShimmerSize - 1);
        const int32_t half = static_cast<int32_t>(kShimmerSize >> 1);
        const int32_t d_tri = dist < static_cast<size_t>(half)
            ? static_cast<int32_t>(dist)
            : (static_cast<int32_t>(kShimmerSize) - static_cast<int32_t>(dist));
        const int32_t win_a_q15 = (d_tri * kQ15Max) >> 9;
        const int32_t win_b_q15 = kQ15Max - win_a_q15;
        const int32_t pitched = MulQ15(tap_a, win_a_q15) + MulQ15(tap_b, win_b_q15);

        // 4. Dirty LPF + progressive feedback bit-rot + convex pitch crossfade + ~14 Hz DC blocker
        lpf_state_ = ClampQ15(lpf_state_ + MulQ15(lpf_g_q15_, delayed - lpf_state_));
        shimmer_lpf_state_ = ClampQ15(shimmer_lpf_state_ + MulQ15(16000, pitched - shimmer_lpf_state_));

        // Subtle asymmetric diode/bit-rot grit inside feedback loop
        const int32_t asym = MulQ15(lpf_state_, std::abs(lpf_state_));
        const int32_t gritty_body = ClampQ15(lpf_state_ + MulQ15(asym, grit_q15_));

        const int32_t body_trim_q15 = kQ15Max - shimmer_q15_;
        const int32_t fb_with_pitch = ClampQ15(
            MulQ15(gritty_body, body_trim_q15) + MulQ15(shimmer_lpf_state_, shimmer_q15_));
        const int32_t fb_sat = SoftClipUnityQ15(MulQ15(fb_with_pitch, feedback_q15_));

        const int32_t fb_dc_blocked = ClampQ15(fb_sat - dc_x1_ + dc_y1_ - (dc_y1_ >> 9));
        dc_x1_ = fb_sat;
        dc_y1_ = fb_dc_blocked;
        last_fb_out_ = fb_dc_blocked;

        // Energy-preserving stereo cross-feedback blend (0 in mono)
        const int32_t fb_mixed = xfeed_q15_ > 0
            ? ClampQ15(MulQ15(fb_dc_blocked, kQ15Max - xfeed_q15_) + MulQ15(cross_fb_in, xfeed_q15_))
            : fb_dc_blocked;

        buffer_[delay_write_] = ClampQ15(crushed_in + fb_mixed);
        delay_write_ = (delay_write_ + 1 == delay_len_) ? 0 : (delay_write_ + 1);

        // 5. 4-stage allpass diffuser on wet signal
        const int32_t wet_tap = ClampQ15(delayed + MulQ15(pitched, shimmer_q15_ >> 1));
        int32_t diffused = wet_tap;
        static constexpr int32_t kApGainQ15 = 19660; // ~0.60
        for (size_t i = 0; i < kAllpassCount; ++i)
        {
            if (!ap_buf_[i] || ap_len_[i] == 0)
            {
                continue;
            }
            const int32_t buf_out = ap_buf_[i][ap_pos_[i]];
            const int32_t v = ClampQ15(diffused + MulQ15(buf_out, kApGainQ15));
            ap_buf_[i][ap_pos_[i]] = static_cast<int16_t>(v);
            diffused = ClampQ15(buf_out - MulQ15(v, kApGainQ15));
            ap_pos_[i] = (ap_pos_[i] + 1 == ap_len_[i]) ? 0 : (ap_pos_[i] + 1);
        }

        return ClampQ15(MulQ15(diffused, diffuse_q15_) + MulQ15(wet_tap, kQ15Max - diffuse_q15_));
    }

private:
    uint32_t sample_rate_ = 44100;
    uint32_t detune_q16_ = 0;
    int16_t *buffer_ = nullptr;
    size_t delay_len_ = 0;
    size_t delay_samples_ = 4096;
    uint32_t delay_pos_q16_ = 4096U << 16;
    size_t delay_write_ = 0;

    std::array<int16_t *, kAllpassCount> ap_buf_{};
    std::array<size_t, kAllpassCount> ap_len_{};
    std::array<size_t, kAllpassCount> ap_pos_{};

    std::array<int16_t, kShimmerSize> shimmer_buf_{};
    size_t shimmer_write_ = 0;
    uint32_t shimmer_read_q16_ = 0;
    uint32_t shimmer_inc_q16_ = 32768U;

    uint32_t clock_phase_q16_ = 0;
    uint32_t clock_inc_q16_ = 4096;
    int32_t held_sample_ = 0;
    uint32_t sag_phase_ = 0;

    int32_t feedback_q15_ = 16384;
    int32_t shimmer_q15_ = 0;
    int32_t crush_mix_q15_ = 16384;
    int32_t bit_step_ = 1;
    int32_t bit_mask_ = ~0;
    int32_t grit_q15_ = 0;
    int32_t lpf_g_q15_ = 12000;
    int32_t lpf_state_ = 0;
    int32_t shimmer_lpf_state_ = 0;
    int32_t dc_x1_ = 0;
    int32_t dc_y1_ = 0;
    int32_t last_fb_out_ = 0;
    int32_t diffuse_q15_ = 16384;
    int32_t xfeed_q15_ = 0;
};

/**
 * @brief Portable Gloomclock Effect (Mono & Stereo).
 * Base knobs: [0] Clock / Time, [1] Fb / Gloom, [2] Mix
 * Deep params: [0] Crush / Bits, [1] Tone LPF, [2] Diffuse, [3] Pitch (Sub -12 / 4th -5 / 5th +7 / Oct +12)
 */
class GloomclockEffect : public Effect
{
public:
    static constexpr size_t kDesktopFallbackSamples = 65536;

    static const char *PitchModeName(uint16_t value_u16)
    {
        const uint8_t idx = static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 4U) >> 16);
        switch (idx)
        {
        case 0: return "Sub -12";
        case 1: return "4th -5";
        case 2: return "5th +7";
        default: return "Oct +12";
        }
    }

    const EffectTraits &GetTraits() const override
    {
        static constexpr EffectTraits kTraits{
            .name = "Gloomclock",
            .category = "Delay / Gloom",
            .supports_mono = true,
            .supports_stereo = true,
            .base_params = {{{"Clock/Time", 28000}, {"Fb/Gloom", 38000}, {"Mix", 32768}}},
            .deep_param_count = 4,
            .deep_params = {{{"Crush/Bits", 22000}, {"Tone LPF", 34000}, {"Diffuse", 38000}, {"Pitch", 0}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) override
    {
        int16_t *buf = work_buffer;
        size_t total = buffer_samples;
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
        if (!buf || total < 4096)
        {
            owned_buffer_.assign(kDesktopFallbackSamples, 0);
            buf = owned_buffer_.data();
            total = owned_buffer_.size();
        }
#endif
        const size_t half = total / 2;
        const size_t len_l = half;
        const size_t len_r = std::min(total - half, (half * 95U) / 100U);
        ch_l_.Init(sample_rate, buf, len_l, 0);
        ch_r_.Init(sample_rate, buf ? (buf + half) : nullptr, len_r, 45);
        deep_params_ = {22000, 34000, 38000, 0};
        Update(last_controls_);
    }

    void InitStereo(uint32_t sample_rate, int16_t *buf_l, size_t len_l, int16_t *buf_r, size_t len_r)
    {
        ch_l_.Init(sample_rate, buf_l, len_l, 0);
        ch_r_.Init(sample_rate, buf_r, len_r, 45);
        deep_params_ = {22000, 34000, 38000, 0};
        Update(last_controls_);
    }

    void SetDeepParam(uint8_t index, uint16_t value_u16) override
    {
        Effect::SetDeepParam(index, value_u16);
        Update(last_controls_);
    }

    void Reset() override
    {
        ch_l_.Reset();
        ch_r_.Reset();
    }

    void Update(const EffectControls &c) override
    {
        last_controls_ = c;
        dry_wet_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.param_c) * c.dry_wet) >> 17);
        const uint8_t pitch_mode = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[3]) * 4U) >> 16);
        ch_l_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[2], pitch_mode);
        ch_r_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[2], pitch_mode);
    }

    int32_t ProcessMono(int32_t input) override
    {
        const int32_t wet = ch_l_.Process(input, 0);
        const int32_t dry = kQ15Max - dry_wet_q15_;
        return ClampQ15(MulQ15(wet, dry_wet_q15_) + MulQ15(input, dry));
    }

    void ProcessStereo(int32_t &left, int32_t &right) override
    {
        // Inverted-polarity stereo cross-feedback (L <- -fb_R, R <- +fb_L) for wide, hollow gloom
        const int32_t fb_l = ch_l_.LastFeedback();
        const int32_t fb_r = ch_r_.LastFeedback();
        const int32_t wet_l = ch_l_.Process(left, -fb_r);
        const int32_t wet_r = ch_r_.Process(right, fb_l);
        const int32_t dry = kQ15Max - dry_wet_q15_;
        left = ClampQ15(MulQ15(wet_l, dry_wet_q15_) + MulQ15(left, dry));
        right = ClampQ15(MulQ15(wet_r, dry_wet_q15_) + MulQ15(right, dry));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 3)
        {
            std::snprintf(buf, size, "%s", PitchModeName(value_u16));
            return true;
        }
        return false;
    }

private:
    GloomclockChannel ch_l_;
    GloomclockChannel ch_r_;
    EffectControls last_controls_{};
    int32_t dry_wet_q15_ = 16384;
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
    std::vector<int16_t> owned_buffer_;
#endif
};

} // namespace citadel_dsp
