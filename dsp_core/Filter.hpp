// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include "DspPlatform.hpp"

namespace citadel_dsp
{

enum class KnobBehavior : uint8_t
{
    DJ_BIPOLAR = 0, ///< 0..32767 LP, 32768 open/bypass, 32769..65535 HP
    DIRECT_LP = 1,  ///< 0..65535 direct Low-Pass cutoff
    DIRECT_BP = 2,  ///< 0..65535 direct Band-Pass cutoff
    DIRECT_HP = 3,  ///< 0..65535 direct High-Pass cutoff
    COUNT
};

enum class FilterModel : uint8_t
{
    STOCK_DJ = 0,
    SVF = 1,
    LADDER_24DB = 2,
    WASP = 3,
    FORMANT = 4,
    STEINER_PARKER = 5,
    COUNT
};

struct FilterTraits
{
    const char *name;
    KnobBehavior default_knob_behavior = KnobBehavior::DJ_BIPOLAR;
    bool supports_bp = true;
    bool supports_hp = true;
};

struct FilterControls
{
    uint16_t cutoff = 32768;    ///< 0..65535 (center = open in DJ_BIPOLAR)
    uint16_t resonance = 12000; ///< 0..65535
    uint16_t drive = 0;         ///< 0..65535
    uint8_t mode = 0;           ///< 0=LP, 1=BP, 2=HP (used in DIRECT_CUTOFF)
};

class Filter
{
public:
    virtual ~Filter() = default;

    virtual const FilterTraits &GetTraits() const = 0;
    virtual void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) = 0;
    virtual void Reset() = 0;
    virtual void Update(const FilterControls &controls) = 0;
    virtual int32_t ProcessMono(int32_t input) = 0;
    virtual void ProcessStereo(int32_t &left, int32_t &right) = 0;

    void SetKnobBehavior(KnobBehavior behavior) { knob_behavior_ = behavior; }
    KnobBehavior GetKnobBehavior() const { return knob_behavior_; }

protected:
    // Converts 0..65535 cutoff + KnobBehavior into effective cutoff_q15 (0..32767) and mode (0=LP, 1=BP, 2=HP, 255=bypass)
    void ResolveDjOrDirect(const FilterControls &c, uint16_t &out_cutoff_u16, uint8_t &out_mode, uint16_t &out_dry_bypass_q15) const
    {
        if (knob_behavior_ != KnobBehavior::DJ_BIPOLAR)
        {
            out_cutoff_u16 = c.cutoff;
            const uint8_t kb = static_cast<uint8_t>(knob_behavior_);
            out_mode = (kb >= 1 && kb <= 3) ? static_cast<uint8_t>(kb - 1) : c.mode;
            out_dry_bypass_q15 = 0;
            return;
        }

        // DJ_BIPOLAR: deadzone around 32768 (+/- 512) smoothly crossfades to dry bypass
        const int32_t centered = static_cast<int32_t>(c.cutoff) - 32768;
        const int32_t abs_c = centered < 0 ? -centered : centered;
        if (abs_c <= 512)
        {
            out_mode = 255;
            out_cutoff_u16 = 65535;
            out_dry_bypass_q15 = kQ15Max;
            return;
        }
        if (abs_c < 2560)
        {
            out_dry_bypass_q15 = static_cast<uint16_t>(((2560 - abs_c) * kQ15Max) / 2048);
        }
        else
        {
            out_dry_bypass_q15 = 0;
        }

        if (centered < 0)
        {
            // Left half: 0 = closed LP, center = open LP
            out_mode = 0;
            out_cutoff_u16 = static_cast<uint16_t>(std::min<int32_t>(65535, c.cutoff * 2));
        }
        else
        {
            // Right half: center = open HP, 65535 = high HP
            out_mode = 2;
            out_cutoff_u16 = static_cast<uint16_t>(std::min<int32_t>(65535, (c.cutoff - 32768) * 2));
        }
    }

    // Exponential frequency mapping in Q15 (safe g coefficient for ~20Hz..16kHz at 44.1-48kHz)
    static int32_t CutoffToCoeffQ15(uint16_t cutoff_u16, uint32_t sample_rate)
    {
        // Quadratic/cubic-like curve: 0 -> ~20, 65535 -> ~26000 (scaled for 44100/48000)
        const uint32_t norm = cutoff_u16 >> 1; // 0..32767
        const uint32_t sq = (norm * norm) >> 15;
        const uint32_t shaped = (norm >> 3) + ((sq * 7) >> 3); // 0..32767
        const uint32_t sr_scale = sample_rate > 0 ? (44100U * 1024U) / sample_rate : 1024U;
        const uint32_t g = 45 + (((shaped * 24500U) >> 15) * sr_scale >> 10);
        return static_cast<int32_t>(std::min<uint32_t>(g, 28000U));
    }

    KnobBehavior knob_behavior_ = KnobBehavior::DJ_BIPOLAR;
};

} // namespace citadel_dsp
