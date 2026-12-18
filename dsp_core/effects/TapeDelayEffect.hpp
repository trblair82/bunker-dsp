// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
#include <vector>
#endif
#include "../Effect.hpp"

namespace bunker_dsp
{

/**
 * @brief Single mono channel for TapeDelayEffect.
 * Pure fixed-point Q15 / Q16.16 — zero divisions/modulos and zero heap allocations inside Process().
 * Features slewed tape-head delay time (pitch warble on time changes), dual-LFO wow & flutter,
 * 1-pole tape tone LPF, subtle bit/clock crush, unity soft-clipping, and DC-blocked feedback/output.
 */
class TapeDelayChannel
{
public:
    void Init(uint32_t sample_rate, int16_t *work_buffer, size_t buffer_samples, uint32_t lfo_seed = 0, int32_t head_offset_q15 = 0)
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        buffer_ = work_buffer;
        delay_len_ = (buffer_ && buffer_samples >= 64) ? buffer_samples : 0;
        lfo_seed_ = lfo_seed;
        head_offset_q15_ = head_offset_q15;

        // Precompute LFO phase increments (32-bit full-scale phase) without division in Process()
        // Wow ~0.55 Hz, Flutter ~5.7 Hz
        wow_inc_ = static_cast<uint32_t>((0x100000000ULL * 55ULL) / (static_cast<uint64_t>(sample_rate_) * 100ULL));
        flutter_inc_ = static_cast<uint32_t>((0x100000000ULL * 57ULL) / (static_cast<uint64_t>(sample_rate_) * 10ULL));
        target_delay_q16_ = (delay_len_ > 16) ? (static_cast<uint32_t>(std::min<size_t>(12000U, delay_len_ / 2)) << 16) : (1U << 16);

        Reset();
    }

    void Reset()
    {
        if (buffer_ && delay_len_ > 0)
        {
            std::fill(buffer_, buffer_ + delay_len_, int16_t(0));
        }
        write_pos_ = 0;
        wow_phase_ = lfo_seed_;
        flutter_phase_ = lfo_seed_ * 7U;
        lpf_state_ = 0;
        fb_dc_.Reset();
        out_dc_.Reset();
        last_delayed_ = 0;
        held_crush_ = 0;
        crush_hold_cnt_ = 0;
        cur_delay_q16_ = target_delay_q16_;
        cur_wow_depth_q16_ = target_wow_depth_q16_;
        cur_feedback_q15_ = target_feedback_q15_;
        cur_crush_mix_q15_ = target_crush_mix_q15_;
    }

    void Update(uint16_t time_u16, uint16_t feedback_u16, uint16_t wow_flutter_u16,
                uint16_t tone_u16, uint16_t crush_u16, int32_t stereo_offset_q15)
    {
        // 1. Delay time: ~12 ms up to min(buffer_len - 4, ~700 ms) with perceptual squared curve
        if (delay_len_ > 16)
        {
            const uint32_t max_d = static_cast<uint32_t>(std::min<size_t>(delay_len_ - 4, (sample_rate_ * 70U) / 100U));
            const uint32_t min_d = static_cast<uint32_t>(std::min<size_t>(max_d - 1, std::max<size_t>(16U, (sample_rate_ * 12U) / 1000U)));
            const uint32_t t_sq = (static_cast<uint32_t>(time_u16) * time_u16) >> 16;
            const uint32_t curve = (static_cast<uint32_t>(time_u16) + t_sq) >> 1;
            uint32_t base_d = min_d + ((curve * (max_d - min_d)) >> 16);

            // Apply subtle stereo head offset (0..~3.5% of delay time) when stereo spread is active
            if (head_offset_q15_ != 0 && stereo_offset_q15 > 0)
            {
                const int32_t delta = static_cast<int32_t>((static_cast<int64_t>(base_d) * head_offset_q15_ * stereo_offset_q15) >> 30);
                const int32_t adjusted = static_cast<int32_t>(base_d) + delta;
                base_d = static_cast<uint32_t>(std::clamp<int32_t>(adjusted, static_cast<int32_t>(min_d), static_cast<int32_t>(max_d)));
            }
            target_delay_q16_ = base_d << 16;
            if (cur_delay_q16_ == 0)
            {
                cur_delay_q16_ = target_delay_q16_;
            }
        }
        else
        {
            target_delay_q16_ = 1U << 16;
            cur_delay_q16_ = target_delay_q16_;
        }

        // 2. Feedback: 0 .. ~0.95 in Q15 (allows lush self-oscillation capped by soft clipper)
        target_feedback_q15_ = static_cast<int32_t>((static_cast<uint32_t>(feedback_u16) * 31200U) >> 16);

        // 3. Wow & Flutter modulation depth (in Q16.16 samples, up to ~44 samples)
        const uint32_t wf_sq = (static_cast<uint32_t>(wow_flutter_u16) * wow_flutter_u16) >> 16;
        target_wow_depth_q16_ = wf_sq * 44U;

        // 4. Tape Tone LPF coefficient (Q15: ~0.06 dark dub .. ~0.95 bright tape)
        const uint32_t tone_sq = (static_cast<uint32_t>(tone_u16) * tone_u16) >> 16;
        lpf_coeff_q15_ = 2000 + static_cast<int32_t>((tone_sq * 29200U) >> 16);

        // 5. Crush: map full knob sweep onto the 50..100% sweet spot (0 = clean bypass)
        if (crush_u16 == 0)
        {
            target_crush_mix_q15_ = 0;
            bit_step_ = 1;
            bit_mask_ = -1;
            crush_hold_len_ = 1;
        }
        else
        {
            const uint32_t eff_u16 = 32768U + (static_cast<uint32_t>(crush_u16) >> 1);
            target_crush_mix_q15_ = static_cast<int32_t>(std::min<uint32_t>(static_cast<uint32_t>(kQ15Max), crush_u16));
            const uint32_t shift_amt = (eff_u16 * 12U) >> 16; // 6..11 bits
            bit_step_ = 1 << shift_amt;
            bit_mask_ = ~(bit_step_ - 1);
            crush_hold_len_ = 1U + ((eff_u16 * 5U) >> 16); // 3..5x hold
        }
    }

