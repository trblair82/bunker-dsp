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
 * @brief Portable Dark Reverb (4-stage input allpass diffuser + 4-channel Hadamard FDN).
 * Pure fixed-point Q15 / Q16.16 — zero heap allocations inside Process(), zero divisions in loop,
 * per-branch DcBlockerQ15 + strict < 0.96 loop ceiling for ear-safe, DC-proof dark tails.
 */
class DarkReverbEffect : public Effect
{
public:
    static constexpr size_t kAllpassCount = 4;
    static constexpr size_t kTankCount = 4;
    static constexpr size_t kDesktopFallbackSamples = 65536;

    const EffectTraits &GetTraits() const override
    {
        static constexpr EffectTraits kTraits{
            .name = "Dark Reverb",
            .category = "Reverb / Abyss",
            .supports_mono = true,
            .supports_stereo = true,
            .base_params = {{{"Size", 34000}, {"Decay", 42000}, {"Mix", 29500}}},
            .deep_param_count = 4,
            .deep_params = {{{"Damping", 44000}, {"Mod / Sag", 29500}, {"Tank Grit", 16000}, {"Lo-Cut", 16000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        int16_t *buf = work_buffer;
        size_t total = buffer_samples;
#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
        if (!buf || total < 16384)
        {
            owned_buffer_.assign(kDesktopFallbackSamples, 0);
            buf = owned_buffer_.data();
            total = owned_buffer_.size();
        }
#endif
        static constexpr std::array<size_t, kAllpassCount> kApLens = {113, 179, 257, 367};
        static constexpr std::array<size_t, kTankCount> kBaseTankLens = {1901, 2593, 3371, 4219};

        size_t needed = 0;
        for (size_t l : kApLens) needed += l;
        for (size_t l : kBaseTankLens) needed += l;

        if (buf && total >= needed)
        {
            size_t off = 0;
            for (size_t i = 0; i < kAllpassCount; ++i)
            {
                ap_buf_[i] = buf + off;
                ap_len_[i] = kApLens[i];
                off += ap_len_[i];
            }
            for (size_t i = 0; i < kTankCount; ++i)
            {
                tank_buf_[i] = buf + off;
                tank_cap_[i] = kBaseTankLens[i];
                off += tank_cap_[i];
            }
        }
        else
        {
            ap_buf_.fill(nullptr);
            ap_len_.fill(0);
            tank_buf_.fill(nullptr);
            tank_cap_.fill(0);
        }
        deep_params_ = {44000, 29500, 16000, 16000};
        Reset();
    }

    void Reset() override
    {
        for (size_t i = 0; i < kAllpassCount; ++i)
        {
            if (ap_buf_[i]) std::fill(ap_buf_[i], ap_buf_[i] + ap_len_[i], int16_t(0));
            ap_pos_[i] = 0;
        }
        for (size_t i = 0; i < kTankCount; ++i)
        {
            if (tank_buf_[i]) std::fill(tank_buf_[i], tank_buf_[i] + tank_cap_[i], int16_t(0));
            tank_write_[i] = 0;
            lpf_state_[i] = 0;
            hpf_state_[i] = 0;
            tank_dc_[i].Reset();
        }
        out_dc_l_.Reset();
        out_dc_r_.Reset();
        mod_phase_a_ = 0;
        mod_phase_b_ = 0x40000000U;
    }

    void Update(const EffectControls &c) override
    {
        dry_wet_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.param_c) * c.dry_wet) >> 17);

        // Size: 0.30x .. 0.96x of each tank capacity (leaves headroom for LFO modulation)
        target_size_q15_ = 9800 + static_cast<int32_t>((static_cast<uint32_t>(c.param_a) * 21600U) >> 16);

        // Decay: 0.15 .. 0.955 (strictly < 1.0 with unitary Hadamard matrix so it never howls)
        const uint32_t fb_sq = (static_cast<uint32_t>(c.param_b) * c.param_b) >> 16;
        const uint32_t shaped_fb = (c.param_b + fb_sq) >> 1;
        decay_q15_ = 4900 + static_cast<int32_t>((shaped_fb * 26400U) >> 16);

        // Damping (deep 0): higher value = darker (lower LPF coeff)
        const uint32_t inv_damp = 65535U - deep_params_[0];
        const uint32_t d_sq = (inv_damp * inv_damp) >> 16;
        lpf_g_q15_ = 1100 + static_cast<int32_t>((d_sq * 25000U) >> 16);

        // Mod / Sag (deep 1): 0..28 samples of slow tank modulation
        mod_depth_q16_ = static_cast<int32_t>((static_cast<uint32_t>(deep_params_[1]) * (28U << 16)) >> 16);

        // Tank Grit (deep 2): 0..0.45 gentle asymmetric saturation in tank
        grit_q15_ = static_cast<int32_t>((static_cast<uint32_t>(deep_params_[2]) * 14700U) >> 16);

        // Lo-Cut (deep 3): 0..0.12 gentle 1-pole HPF coeff inside tank
        hpf_g_q15_ = static_cast<int32_t>((static_cast<uint32_t>(deep_params_[3]) * 3800U) >> 16);
    }

    int32_t ProcessMono(int32_t input) override
    {
        int32_t l = input;
        int32_t r = input;
        ProcessStereo(l, r);
        return (l + r) >> 1;
    }

#if defined(PICO_RP2040) || defined(PICO_RP2350)
    __attribute__((section(".fastcode.dark_reverb"))) __attribute__((noinline))
#endif
    void ProcessStereo(int32_t &left, int32_t &right) override
    {
        if (!tank_buf_[0] || tank_cap_[0] < 64)
        {
            return;
        }

        // Smooth size_q15_ to prevent clicks when sweeping Size
        if (size_q15_ < target_size_q15_)
        {
            size_q15_ += std::max<int32_t>(1, (target_size_q15_ - size_q15_) >> 7);
        }
        else if (size_q15_ > target_size_q15_)
        {
            size_q15_ -= std::max<int32_t>(1, (size_q15_ - target_size_q15_) >> 7);
        }

        // Advance two slow out-of-phase triangle LFOs (~0.27 Hz & ~0.39 Hz)
        mod_phase_a_ += 26000U;
        mod_phase_b_ += 37500U;
        const int32_t mod_a_q15 = TriLfoQ15(mod_phase_a_);
        const int32_t mod_b_q15 = TriLfoQ15(mod_phase_b_);

        // 1. Pre-attenuated mono-summed input -> 4-stage allpass diffuser
        int32_t diff = (left + right) >> 2; // -6 dB headroom into tank
        constexpr int32_t kApGainQ15 = 18022; // ~0.55
        for (size_t i = 0; i < kAllpassCount; ++i)
        {
            const int32_t buf_out = ap_buf_[i][ap_pos_[i]];
            const int32_t v = ClampQ15(diff + MulQ15(buf_out, kApGainQ15));
            ap_buf_[i][ap_pos_[i]] = static_cast<int16_t>(v);
            diff = ClampQ15(buf_out - MulQ15(v, kApGainQ15));
            ap_pos_[i] = (ap_pos_[i] + 1 == ap_len_[i]) ? 0 : (ap_pos_[i] + 1);
        }

        // 2. Read 4 FDN delay lines (taps 0 & 2 modulated for non-metallic dark tails)
        std::array<int32_t, kTankCount> t{};
        const std::array<int32_t, kTankCount> mods = {
            MulQ15(mod_depth_q16_, mod_a_q15),
            0,
            MulQ15(mod_depth_q16_, mod_b_q15),
            0,
        };

        for (size_t i = 0; i < kTankCount; ++i)
        {
            const size_t cap = tank_cap_[i];
            const int32_t base_q16 = static_cast<int32_t>(((cap - 36) * static_cast<size_t>(size_q15_)) << 1);
            const int32_t pos_q16 = std::clamp<int32_t>(base_q16 + mods[i], 65536, static_cast<int32_t>((cap - 2) << 16));
            const size_t d_int = static_cast<size_t>(pos_q16 >> 16);
            const int32_t frac_q15 = static_cast<int32_t>((pos_q16 & 0xFFFF) >> 1);
            const size_t w = tank_write_[i];
            const size_t ra = (w >= d_int) ? (w - d_int) : (w + cap - d_int);
            const size_t rb = (ra == 0) ? (cap - 1) : (ra - 1);
            const int32_t sa = tank_buf_[i][ra];
            const int32_t sb = tank_buf_[i][rb];
            t[i] = sa + MulQ15(sb - sa, frac_q15);
        }

        // 3. Unitary 4x4 Hadamard feedback matrix (zero multiplies, exact norm = 1.0)
        const int32_t a = t[0] + t[1];
        const int32_t b = t[0] - t[1];
        const int32_t c = t[2] + t[3];
        const int32_t d = t[2] - t[3];
        std::array<int32_t, kTankCount> h = {
            (a + c) >> 1,
            (b + d) >> 1,
            (a - c) >> 1,
            (b - d) >> 1,
        };

        // Stereo side injection so L/R inputs stay wide inside the tank
        const int32_t side_in = (left - right) >> 3;
        const std::array<int32_t, kTankCount> inj = {
            diff + side_in,
            diff - side_in,
            -diff + side_in,
            -diff - side_in,
        };

        // 4. Per-branch Dark LPF + optional Lo-Cut + Grit + SoftClip + DcBlockerQ15
        for (size_t i = 0; i < kTankCount; ++i)
        {
            lpf_state_[i] = ClampQ15(lpf_state_[i] + MulQ15(lpf_g_q15_, h[i] - lpf_state_[i]));
            int32_t fb = lpf_state_[i];

            if (hpf_g_q15_ > 0)
            {
                hpf_state_[i] = ClampQ15(hpf_state_[i] + MulQ15(hpf_g_q15_, fb - hpf_state_[i]));
                fb = ClampQ15(fb - hpf_state_[i]);
            }

            if (grit_q15_ > 0)
            {
                const int32_t asym = MulQ15(fb, std::abs(fb));
                fb = ClampQ15(fb + MulQ15(asym, grit_q15_));
            }

            fb = SoftClipUnityQ15(MulQ15(fb, decay_q15_));
            fb = tank_dc_[i].Process(fb);

            tank_buf_[i][tank_write_[i]] = ClampQ15(inj[i] + fb);
            tank_write_[i] = (tank_write_[i] + 1 == tank_cap_[i]) ? 0 : (tank_write_[i] + 1);
        }

        // 5. Ear-safe stereo wet tap with output DC blocker
        const int32_t wet_l = out_dc_l_.Process(SoftClipUnityQ15((t[0] + t[2]) >> 1));
        const int32_t wet_r = out_dc_r_.Process(SoftClipUnityQ15((t[1] - t[3]) >> 1));

        const int32_t dry = kQ15Max - dry_wet_q15_;
        left = ClampQ15(MulQ15(wet_l, dry_wet_q15_) + MulQ15(left, dry));
        right = ClampQ15(MulQ15(wet_r, dry_wet_q15_) + MulQ15(right, dry));
    }

private:
    static inline int32_t TriLfoQ15(uint32_t phase)
    {
        const uint32_t top = phase >> 16; // 0..65535
        const int32_t tri = static_cast<int32_t>(top < 32768U ? (top << 1) : ((65535U - top) << 1));
        return tri - 32768; // -32768..+32767
    }

    uint32_t sample_rate_ = 44100;
    std::array<int16_t *, kAllpassCount> ap_buf_{};
    std::array<size_t, kAllpassCount> ap_len_{};
    std::array<size_t, kAllpassCount> ap_pos_{};

    std::array<int16_t *, kTankCount> tank_buf_{};
    std::array<size_t, kTankCount> tank_cap_{};
    std::array<size_t, kTankCount> tank_write_{};

    std::array<int32_t, kTankCount> lpf_state_{};
    std::array<int32_t, kTankCount> hpf_state_{};
    std::array<DcBlockerQ15, kTankCount> tank_dc_{};
    DcBlockerQ15 out_dc_l_{};
    DcBlockerQ15 out_dc_r_{};

    uint32_t mod_phase_a_ = 0;
    uint32_t mod_phase_b_ = 0x40000000U;

    int32_t dry_wet_q15_ = 14700;
    int32_t size_q15_ = 21000;
    int32_t target_size_q15_ = 21000;
    int32_t decay_q15_ = 22000;
    int32_t lpf_g_q15_ = 6000;
    int32_t mod_depth_q16_ = 12 << 16;
    int32_t grit_q15_ = 3600;
    int32_t hpf_g_q15_ = 900;

#if !defined(PICO_RP2040) && !defined(PICO_RP2350)
    std::vector<int16_t> owned_buffer_;
#endif
};

} // namespace citadel_dsp
