// SPDX-License-Identifier: MIT
#pragma once

#include "../Filter.hpp"

namespace citadel_dsp
{

/**
 * @brief Dirty 4-pole (24 dB/oct) Transistor/Diode Ladder filter with in-loop tanh saturation.
 */
class LadderFilter : public Filter
{
public:
    const FilterTraits &GetTraits() const override
    {
        static constexpr FilterTraits kTraits{
            .name = "24dB Ladder",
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
            for (size_t s = 0; s < 4; ++s)
            {
                stage_[c][s] = 0;
            }
            fb_dc_[c].Reset();
        }
    }

    void Update(const FilterControls &controls) override
    {
        uint16_t eff_cutoff = 65535;
        ResolveDjOrDirect(controls, eff_cutoff, mode_, dry_bypass_q15_);
        g_q15_ = CutoffToCoeffQ15(eff_cutoff, sample_rate_);
        // Resonance feedback 0..3.8x (in Q13: 0..31100)
        res_q13_ = static_cast<int32_t>((static_cast<uint32_t>(controls.resonance) * 30500U) >> 16);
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
        const int32_t driven = ApplyDriveQ15(input, drive_);
        int32_t *st = stage_[ch];
#if defined(PICO_RP2040)
        {
            const int32_t st3_dc = fb_dc_[ch].Process(st[3]);
            const int32_t fb = (res_q13_ * st3_dc) >> 13;
            const int32_t u = SoftClipQ15(driven - fb);
            st[0] = ClampQ15(st[0] + MulQ15(g_q15_, SoftClipQ15(u - st[0])));
            st[1] = ClampQ15(st[1] + MulQ15(g_q15_, st[0] - st[1]));
            st[2] = ClampQ15(st[2] + MulQ15(g_q15_, st[1] - st[2]));
            st[3] = ClampQ15(st[3] + MulQ15(g_q15_, st[2] - st[3]));
        }
#else
        // 2x oversampled 4-pole cascade with saturated feedback
        for (int os = 0; os < 2; ++os)
        {
            const int32_t st3_dc = fb_dc_[ch].Process(st[3]);
            const int32_t fb = static_cast<int32_t>((static_cast<int64_t>(res_q13_) * st3_dc) >> 13);
            const int32_t u = SoftClipQ15(driven - fb);
            st[0] = ClampQ15(st[0] + MulQ15(g_q15_, SoftClipQ15(u - st[0])));
            st[1] = ClampQ15(st[1] + MulQ15(g_q15_, st[0] - st[1]));
            st[2] = ClampQ15(st[2] + MulQ15(g_q15_, st[1] - st[2]));
            st[3] = ClampQ15(st[3] + MulQ15(g_q15_, st[2] - st[3]));
        }
#endif

        int32_t out = st[3];
        if (mode_ == 1)
        {
            // 2-pole BP-like tap difference
            out = st[1] - st[3];
        }
        else if (mode_ == 2)
        {
            // Pole-mixing HP
            out = driven - st[3];
        }

        if (dry_bypass_q15_ > 0)
        {
            const int32_t wet_amt = kQ15Max - dry_bypass_q15_;
            out = MulQ15(out, wet_amt) + MulQ15(input, dry_bypass_q15_);
        }
        return ClampQ15(out);
    }

    uint32_t sample_rate_ = 44100;
    int32_t g_q15_ = 16000;
    int32_t res_q13_ = 0;
    uint16_t drive_ = 0;
    uint16_t dry_bypass_q15_ = 0;
    uint8_t mode_ = 0;
    int32_t stage_[2][4]{};
    DcBlockerQ15 fb_dc_[2]{};
};

} // namespace citadel_dsp