    inline int32_t LastDelayed() const { return last_delayed_; }

#if defined(CITADEL_SYNTH_FASTCODE)
    __attribute__((section(".fastcode.tape_delay"))) __attribute__((noinline))
#endif
    int32_t Process(int32_t input, int32_t cross_fb_in, int32_t cross_mix_q15)
    {
        if (!buffer_ || delay_len_ < 16)
        {
            last_delayed_ = 0;
            return input;
        }

        // Smooth parameter slews (unsigned-safe for 48kHz/96kHz delay lengths, zero zipper crackle)
        if (target_delay_q16_ > cur_delay_q16_)
        {
            cur_delay_q16_ += std::max<uint32_t>(1U, (target_delay_q16_ - cur_delay_q16_) >> 9);
        }
        else if (target_delay_q16_ < cur_delay_q16_)
        {
            cur_delay_q16_ -= std::max<uint32_t>(1U, (cur_delay_q16_ - target_delay_q16_) >> 9);
        }

        if (target_wow_depth_q16_ > cur_wow_depth_q16_)
        {
            cur_wow_depth_q16_ += std::max<uint32_t>(1U, (target_wow_depth_q16_ - cur_wow_depth_q16_) >> 7);
        }
        else if (target_wow_depth_q16_ < cur_wow_depth_q16_)
        {
            cur_wow_depth_q16_ -= std::max<uint32_t>(1U, (cur_wow_depth_q16_ - target_wow_depth_q16_) >> 7);
        }

        cur_feedback_q15_ += (target_feedback_q15_ - cur_feedback_q15_) >> 7;
        cur_crush_mix_q15_ += (target_crush_mix_q15_ - cur_crush_mix_q15_) >> 7;

        // Dual triangle LFOs (wow + flutter) in [-32768, 32767]
        wow_phase_ += wow_inc_;
        flutter_phase_ += flutter_inc_;

        const int32_t w_tri = TriangleQ15(wow_phase_);
        const int32_t f_tri = TriangleQ15(flutter_phase_);
        // 75% wow + 25% flutter
        const int32_t mod_q15 = ((w_tri * 3) >> 2) + (f_tri >> 2);
        const int64_t mod_offset_q16 = (static_cast<int64_t>(mod_q15) * static_cast<int64_t>(cur_wow_depth_q16_)) >> 15;

        int64_t read_delay_q16 = static_cast<int64_t>(cur_delay_q16_) + mod_offset_q16;
        const int64_t min_q16 = 2LL << 16;
        const int64_t max_q16 = static_cast<int64_t>(delay_len_ - 3) << 16;
        if (read_delay_q16 < min_q16)
        {
            read_delay_q16 = min_q16;
        }
        else if (read_delay_q16 > max_q16)
        {
            read_delay_q16 = max_q16;
        }

        // Linear-interpolated fractional delay read (zero modulo/division)
        const int32_t int_d = static_cast<int32_t>(read_delay_q16 >> 16);
        int32_t r0 = static_cast<int32_t>(write_pos_) - int_d;
        if (r0 < 0)
        {
            r0 += static_cast<int32_t>(delay_len_);
        }
        int32_t r1 = r0 - 1;
        if (r1 < 0)
        {
            r1 += static_cast<int32_t>(delay_len_);
        }

        const int32_t frac_q15 = static_cast<int32_t>(read_delay_q16 & 0xFFFF) >> 1;
        const int32_t s0 = buffer_[r0];
        const int32_t s1 = buffer_[r1];
        int32_t delayed = s0 + (((s1 - s0) * frac_q15) >> 15);

        // Audible unity-gain Crush (light S&H + rounded bit reduction) on delayed tap
        if (cur_crush_mix_q15_ > 16)
        {
            if (crush_hold_cnt_ == 0)
            {
                held_crush_ = delayed;
                crush_hold_cnt_ = crush_hold_len_;
            }
            --crush_hold_cnt_;
            const int32_t quant = (held_crush_ + (bit_step_ >> 1)) & bit_mask_;
            delayed = MulQ15(quant, cur_crush_mix_q15_) + MulQ15(delayed, kQ15Max - cur_crush_mix_q15_);
        }

        // Feedback routing: blend self-tap and other channel's tap BEFORE feedback scaling
        const int32_t self_mix_q15 = kQ15Max - cross_mix_q15;
        const int32_t fb_src = MulQ15(delayed, self_mix_q15) + MulQ15(cross_fb_in, cross_mix_q15);
        const int32_t fb_scaled = MulQ15(fb_src, cur_feedback_q15_);

        // 1-pole tape tone LPF + unity-gain soft-clip + DC blocker in feedback loop
        lpf_state_ += MulQ15(fb_scaled - lpf_state_, lpf_coeff_q15_);
        const int32_t fb_clean = fb_dc_.Process(SoftClipUnityQ15(lpf_state_));

        // Write input + feedback into delay buffer
        const int32_t write_val = SoftClipUnityQ15(input + fb_clean);
        buffer_[write_pos_] = ClampQ15(write_val);

        ++write_pos_;
        if (write_pos_ >= delay_len_)
        {
            write_pos_ = 0;
        }

        last_delayed_ = delayed;
        return out_dc_.Process(delayed);
    }

private:
    static inline int32_t TriangleQ15(uint32_t phase)
    {
        // Map 32-bit phase to [-32768, 32767] triangle wave
        const uint32_t top = phase >> 16; // 0..65535
        return top < 32768U
            ? static_cast<int32_t>(top << 1) - 32768
            : 32767 - static_cast<int32_t>((top - 32768U) << 1);
    }

