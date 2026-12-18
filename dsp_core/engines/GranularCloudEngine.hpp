// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include "../SynthEngine.hpp"

namespace bunker_dsp
{

/**
 * @brief Zero-buffer Synthesized Granular Cloud engine (12 concurrent grains, 8 deep params).
 *
 * Features:
 * - Forward Hann & Reverse-Swell (x^3 + upward pitch/FM bloom) grain shapes
 * - Per-grain 1-pole LPF (Tone Tilt + Spray variation) and lifetime pitch drift/vibrato
 * - Constant or Random grain count cap (2..12 grains)
 * - 6 Source Modes (Glass Chime, Bowed String, Vocal Choir w/ oo->aa sweep, Glitch Dust, Swarm Saw, Alien Pluck)
 * - 5 Pitch Spread modes & click-free Shimmer Accent on Trigger()
 * 100% Q15/Q32 fixed-point, zero audio buffer RAM, zero heap allocation.
 */
class GranularCloudEngine : public SynthEngine
{
public:
    static constexpr size_t kMaxGrains = 12;
    static constexpr size_t kSourceCount = 9;
    static constexpr size_t kSpreadCount = 5;

    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "Granular Cloud",
            .category = "Granular / Cloud",
            .base_params = {{{"Pitch", 24000}, {"Density", 36000}, {"Env/Decay", 58000}}},
            .deep_param_count = 8,
            .deep_params = {{
                {"Source Mode", 0},
                {"Pitch Spread", 18000},
                {"Grain Size", 34000},
                {"Spray/Drift", 24000},
                {"Direction", 32768},
                {"Grain Count", 0},
                {"Tone Tilt", 46000},
                {"Drift / Vib", 18000},
            }},
        };
        return kTraits;
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *out, size_t out_len) const override
    {
        if (index == 0)
        {
            static constexpr std::array<const char *, kSourceCount> kSources = {
                "Glass Chime",
                "Waterphone",
                "Vocal Choir",
                "Glitch Dust",
                "Tri Swarm",
                "Tape Organ",
                "Glass Harp",
                "Ghost Whistle",
                "Alien Pluck",
            };
            const size_t s = std::min<size_t>(kSourceCount - 1, (static_cast<uint32_t>(value_u16) * kSourceCount) >> 16);
            std::snprintf(out, out_len, "%s", kSources[s]);
            return true;
        }
        if (index == 1)
        {
            static constexpr std::array<const char *, kSpreadCount> kSpreads = {
                "Unison Detune",
                "Octave Shimmer",
                "Fifths Cloud",
                "Sub & Fifth",
                "Chaos Scatter",
            };
            const size_t p = std::min<size_t>(kSpreadCount - 1, (static_cast<uint32_t>(value_u16) * kSpreadCount) >> 16);
            std::snprintf(out, out_len, "%s", kSpreads[p]);
            return true;
        }
        if (index == 4) // Direction: CCW = Rev 2x, 50% = Forward 1x, CW = Fwd 2x
        {
            if (value_u16 < 30146U) // < 46%
            {
                const uint32_t t = 30146U - value_u16; // 0..30146
                const uint32_t spd_pct = 100U + ((t * 100U) / 30146U);
                std::snprintf(out, out_len, "Rev %u.%02ux", static_cast<unsigned>(spd_pct / 100U), static_cast<unsigned>(spd_pct % 100U));
            }
            else if (value_u16 <= 35389U) // 46..54%
            {
                std::snprintf(out, out_len, "Normal 1.0x");
            }
            else
            {
                const uint32_t t = value_u16 - 35389U; // 0..30146
                const uint32_t spd_pct = 100U + ((t * 100U) / 30146U);
                std::snprintf(out, out_len, "Fwd %u.%02ux", static_cast<unsigned>(spd_pct / 100U), static_cast<unsigned>(spd_pct % 100U));
            }
            return true;
        }
        if (index == 5) // Grain Count: CCW = Const 12, 50% = 0 grains, CW = Rand 1..12
        {
            if (value_u16 < 32768U)
            {
                const uint32_t n = 12U - ((static_cast<uint32_t>(value_u16) * 12U) >> 15);
                std::snprintf(out, out_len, n == 0 ? "0 Grains" : "Const %u", static_cast<unsigned>(n));
            }
            else
            {
                const uint32_t n = ((static_cast<uint32_t>(value_u16 - 32768U) * 12U) >> 15);
                std::snprintf(out, out_len, n == 0 ? "0 Grains" : "Rand 1..%u", static_cast<unsigned>(n));
            }
            return true;
        }
        return false;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {0, 18000, 34000, 24000, 32768, 0, 46000, 18000};
        vib_base_inc_ = static_cast<uint32_t>((1ULL << 32) / (sample_rate_ > 0 ? sample_rate_ : 44100));
        Reset();
    }

    void Reset() override
    {
        for (auto &g : grains_)
        {
            g = Grain{};
        }
        spawn_timer_ = 0;
        shimmer_accent_ = 0;
        cloud_env_q15_ = 0;
        lp_state_ = 0;
        rng_ = 0x7F4A7C15U;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        cloud_env_q15_ = kQ15Max;
        // Click-free Shimmer Accent: flags the next 2 spawned grains to bloom +1 oct/+5th without piling up
        shimmer_accent_ = 2;
    }

    void Update(const SynthControls &c) override
    {
        base_inc_ = ResolvePhaseIncQ32(c, sample_rate_);
        // Cap Density at 95% (31129) so ultra-dense clouds stay clean across all sources
        density_q15_ = static_cast<int32_t>((static_cast<uint32_t>(c.timbre) * 31129U) >> 16);
        env_q15_ = static_cast<int32_t>(c.env >> 1);
        gate_ = c.gate;

        source_mode_ = static_cast<uint8_t>(std::min<uint32_t>(
            kSourceCount - 1, (static_cast<uint32_t>(deep_params_[0]) * kSourceCount) >> 16));
        spread_mode_ = static_cast<uint8_t>(std::min<uint32_t>(
            kSpreadCount - 1, (static_cast<uint32_t>(deep_params_[1]) * kSpreadCount) >> 16));
        grain_size_q15_ = static_cast<int32_t>(deep_params_[2] >> 1);
        spray_q15_ = static_cast<int32_t>(deep_params_[3] >> 1);

        // Direction: CCW = Rev 2x, 44..50% = smooth Rev->Fwd blend, 50% = Normal 1x, CW = Fwd 2x
        const uint16_t dir_raw = deep_params_[4];
        if (dir_raw < 28835U) // 0..44%: 100% Reverse, 2.0x -> 1.0x
        {
            rev_prob_q15_ = kQ15Max;
            const uint32_t t = 28835U - dir_raw;
            dir_speed_q10_ = 1024U + static_cast<uint32_t>((static_cast<uint64_t>(t) * 1024ULL) / 28835ULL);
        }
        else if (dir_raw < 32768U) // 44..50%: smooth probability crossfade from Reverse 1x to Normal 1x
        {
            rev_prob_q15_ = static_cast<int32_t>((static_cast<uint64_t>(32768U - dir_raw) * kQ15Max) / 3933ULL);
            dir_speed_q10_ = 1024U;
        }
        else if (dir_raw <= 35389U) // 50..54%: Normal 1.0x Forward
        {
            rev_prob_q15_ = 0;
            dir_speed_q10_ = 1024U;
        }
        else // 54..100%: Forward 1.0x -> 2.0x
        {
            rev_prob_q15_ = 0;
            const uint32_t t = dir_raw - 35389U;
            dir_speed_q10_ = 1024U + static_cast<uint32_t>((static_cast<uint64_t>(t) * 1024ULL) / 30146ULL);
        }

        // Grain Count: CCW = Const 12, 50% = 0 grains, CW = Rand 1..12
        const uint16_t gc_raw = deep_params_[5];
        if (gc_raw < 32768U)
        {
            random_count_mode_ = false;
            grain_cap_ = static_cast<uint8_t>(12U - ((static_cast<uint32_t>(gc_raw) * 12U) >> 15));
        }
        else
        {
            random_count_mode_ = true;
            grain_cap_ = static_cast<uint8_t>((static_cast<uint32_t>(gc_raw - 32768U) * 12U) >> 15);
        }

        tone_tilt_q15_ = static_cast<int32_t>(deep_params_[6] >> 1);
        drift_vib_q15_ = static_cast<int32_t>(deep_params_[7] >> 1);

        const uint32_t sr = sample_rate_ > 0 ? sample_rate_ : 44100;

        // Grain duration: 4..12 ms up to ~340 ms (scaled by Direction speed)
        const int32_t size_sq = MulQ15(grain_size_q15_, grain_size_q15_);
        const uint32_t min_ms = (source_mode_ == 3) ? 4U : 12U;
        const uint32_t dur_ms = min_ms + ((static_cast<uint32_t>(size_sq) * 320U) >> 15);
        const uint32_t dur_samples = std::max<uint32_t>(64U, (sr * dur_ms) / 1000U);
        base_env_inc_ = static_cast<uint32_t>(((0xFFFFFFFFULL / dur_samples) * dir_speed_q10_) >> 10);

        // Spawn interval safely clamped above min_interval (prevents uint32_t underflow at Grain Size = 0!)
        const uint32_t min_interval = std::max<uint32_t>(72U, sr / 160U);
        const uint32_t max_interval = std::max<uint32_t>(min_interval + 32U, dur_samples / 2U);
        spawn_interval_ = max_interval - (((max_interval - min_interval) * static_cast<uint32_t>(density_q15_)) >> 15);
        if (spawn_interval_ < 48U) spawn_interval_ = 48U;
        if (spawn_timer_ > max_interval) spawn_timer_ = max_interval;

        const int32_t dec_norm = static_cast<int32_t>(c.env >> 1);
        cloud_decay_q15_ = 32752 + MulQ15(dec_norm, 15);
    }

