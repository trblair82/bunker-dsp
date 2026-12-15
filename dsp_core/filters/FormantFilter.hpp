// SPDX-License-Identifier: MIT
#pragma once

#include "../Filter.hpp"

namespace citadel_dsp
{

/**
 * @brief Dual-peak vocal Formant filter (two parallel 2-pole SVF bandpass resonators).
 * Completely free of self-oscillation at all resonance settings.
 */
class FormantFilter : public Filter
{
public:
    const FilterTraits &GetTraits() const override
    {
        static constexpr FilterTraits kTraits{
            .name = "Formant",
            .default_knob_behavior = KnobBehavior::DJ_BIPOLAR,
            .supports_bp = true,
            .supports_hp = true,
        };
        return kTraits;
    }

    void Init(uint32_t sample_rate, int16_t * = nullptr, size_t = 0) override
    {
        sample_rate_ = sample_rate > 0 ? sample_rate : 44100;
        knob_behavior_ = GetTraits().default_knob_behavior;
        Reset();
    }

    void Reset() override
    {
        for (size_t c = 0; c < 2; ++c)
        {
            lp1_[c] = bp1_[c] = 0;
            lp2_[c] = bp2_[c] = 0;
            fb_dc1_[c].Reset();
            fb_dc2_[c].Reset();
        }
    }

    void Update(const FilterControls &controls) override
    {
        uint16_t eff_cutoff = 65535;
        ResolveDjOrDirect(controls, eff_cutoff, mode_, dry_bypass_q15_);

        // Primary formant swept across ~180Hz..2.8kHz; secondary formant ~2.3x higher
        const uint16_t f1_cut = static_cast<uint16_t>((static_cast<uint32_t>(eff_cutoff) * 3U) >> 2);
        const uint16_t f2_cut = static_cast<uint16_t>(std::min<uint32_t>(65535U, 14000U + ((static_cast<uint32_t>(eff_cutoff) * 3U) >> 2)));
        f1_q15_ = CutoffToCoeffQ15(f1_cut, sample_rate_) >> 1;
        f2_q15_ = CutoffToCoeffQ15(f2_cut, sample_rate_) >> 1;

        // Safe damping: 28000 (broad) down to 5500 (sharp vowel peak)
        const int32_t res_q15 = static_cast<int32_t>(controls.resonance >> 1);
        q_q15_ = std::max<int32_t>(5500, 28000 - MulQ15(res_q15, 22500));
        drive_ = controls.drive;
    }

    DSP_FASTCODE_ATTR int32_t ProcessMono(int32_t input) override
    {
        return ProcessChannel(input, 0);
    }

    void ProcessStereo(int32_t &left, int32_t &right) override
    {
        left = ProcessChannel(left, 0);
        right = ProcessChannel(right, 1);
    }

private:
    inline int32_t ProcessChannel(int32_t input, size_t ch)
    {
        if (mode_ == 255)
        {
            return input;
        }
        const int32_t x = ApplyDriveQ15(input, drive_);

        int32_t out = 0;
        for (int os = 0; os < 2; ++os)
        {
            const int32_t hp1 = x - lp1_[ch] - MulQ15(q_q15_, fb_dc1_[ch].Process(bp1_[ch]));
            bp1_[ch] = ClampQ15(bp1_[ch] + MulQ15(f1_q15_, hp1));
            lp1_[ch] = ClampQ15(lp1_[ch] + MulQ15(f1_q15_, bp1_[ch]));

            const int32_t hp2 = x - lp2_[ch] - MulQ15(q_q15_, fb_dc2_[ch].Process(bp2_[ch]));
            bp2_[ch] = ClampQ15(bp2_[ch] + MulQ15(f2_q15_, hp2));
            lp2_[ch] = ClampQ15(lp2_[ch] + MulQ15(f2_q15_, bp2_[ch]));

            // Blend both formant peaks (with warm LP body on left side, airy HP on right side)
            const int32_t formant = (bp1_[ch] >> 1) + (bp2_[ch] >> 1);
            if (mode_ == 0)
            {
                out = (lp1_[ch] >> 1) + formant;
            }
            else if (mode_ == 2)
            {
                out = (hp2 >> 1) + formant;
            }
            else
            {
                out = formant;
            }
        }

        if (dry_bypass_q15_ > 0)
        {
            const int32_t wet_amt = kQ15Max - dry_bypass_q15_;
            out = MulQ15(out, wet_amt) + MulQ15(input, dry_bypass_q15_);
        }
        return ClampQ15(out);
    }

    uint32_t sample_rate_ = 44100;
    int32_t f1_q15_ = 4000;
    int32_t f2_q15_ = 10000;
    int32_t q_q15_ = 22000;
    uint16_t drive_ = 0;
    uint16_t dry_bypass_q15_ = 0;
    uint8_t mode_ = 0;
    int32_t lp1_[2]{};
    int32_t bp1_[2]{};
    int32_t lp2_[2]{};
    int32_t bp2_[2]{};
    DcBlockerQ15 fb_dc1_[2]{};
    DcBlockerQ15 fb_dc2_[2]{};
};

} // namespace citadel_dsp