    uint32_t sample_rate_ = 44100;
    int16_t *buffer_ = nullptr;
    size_t delay_len_ = 0;
    size_t write_pos_ = 0;

    uint32_t target_delay_q16_ = 12000U << 16;
    uint32_t cur_delay_q16_ = 0;
    uint32_t wow_phase_ = 0;
    uint32_t flutter_phase_ = 0;
    uint32_t wow_inc_ = 53500U;
    uint32_t flutter_inc_ = 554500U;
    uint32_t target_wow_depth_q16_ = 0;
    uint32_t cur_wow_depth_q16_ = 0;
    uint32_t lfo_seed_ = 0;
    int32_t head_offset_q15_ = 0;

    int32_t target_feedback_q15_ = 18000;
    int32_t cur_feedback_q15_ = 18000;
    int32_t lpf_coeff_q15_ = 16000;
    int32_t lpf_state_ = 0;

    int32_t target_crush_mix_q15_ = 4000;
    int32_t cur_crush_mix_q15_ = 4000;
    int32_t bit_step_ = 1;
    int32_t bit_mask_ = -1;
    uint32_t crush_hold_len_ = 1;
    uint32_t crush_hold_cnt_ = 0;
    int32_t held_crush_ = 0;

    DcBlockerQ15 fb_dc_;
    DcBlockerQ15 out_dc_;
    int32_t last_delayed_ = 0;
};

/**
 * @brief Portable fixed-point Stereo Tape Delay with Wow & Flutter, Crush, and Ping-Pong Spread.
 * Uses only the caller-provided work_buffer (split L/R) on RP2040/RP2350 so it runs comfortably
 * in series with DarkReverbEffect.
 */
class TapeDelayEffect : public Effect
{
public:
    static constexpr size_t kDesktopFallbackSamples = 65536;

