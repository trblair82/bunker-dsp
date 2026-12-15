// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include "../SynthEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief Supersaw & Eurorack Chord swarm engine (5 detuned/interval sawtooth voices + LP tone).
 */
class SupersawChordEngine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "Supersaw Chord",
            .category = "Poly / Swarm",
            .base_params = {{{"Pitch", 19000}, {"Detune", 24000}, {"Env/Decay", 28000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Chord Mode", 0}, {"Chord Mix", 32000}, {"Tone LP", 46000}, {"Drift", 16000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {0, 32000, 46000, 16000};
        Reset();
    }

    void Reset() override
    {
        for (size_t i = 0; i < 5; ++i)
        {
            phases_[i] = static_cast<uint32_t>(i * 0x33333333U);
        }
        lp_ = 0;
        drift_cnt_ = 0;
        out_dc_.Reset();
    }

    void Trigger() override {}

    void Update(const SynthControls &c) override
    {
        const uint32_t base_inc = ResolvePhaseIncQ32(c, sample_rate_);
        const uint32_t detune_q16 = 256U + ((static_cast<uint32_t>(c.timbre) * 3200U) >> 16);

        chord_mode_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[0]) * 6U) >> 16);
        if (chord_mode_ > 5) chord_mode_ = 5;
        chord_mix_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        tone_g_q15_ = 2500 + ((static_cast<int32_t>(deep_params_[2] >> 1) * 29000) >> 15);
        drift_amt_ = static_cast<uint32_t>(deep_params_[3] >> 10);

        // Chord pitch ratios in Q12 (4096 = 1.0x): 0=Unison, 1=5th, 2=Oct, 3=Minor, 4=Major, 5=Sus4
        static constexpr std::array<std::array<uint16_t, 5>, 6> kChords = {{
            {{4096, 4096, 4096, 4096, 4096}}, // Unison
            {{4096, 6137, 4096, 6137, 2048}}, // 5th + Sub
            {{4096, 8192, 2048, 4096, 8192}}, // Octaves
            {{4096, 4871, 6137, 8192, 4096}}, // Minor
            {{4096, 5161, 6137, 8192, 4096}}, // Major
            {{4096, 5471, 6137, 8192, 4096}}, // Sus4
        }};
        static constexpr std::array<int32_t, 5> kDetuneSigns = {0, -2, 2, -5, 5};

        for (size_t i = 0; i < 5; ++i)
        {
            uint64_t inc = (static_cast<uint64_t>(base_inc) * kChords[chord_mode_][i]) >> 12;
            const int64_t off = (static_cast<int64_t>(inc) * kDetuneSigns[i] * static_cast<int64_t>(detune_q16)) >> 18;
            incs_[i] = static_cast<uint32_t>(std::max<int64_t>(1, static_cast<int64_t>(inc) + off));
        }
    }

    int32_t Process() override
    {
        ++drift_cnt_;
        int32_t root_sum = 0;
        int32_t chord_sum = 0;
        for (size_t i = 0; i < 5; ++i)
        {
            const uint32_t jit = (drift_amt_ > 0 && ((drift_cnt_ + i * 17U) & 255U) == 0) ? drift_amt_ : 0;
            phases_[i] += incs_[i] + jit;
            const int32_t saw = static_cast<int32_t>(phases_[i] >> 17) - 16384; // -16384..16383
            if (i == 0) root_sum += saw;
            else chord_sum += saw;
        }
        const int32_t ch_avg = chord_sum >> 2;
        const int32_t mix = root_sum + MulQ15(ch_avg - root_sum, chord_mix_q15_);
        lp_ += MulQ15(mix - lp_, tone_g_q15_);
        return out_dc_.Process(ClampQ15((lp_ * 42000) >> 15));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 0)
        {
            static constexpr const char *kNames[] = {"Unison", "5th", "Octaves", "Minor", "Major", "Sus4"};
            const uint8_t m = std::min<uint8_t>(5, static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 6U) >> 16));
            std::snprintf(buf, size, "%s", kNames[m]);
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    std::array<uint32_t, 5> phases_{};
    std::array<uint32_t, 5> incs_{};
    int32_t lp_ = 0;
    int32_t chord_mix_q15_ = 16000;
    int32_t tone_g_q15_ = 22000;
    uint32_t drift_amt_ = 16;
    uint32_t drift_cnt_ = 0;
    uint8_t chord_mode_ = 0;
    DcBlockerQ15 out_dc_{};
};

} // namespace citadel_dsp
