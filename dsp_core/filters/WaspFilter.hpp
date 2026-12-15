// SPDX-License-Identifier: MIT
#pragma once

#include "../Filter.hpp"

namespace citadel_dsp
{

/**
 * @brief Sallen-Key "Wasp" style filter with asymmetric diode-like feedback saturation.
 */
class WaspFilter : public Filter
{
public:
    const FilterTraits &GetTraits() const override
    {
        static constexpr FilterTraits kTraits{
            .name = "Wasp",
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
        f_q15_ = CutoffToCoeffQ15(eff_cutoff, sample_rate_);
        // Wasp CMOS-style grit: asymmetric crossover bias + hotter resonance gain
        const int32_t res_q15 = static_cast<int32_t>(controls.resonance >> 1);
        q_q15_ = std::max<int32_t>(1400, kQ15Max - MulQ15(res_q15, 31000));
        drive_ = controls.drive;
        cmos_grit_ = static_cast<int32_t>(controls.resonance >> 3); // 0..8191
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
    static inline int32_t CmosInvertQ15(int32_t x, int32_t grit)
    {
        // Simulates CMOS inverter asymmetry + slight crossover kink
        int32_t y = x;
        if (y > 14000)
        {
            y = 14000 + ((y - 14000) >> 2);
        }
        else if (y < -9000)
        {
            y = -9000 + ((y + 9000) >> 3);
        }
        if (grit > 0)
        {
            const int32_t bias = (grit * 3) >> 2;
            y = (y > bias) ? (y - (bias >> 2)) : (y < -bias ? (y + (bias >> 2)) : (y >> 1));
        }
        return ClampQ15(y);
    }

    inline int32_t ProcessChannel(int32_t input, size_t ch)
    {
        if (mode_ == 255)
        {
            return input;
        }
        // Wasp has hotter input into the CMOS core
        const int32_t x = ApplyDriveQ15(input + (input >> 2), drive_);
        int32_t out = 0;
#if defined(PICO_RP2040)
        const int32_t sat_bp = fb_dc_[ch].Process(CmosInvertQ15(bp_[ch], cmos_grit_));
        const int32_t hp = x - lp_[ch] - MulQ15(q_q15_, sat_bp);
        bp_[ch] = ClampQ15(bp_[ch] + MulQ15(f_q15_, CmosInvertQ15(hp, 0)));
        lp_[ch] = ClampQ15(lp_[ch] + MulQ15(f_q15_, bp_[ch]));
        out = (mode_ == 0) ? lp_[ch] : (mode_ == 1) ? bp_[ch] : hp;
#else
        for (int os = 0; os < 2; ++os)
        {
            const int32_t sat_bp = fb_dc_[ch].Process(CmosInvertQ15(bp_[ch], cmos_grit_));
            const int32_t hp = x - lp_[ch] - MulQ15(q_q15_, sat_bp);
            bp_[ch] = ClampQ15(bp_[ch] + MulQ15(f_q15_ >> 1, CmosInvertQ15(hp, 0)));
            lp_[ch] = ClampQ15(lp_[ch] + MulQ15(f_q15_ >> 1, bp_[ch]));
            out = (mode_ == 0) ? lp_[ch] : (mode_ == 1) ? bp_[ch] : hp;
        }
#endif
        out = AsymmetricClipQ15(out);
        if (dry_bypass_q15_ > 0)
        {
            const int32_t wet_amt = kQ15Max - dry_bypass_q15_;
            out = MulQ15(out, wet_amt) + MulQ15(input, dry_bypass_q15_);
        }
        return ClampQ15(out);
    }

    uint32_t sample_rate_ = 44100;
    int32_t f_q15_ = 16000;
    int32_t q_q15_ = 28000;
    int32_t cmos_grit_ = 0;
    uint16_t drive_ = 0;
    uint16_t dry_bypass_q15_ = 0;
    uint8_t mode_ = 0;
    int32_t lp_[2]{};
    int32_t bp_[2]{};
    DcBlockerQ15 fb_dc_[2]{};
};

} // namespace citadel_dsp
