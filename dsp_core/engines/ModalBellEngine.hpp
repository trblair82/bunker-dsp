// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include "../SynthEngine.hpp"

namespace bunker_dsp
{

/**
 * @brief 4-Partial Modal Bell / Marimba / Resonator engine in pure Q15/Q32 fixed-point.
 */
class ModalBellEngine : public SynthEngine
{
public:
    const SynthTraits &GetTraits() const override
    {
        static constexpr SynthTraits kTraits{
            .name = "Modal Bell",
            .category = "Modal / Bell",
            .base_params = {{{"Pitch", 24000}, {"Inharmonic", 20000}, {"Env/Damp", 28000}}},
            .deep_param_count = 4,
            .deep_params = {{{"Material", 42000}, {"Exciter", 24000}, {"Brightness", 36000}, {"Model", 16000}}},
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        deep_params_ = {42000, 24000, 36000, 16000};
        Reset();
    }

    void Reset() override
    {
        phases_.fill(0);
        envs_.fill(0);
        click_rem_ = 0;
        rng_ = 0xCAFEBABEU;
        out_dc_.Reset();
    }

    void Trigger() override
    {
        envs_.fill(kQ15Max);
        click_rem_ = 48;
    }

    void Update(const SynthControls &c) override
    {
        const uint32_t base_inc = ResolvePhaseIncQ32(c, sample_rate_);
        const int32_t stretch = static_cast<int32_t>(c.timbre >> 2); // 0..16383
        gate_ = c.gate;

        model_ = static_cast<uint8_t>((static_cast<uint32_t>(deep_params_[3]) * 4U) >> 16);
        if (model_ > 3) model_ = 3;

        // Partial ratios in Q10 (1024 = 1.0x)
        static constexpr std::array<std::array<uint16_t, 4>, 4> kRatios = {{
            {{1024, 4096, 9420, 14336}}, // Marimba (1, 4, 9.2, 14)
            {{1024, 2048, 2822, 4198}},  // Tubular Bell (1, 2, 2.756, 4.1)
            {{1024, 1597, 2191, 3072}},  // Plate / Gong
            {{1024, 2048, 3072, 4096}},  // Glass Harmonica
        }};

        for (size_t i = 0; i < 4; ++i)
        {
            const uint32_t r = kRatios[model_][i] + ((static_cast<uint32_t>(stretch) * i) >> 4);
            incs_[i] = static_cast<uint32_t>((static_cast<uint64_t>(base_inc) * r) >> 10);
        }

        const uint32_t mat = deep_params_[0] >> 1;
        const uint32_t env_dec = c.env >> 1;
        const uint32_t base_dec = 32600 + ((env_dec * 155U) >> 15);
        for (size_t i = 0; i < 4; ++i)
        {
            // Higher partials decay faster unless Material is high
            const uint32_t damp_drop = static_cast<uint32_t>(i * (140 - ((mat * 125U) >> 15)));
            decays_[i] = static_cast<int32_t>(std::max<uint32_t>(31500U, base_dec - damp_drop));
        }

        exciter_q15_ = static_cast<int32_t>(deep_params_[1] >> 1);
        bright_q15_ = static_cast<int32_t>(deep_params_[2] >> 1);
    }

#if defined(CITADEL_SYNTH_FASTCODE)
    __attribute__((section(".fastcode.modal_bell"))) __attribute__((noinline))
#endif
    int32_t Process() override
    {
        int32_t sum = 0;
        for (size_t i = 0; i < 4; ++i)
        {
            phases_[i] += incs_[i];
            if (!gate_)
            {
                envs_[i] = MulQ15(envs_[i], decays_[i]);
            }
            else if (envs_[i] < kQ15Max)
            {
                envs_[i] = kQ15Max;
            }
            const int32_t partial = MulQ15(SinLutQ15(phases_[i]), envs_[i]);
            const int32_t wt = (i == 0) ? 16384 : (bright_q15_ >> i);
            sum += MulQ15(partial, wt);
        }

        if (click_rem_ > 0)
        {
            rng_ = rng_ * 1664525U + 1013904223U;
            const int32_t click = static_cast<int32_t>(rng_ >> 18) - 8192;
            sum += MulQ15(click, exciter_q15_ >> 1);
            --click_rem_;
        }

        return out_dc_.Process(ClampQ15((sum * 28000) >> 15));
    }

    bool FormatDeepParam(uint8_t index, uint16_t value_u16, char *buf, size_t size) const override
    {
        if (index == 3)
        {
            static constexpr const char *kNames[] = {"Marimba", "Tubular Bell", "Plate/Gong", "Glass"};
            const uint8_t m = std::min<uint8_t>(3, static_cast<uint8_t>((static_cast<uint32_t>(value_u16) * 4U) >> 16));
            std::snprintf(buf, size, "%s", kNames[m]);
            return true;
        }
        return false;
    }

private:
    uint32_t sample_rate_ = 44100;
    std::array<uint32_t, 4> phases_{};
    std::array<uint32_t, 4> incs_{};
    std::array<int32_t, 4> envs_{};
    std::array<int32_t, 4> decays_{32700, 32600, 32500, 32400};
    int32_t exciter_q15_ = 12000;
    int32_t bright_q15_ = 18000;
    size_t click_rem_ = 0;
    uint32_t rng_ = 0xCAFEBABEU;
    uint8_t model_ = 1;
    bool gate_ = true;
    DcBlockerQ15 out_dc_{};
};

} // namespace bunker_dsp