#if defined(CITADEL_SYNTH_FASTCODE)
    __attribute__((section(".fastcode.granular"))) __attribute__((noinline))
#endif
    int32_t Process() override
    {
        if (gate_)
        {
            cloud_env_q15_ = kQ15Max;
        }
        else
        {
            cloud_env_q15_ = MulQ15(cloud_env_q15_, cloud_decay_q15_);
        }

        if (cloud_env_q15_ > 512)
        {
            if (spawn_timer_ == 0)
            {
                SpawnGrain();
                const uint32_t jitter = (NextRandU16() * static_cast<uint32_t>(spray_q15_)) >> 15;
                const uint32_t offset = (spawn_interval_ * jitter) >> 16;
                spawn_timer_ = (spawn_interval_ >> 1) + offset;
            }
            else
            {
                --spawn_timer_;
            }
        }

        int32_t sum = 0;
        for (size_t i = 0; i < kMaxGrains; ++i)
        {
            Grain &g = grains_[i];
            if (!g.active) continue;

            const uint32_t prev_env = g.env_phase;
            g.env_phase += g.env_inc;
            if (g.env_phase < prev_env)
            {
                g.active = false;
                continue;
            }

            // Grain window: Forward Hann OR Reverse-Swell (x^2 rise + crisp 5% snap-off, matched RMS)
            int32_t win_q15 = 0;
            const int32_t env_norm = static_cast<int32_t>(g.env_phase >> 17); // 0..32767
            if (g.reverse)
            {
                if (env_norm < 31129) // 0..95%: matched-RMS swell (0.5*(t + t^2) matches Forward Hann volume)
                {
                    const int32_t t = std::min<int32_t>(kQ15Max, (env_norm * 34492) >> 15);
                    win_q15 = (t + MulQ15(t, t)) >> 1;
                }
                else // 95..100%: smooth snap-off
                {
                    win_q15 = std::min<int32_t>(kQ15Max, (kQ15Max - env_norm) * 20);
                }
            }
            else
            {
                const int32_t cos_val = SinLutQ15(g.env_phase + 0x40000000U);
                win_q15 = (32767 - cos_val) >> 1;
            }

            // Per-grain lifetime vibrato / drift (cheap 32-bit triangle LFO for Cortex-M0+)
            g.vib_phase += g.vib_inc;
            const int32_t vib_tri = (g.vib_phase < 0x80000000U)
                                        ? (static_cast<int32_t>(g.vib_phase >> 16) - 16384)
                                        : (16384 - static_cast<int32_t>((g.vib_phase - 0x80000000U) >> 16));
            const int32_t vib_mod = MulQ15(vib_tri << 1, g.vib_depth);
            const int32_t rev_pitch_bloom = g.reverse ? MulQ15(win_q15, 2200) : 0;
            const int32_t inc_q16 = static_cast<int32_t>(g.osc_inc >> 16);
            const uint32_t cur_osc_inc = static_cast<uint32_t>(std::max<int32_t>(
                1, static_cast<int32_t>(g.osc_inc) + inc_q16 * (vib_mod + rev_pitch_bloom)));

            int32_t sample = 0;
            switch (g.mode)
            {
            case 0: // Glass Chime (FM bell, blooms gently on Reverse without Nyquist squelch)
            {
                g.mod_phase += g.mod_inc;
                const int32_t fm_idx = g.reverse ? (g.mod_index + MulQ15(win_q15, 2200)) : g.mod_index;
                const int32_t mod = MulQ15(SinLutQ15(g.mod_phase), fm_idx);
                g.osc_phase += cur_osc_inc + static_cast<uint32_t>(static_cast<int32_t>(cur_osc_inc >> 14) * mod);
                sample = SinLutQ15(g.osc_phase);
                break;
            }
            case 1: // Waterphone (irrational ~1.414x FM bowed-metal/ice shimmer)
            {
                const uint32_t wp_inc = cur_osc_inc + ((cur_osc_inc >> 10) * 424U); // ~1.414x
                g.mod_phase += wp_inc;
                const int32_t bloom = 1200 + MulQ15(win_q15, 1600);
                const int32_t fm = MulQ15(SinLutQ15(g.mod_phase), bloom);
                g.osc_phase += cur_osc_inc + static_cast<uint32_t>(static_cast<int32_t>(cur_osc_inc >> 14) * fm);
                sample = SinLutQ15(g.osc_phase);
                break;
            }
            case 2: // Vocal Choir (oo -> aa sweeping formant grain)
            {
                g.osc_phase += cur_osc_inc;
                const uint32_t form_sweep = g.mod_inc + ((g.mod_inc >> 16) * static_cast<uint32_t>(env_norm));
                g.mod_phase += form_sweep;
                const int32_t fund = SinLutQ15(g.osc_phase);
                const int32_t form = SinLutQ15(g.mod_phase);
                sample = MulQ15(form, 16384 + (fund >> 1)) + (fund >> 1);
                break;
            }
            case 3: // Glitch Dust (micro-FM click + bit-step)
            {
                g.mod_phase += g.mod_inc;
                const int32_t fm = MulQ15(SinLutQ15(g.mod_phase), g.mod_index << 1);
                g.osc_phase += cur_osc_inc + static_cast<uint32_t>((static_cast<int32_t>(cur_osc_inc >> 15) * fm) << 3);
                const int32_t raw = SinLutQ15(g.osc_phase);
                sample = (raw & ~2047);
                break;
            }
            case 4: // Tri Swarm (detuned dual triangle — thick warm pad with zero aliasing)
            {
                g.osc_phase += cur_osc_inc;
                g.mod_phase += g.mod_inc;
                auto triQ15 = [](uint32_t ph) -> int32_t {
                    const uint32_t p = ph >> 16;
                    return (p < 32768U) ? (static_cast<int32_t>(p << 1) - 32768) : (98303 - static_cast<int32_t>(p << 1));
                };
                sample = (triQ15(g.osc_phase) + triQ15(g.mod_phase)) >> 1;
                break;
            }
            case 5: // Tape Organ (1-LUT fundamental + Chebyshev 3rd harmonic for low CPU)
            {
                g.osc_phase += cur_osc_inc;
                const int32_t h1 = SinLutQ15(g.osc_phase);
                const int32_t h1_sq = MulQ15(h1, h1);
                const int32_t h1_cu = MulQ15(h1_sq, h1);
                const int32_t h3 = (h1 * 3) - (h1_cu << 2);
                sample = MulQ15(h1, 22000) + (h3 >> 2);
                break;
            }
            case 6: // Glass Harp (crystal wine-glass 2.76x mode + slow beating detune)
            {
                g.osc_phase += cur_osc_inc;
                const uint32_t crystal_inc = (cur_osc_inc << 1) + ((cur_osc_inc >> 10) * 778U) + 120000U; // ~2.76x + beat
                g.mod_phase += crystal_inc;
                const int32_t fund = SinLutQ15(g.osc_phase);
                const int32_t mode2 = SinLutQ15(g.mod_phase);
                sample = MulQ15(fund, 24000) + MulQ15(mode2, 7000);
                break;
            }
            case 7: // Ghost Whistle (hollow theremin w/ mournful quarter-tone sag)
            {
                const uint32_t sag = (cur_osc_inc >> 15) * static_cast<uint32_t>(env_norm >> 4);
                g.osc_phase += (cur_osc_inc > sag + 1U) ? (cur_osc_inc - sag) : 1U;
                const int32_t h1 = SinLutQ15(g.osc_phase);
                const int32_t h3 = SinLutQ15(g.osc_phase * 3U);
                sample = MulQ15(h1, 27000) + (h3 >> 3);
                break;
            }
            case 8: // Alien Pluck (downward on Forward, upward on Reverse!)
            default:
            {
                const int32_t sweep_env = g.reverse ? env_norm : (kQ15Max - env_norm);
                const uint32_t sweep_inc = cur_osc_inc + ((cur_osc_inc >> 15) * static_cast<uint32_t>(sweep_env));
                g.osc_phase += sweep_inc;
                g.mod_phase += g.mod_inc;
                sample = SinLutQ15(g.osc_phase + (static_cast<uint32_t>(SinLutQ15(g.mod_phase)) << 14));
                break;
            }
            }

            // Per-grain 1-pole LPF (Tone Tilt + Spray brightness variation)
            g.lp_state += MulQ15(sample - g.lp_state, g.lp_coeff);
            const int32_t env_sample = MulQ15(MulQ15(g.lp_state, win_q15), g.amp_q15);
            sum += env_sample;
        }

        // Headroom scaling for 12 dense overlapping grains + DC block BEFORE soft-clipping
        // so DC from harmonic ring/formant grains never pushes into asymmetric clipping.
        const int32_t scaled = (sum * 3600) >> 15;
        lp_state_ = lp_state_ + MulQ15(scaled - lp_state_, 26000);
        const int32_t out = out_dc_.Process(MulQ15(lp_state_, cloud_env_q15_));
        return SoftClipQ15(out);
    }