    const EffectTraits &GetTraits() const override
    {
        static constexpr EffectTraits kTraits{
            .name = "Tape Delay",
            .category = "Delay / Tape",
            .supports_mono = true,
            .supports_stereo = true,
            .base_params = {{{"Time", 28000}, {"Feedback", 36000}, {"Mix", 32768}}},
            .deep_param_count = 4,
            .deep_params = {{{"Wow/Flut", 20000}, {"Tape Tone", 36000}, {"Spread", 32768}, {"Crush", 8000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) override
    {
        int16_t *buf = work_buffer;
        size_t total = buffer_samples;
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
        if (!buf || total < 2048)
        {
            owned_buffer_.assign(kDesktopFallbackSamples, 0);
            buf = owned_buffer_.data();
            total = owned_buffer_.size();
        }
#endif
        const size_t half = total / 2;
        ch_l_.Init(sample_rate, buf, half, 0, 0);
        // Right channel has offset LFO seed and +3.5% head offset for natural stereo width
        ch_r_.Init(sample_rate, buf ? (buf + half) : nullptr, total - half, 0x55555555U, 1150);
        deep_params_ = {20000, 36000, 32768, 8000};
    }

    void InitStereo(uint32_t sample_rate, int16_t *buf_l, size_t len_l, int16_t *buf_r, size_t len_r)
    {
        ch_l_.Init(sample_rate, buf_l, len_l, 0, 0);
        ch_r_.Init(sample_rate, buf_r, len_r, 0x55555555U, 1150);
        deep_params_ = {20000, 36000, 32768, 8000};
    }

    void Reset() override
    {
        ch_l_.Reset();
        ch_r_.Reset();
        cur_dry_wet_q15_ = target_dry_wet_q15_;
        cur_cross_mix_q15_ = target_cross_mix_q15_;
        cur_ping_pong_q15_ = target_ping_pong_q15_;
    }

    void Update(const EffectControls &c) override
    {
        target_dry_wet_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.param_c) * c.dry_wet) >> 17);
        const uint16_t spread_u16 = deep_params_[2];
        // 0..50%: stereo head offset grows 0 -> 100% (wide stereo)
        // 50..100%: ping-pong cross-feedback grows 0 -> 100%
        const int32_t stereo_offset_q15 = spread_u16 < 32768 ? static_cast<int32_t>(spread_u16) : kQ15Max;
        target_ping_pong_q15_ = spread_u16 > 32768 ? static_cast<int32_t>(spread_u16 - 32768U) : 0;
        target_cross_mix_q15_ = target_ping_pong_q15_;

        ch_l_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[3], stereo_offset_q15);
        ch_r_.Update(c.param_a, c.param_b, deep_params_[0], deep_params_[1], deep_params_[3], stereo_offset_q15);
    }

    int32_t ProcessMono(int32_t input) override
    {
        cur_dry_wet_q15_ += (target_dry_wet_q15_ - cur_dry_wet_q15_) >> 7;
        const int32_t wet = ch_l_.Process(input, 0, 0);
        const int32_t dry = kQ15Max - cur_dry_wet_q15_;
        return ClampQ15(MulQ15(wet, cur_dry_wet_q15_) + MulQ15(input, dry));
    }

#if defined(CITADEL_SYNTH_FASTCODE)
    __attribute__((section(".fastcode.tape_delay"))) __attribute__((noinline))
#endif
    void ProcessStereo(int32_t &left, int32_t &right) override
    {
        cur_dry_wet_q15_ += (target_dry_wet_q15_ - cur_dry_wet_q15_) >> 7;
        cur_cross_mix_q15_ += (target_cross_mix_q15_ - cur_cross_mix_q15_) >> 7;
        cur_ping_pong_q15_ += (target_ping_pong_q15_ - cur_ping_pong_q15_) >> 7;

        const int32_t tap_l = ch_l_.LastDelayed();
        const int32_t tap_r = ch_r_.LastDelayed();

        // Morph from stereo input to mono-summed left-fed ping-pong as Spread passes 50%
        int32_t in_l = left;
        int32_t in_r = right;
        if (cur_ping_pong_q15_ > 0)
        {
            const int32_t mono_sum = (left + right) >> 1;
            const int32_t inv_pp = kQ15Max - cur_ping_pong_q15_;
            in_l = MulQ15(left, inv_pp) + MulQ15(mono_sum, cur_ping_pong_q15_);
            in_r = MulQ15(right, inv_pp);
        }

        const int32_t wet_l = ch_l_.Process(in_l, tap_r, cur_cross_mix_q15_);
        const int32_t wet_r = ch_r_.Process(in_r, tap_l, cur_cross_mix_q15_);

        const int32_t dry = kQ15Max - cur_dry_wet_q15_;
        left = ClampQ15(MulQ15(wet_l, cur_dry_wet_q15_) + MulQ15(left, dry));
        right = ClampQ15(MulQ15(wet_r, cur_dry_wet_q15_) + MulQ15(right, dry));
    }

private:
    TapeDelayChannel ch_l_;
    TapeDelayChannel ch_r_;
    int32_t target_dry_wet_q15_ = 16384;
    int32_t cur_dry_wet_q15_ = 16384;
    int32_t target_cross_mix_q15_ = 0;
    int32_t cur_cross_mix_q15_ = 0;
    int32_t target_ping_pong_q15_ = 0;
    int32_t cur_ping_pong_q15_ = 0;
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
    std::vector<int16_t> owned_buffer_;
#endif
};

} // namespace bunker_dsp
