// SPDX-License-Identifier: MIT
#pragma once

#include "../Filter.hpp"

namespace citadel_dsp
{

/**
 * @brief Steiner-Parker style aggressive multimode filter with asymmetric diode feedback.
 * Unconditionally stable across LP, BP, and HP at all cutoffs and resonances.
 */
class SteinerFilter : public Filter
{
public:
    const FilterTraits &GetTraits() const override
    {
        static constexpr FilterTraits kTraits{
            .name = "Steiner-Parker",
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
        lp_[0] = lp_[1] = 0;
        bp_[0] = bp_[1] = 0;
        fb_dc_[0].Reset();
        fb_dc_[1].Reset();
    }

    void Update(const FilterControls &controls) override
    {
        uint16_t eff_cutoff = 65535;
        ResolveDjOrDirect(controls, eff_cutoff, mode_, dry_bypass_q15_);
        // Keep step coefficient safely inside TPT stability region
#if defined(PICO_RP2040)
        g_q15_ = std::min<int32_t>(CutoffToCoeffQ15(eff_cutoff, sample_rate_), 22000);
#else
        g_q15_ = std::min<int32_t>(CutoffToCoeffQ15(eff_cutoff, sample_rate_) >> 1, 12000);
#endif
        // Steiner-Parker: aggressive diode-knee resonance + Brute-style snarling feedback
        const uint32_t res_sq = (static_cast<uint32_t>(controls.resonance) * controls.resonance) >> 16;
        r_q15_ = std::max<int32_t>(1600, kQ15Max - static_cast<int32_t>((res_sq * 31167U) >> 16));
        snarl_ = static_cast<int32_t>(controls.resonance >> 2); // 0..16383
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
    static inline int32_t DiodeHardClipQ15(int32_t x, int32_t snarl)
    {
        // Hard anti-parallel silicon diode knee (~10000 threshold) for Steiner-Parker scream
        const int32_t knee = 11000 - (snarl >> 2);
        if (x > knee)
        {
            return knee + ((x - knee) >> 3);
        }
        if (x < -knee)
        {
            return -knee + ((x + knee) >> 3);
        }
        return x;
    }

    inline int32_t ProcessChannel(int32_t input, size_t ch)
    {
        if (mode_ == 255)
        {
            return input;
        }
        // Steiner-Parker pushes harder into the diode bridge
        const int32_t x = ApplyDriveQ15(input + (input >> 1), drive_);
        int32_t out = 0;
#if defined(PICO_RP2040)
        {
            const int32_t bp_sat = fb_dc_[ch].Process(DiodeHardClipQ15(bp_[ch] + (bp_[ch] >> 2), snarl_));
            const int32_t hp = x - lp_[ch] - MulQ15(r_q15_, bp_sat);
            bp_[ch] = ClampQ15(bp_[ch] + MulQ15(g_q15_, DiodeHardClipQ15(hp, snarl_)));
            lp_[ch] = ClampQ15(lp_[ch] + MulQ15(g_q15_, bp_[ch]));
            // Steiner-Parker mixes a touch of BP grit into LP/HP
            out = (mode_ == 0) ? (lp_[ch] + (bp_[ch] >> 3))
                : (mode_ == 1) ? (bp_[ch] + (bp_[ch] >> 2))
                               : (hp + (bp_[ch] >> 3));
        }
#else
        for (int os = 0; os < 2; ++os)
        {
            const int32_t bp_sat = fb_dc_[ch].Process(DiodeHardClipQ15(bp_[ch] + (bp_[ch] >> 2), snarl_));
            const int32_t hp = x - lp_[ch] - MulQ15(r_q15_, bp_sat);
            bp_[ch] = ClampQ15(bp_[ch] + MulQ15(g_q15_, DiodeHardClipQ15(hp, snarl_)));
            lp_[ch] = ClampQ15(lp_[ch] + MulQ15(g_q15_, bp_[ch]));

            if (mode_ == 0)
            {
                out = lp_[ch] + (bp_[ch] >> 3);
            }
            else if (mode_ == 1)
            {
                out = bp_[ch] + (bp_[ch] >> 2);
            }
            else
            {
                out = hp + (bp_[ch] >> 3);
            }
        }
#endif
        if (dry_bypass_q15_ > 0)
        {
            const int32_t wet_amt = kQ15Max - dry_bypass_q15_;
            out = MulQ15(out, wet_amt) + MulQ15(input, dry_bypass_q15_);
        }
        return ClampQ15(out);
    }

    uint32_t sample_rate_ = 44100;
    int32_t g_q15_ = 8000;
    int32_t r_q15_ = 32767;
    int32_t snarl_ = 0;
    uint16_t drive_ = 0;
    uint16_t dry_bypass_q15_ = 0;
    uint8_t mode_ = 0;
    int32_t lp_[2]{};
    int32_t bp_[2]{};
    DcBlockerQ15 fb_dc_[2]{};
};

} // namespace citadel_dsp