private:
    struct Grain
    {
        bool active = false;
        bool reverse = false;
        uint8_t mode = 0;
        uint32_t env_phase = 0;
        uint32_t env_inc = 0;
        uint32_t osc_phase = 0;
        uint32_t osc_inc = 0;
        uint32_t mod_phase = 0;
        uint32_t mod_inc = 0;
        uint32_t vib_phase = 0;
        uint32_t vib_inc = 0;
        int32_t vib_depth = 0;
        int32_t mod_index = 4000;
        int32_t amp_q15 = 24000;
        int32_t lp_state = 0;
        int32_t lp_coeff = 24000;
    };

    inline uint16_t NextRandU16()
    {
        rng_ = rng_ * 1664525U + 1013904223U;
        return static_cast<uint16_t>(rng_ >> 16);
    }

    void SpawnGrain()
    {
        if (grain_cap_ == 0) return;

        // Active grain cap: Constant (exact grain_cap_) or Random (1..grain_cap_)
        uint8_t cap = grain_cap_;
        if (random_count_mode_ && cap > 1U)
        {
            cap = static_cast<uint8_t>(1U + (NextRandU16() % cap));
        }

        // Count active & find free slot inside cap
        size_t active_cnt = 0;
        size_t free_slot = kMaxGrains;
        for (size_t i = 0; i < kMaxGrains; ++i)
        {
            if (grains_[i].active)
            {
                ++active_cnt;
            }
            else if (free_slot == kMaxGrains)
            {
                free_slot = i;
            }
        }

        if (active_cnt >= cap || free_slot >= kMaxGrains)
        {
            return; // never steal an active grain mid-window (prevents click/static at high density + size)
        }

        Grain &g = grains_[free_slot];
        g.active = true;
        g.mode = source_mode_;
        g.reverse = (rev_prob_q15_ > 0) && (static_cast<int32_t>(NextRandU16() >> 1) < rev_prob_q15_);
        g.env_phase = 0;
        g.osc_phase = static_cast<uint32_t>(NextRandU16()) << 16;
        g.mod_phase = static_cast<uint32_t>(NextRandU16()) << 16;
        g.vib_phase = static_cast<uint32_t>(NextRandU16()) << 16;
        g.lp_state = 0;

        // Per-grain vibrato / drift (no 64-bit divide on grain spawn)
        const uint32_t vib_hz = 3U + ((static_cast<uint32_t>(NextRandU16()) * 5U) >> 16);
        g.vib_inc = vib_base_inc_ * vib_hz;
        g.vib_depth = drift_vib_q15_ >> 2;

        // Per-grain filter tilt around Tone Tilt (clamped 0..32767 so lp_coeff can never go negative!)
        const int32_t tilt_jit = MulQ15((static_cast<int32_t>(NextRandU16() >> 1) - 16384), spray_q15_);
        const int32_t tilt = std::clamp<int32_t>(tone_tilt_q15_ + tilt_jit, 0, kQ15Max);
        g.lp_coeff = 2400 + ((tilt * 28000) >> 15);

        // Grain length variation from Spray
        const int32_t len_rnd = static_cast<int32_t>(NextRandU16()) - 32768;
        const int32_t len_mod = MulQ15(len_rnd >> 1, spray_q15_ >> 1);
        g.env_inc = static_cast<uint32_t>(std::max<int64_t>(
            10000LL, static_cast<int64_t>(base_env_inc_) + ((static_cast<int64_t>(base_env_inc_) * len_mod) >> 15)));

        // Harmonic pitch ratio selection in Q10 (1024 = 1.0x)
        uint32_t ratio_q10 = 1024U;
        const uint16_t r_sel = NextRandU16() & 3U;
        switch (spread_mode_)
        {
        case 0:
            ratio_q10 = 1024U;
            break;
        case 1:
        {
            static constexpr std::array<uint16_t, 4> kOct = {1024, 2048, 4096, 512};
            ratio_q10 = kOct[r_sel];
            break;
        }
        case 2:
        {
            static constexpr std::array<uint16_t, 4> kFifth = {1024, 1536, 2048, 3072};
            ratio_q10 = kFifth[r_sel];
            break;
        }
        case 3:
        {
            static constexpr std::array<uint16_t, 4> kSub = {512, 1024, 1536, 2048};
            ratio_q10 = kSub[r_sel];
            break;
        }
        case 4:
        default:
            ratio_q10 = 384U + ((static_cast<uint32_t>(NextRandU16()) * 2800U) >> 16);
            break;
        }

        // Click-free Shimmer Accent from Trigger(): boost next 2 grains +1 oct / +5th
        if (shimmer_accent_ > 0)
        {
            ratio_q10 = (shimmer_accent_ == 2) ? 2048U : 3072U;
            --shimmer_accent_;
        }

        // Spray detune jitter + Direction speed multiplier (1.0x..2.0x) clamped safely below Nyquist
        const int32_t detune_rnd = (static_cast<int32_t>(NextRandU16()) - 32768) >> 1;
        const int32_t detune_q15 = MulQ15(detune_rnd, (spray_q15_ >> 2) + 800);
        const uint64_t pitched = (((static_cast<uint64_t>(base_inc_) * ratio_q10) >> 10) * dir_speed_q10_) >> 10;
        const int64_t final_inc = static_cast<int64_t>(pitched) + ((static_cast<int64_t>(pitched) * detune_q15) >> 16);
        const int64_t max_nyq_inc = 0x55555555LL; // <= sr/3 prevents aliasing laser squelches
        g.osc_inc = static_cast<uint32_t>(std::clamp<int64_t>(final_inc, 1LL, max_nyq_inc));

        auto clampMod = [&](uint64_t m) -> uint32_t {
            return static_cast<uint32_t>(std::min<uint64_t>(m, 0x60000000ULL));
        };

        if (source_mode_ == 0)
        {
            g.mod_inc = clampMod(static_cast<uint64_t>(g.osc_inc) * (2U + (NextRandU16() & 1U)) + (g.osc_inc >> 1));
            g.mod_index = 4500 + (spray_q15_ >> 3);
        }
        else if (source_mode_ == 2)
        {
            g.mod_inc = clampMod(static_cast<uint64_t>(g.osc_inc) * (2U + ((static_cast<uint32_t>(NextRandU16()) * 3U) >> 16)));
            g.mod_index = 6000;
        }
        else if (source_mode_ == 3)
        {
            g.mod_inc = clampMod(static_cast<uint64_t>(g.osc_inc) * (4U + ((static_cast<uint32_t>(NextRandU16()) * 7U) >> 16)) + (g.osc_inc >> 2));
            g.mod_index = 9000 + (spray_q15_ >> 2);
        }
        else if (source_mode_ == 4)
        {
            g.mod_inc = clampMod(static_cast<uint64_t>(g.osc_inc) + (g.osc_inc >> 6) + (NextRandU16() & 1023U));
            g.mod_index = 0;
        }
        else
        {
            g.mod_inc = clampMod(static_cast<uint64_t>(g.osc_inc) * 2U);
            g.mod_index = 5000 + (spray_q15_ >> 3);
        }

        g.amp_q15 = 18000 + static_cast<int32_t>((static_cast<uint32_t>(NextRandU16()) * 10000U) >> 16);
    }

    uint32_t sample_rate_ = 44100;
    uint32_t base_inc_ = 0;
    uint32_t base_env_inc_ = 1000000U;
    uint32_t spawn_interval_ = 800U;
    uint32_t spawn_timer_ = 0;
    uint8_t shimmer_accent_ = 0;

    uint8_t source_mode_ = 0;
    uint8_t spread_mode_ = 1;
    uint8_t grain_cap_ = 12;
    bool random_count_mode_ = false;
    int32_t rev_prob_q15_ = 0;
    uint32_t dir_speed_q10_ = 1024;
    int32_t density_q15_ = 18000;
    int32_t env_q15_ = 19000;
    int32_t grain_size_q15_ = 17000;
    int32_t spray_q15_ = 12000;
    int32_t tone_tilt_q15_ = 23000;
    int32_t drift_vib_q15_ = 9000;
    bool gate_ = true;

    int32_t cloud_env_q15_ = 0;
    int32_t cloud_decay_q15_ = 32600;
    int32_t lp_state_ = 0;

    std::array<Grain, kMaxGrains> grains_{};
    uint32_t rng_ = 0x7F4A7C15U;
    uint32_t vib_base_inc_ = 97391U;
    DcBlockerQ15 out_dc_{};
};

} // namespace bunker_dsp
