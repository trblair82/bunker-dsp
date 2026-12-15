// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "DspPlatform.hpp"

namespace citadel_dsp
{

struct ParamDescriptor
{
    const char *name = "";
    uint16_t default_u16 = 32768;
};

struct EffectTraits
{
    const char *name = "Effect";
    const char *category = "Utility";
    bool supports_mono = true;
    bool supports_stereo = true;
    std::array<ParamDescriptor, 3> base_params{};
    uint8_t deep_param_count = 0;
    std::array<ParamDescriptor, 4> deep_params{};
};

struct EffectControls
{
    uint16_t param_a = 32768; ///< Base Knob 1 (0..65535)
    uint16_t param_b = 16384; ///< Base Knob 2 (0..65535)
    uint16_t param_c = 65535; ///< Base Knob 3 (0..65535)
    uint16_t dry_wet = 65535; ///< Global/Slot Mix override (0..65535)
};

/**
 * @brief Hardware-agnostic fixed-point (Q15) Effect interface for RP2040, RP2350, VCV, and CLAP/VST3.
 * Uses 3 primary performance knobs + up to 4 deep parameters (for Citadel Studio / VST / Bench).
 */
class Effect
{
public:
    static constexpr size_t kMaxBaseParams = 3;
    static constexpr size_t kMaxDeepParams = 4;

    virtual ~Effect() = default;

    virtual const EffectTraits &GetTraits() const = 0;
    virtual void Init(uint32_t sample_rate, int16_t *work_buffer = nullptr, size_t buffer_samples = 0) = 0;
    virtual void Reset() = 0;
    virtual void Update(const EffectControls &controls) = 0;
    virtual void Trigger() {}
    virtual int32_t ProcessMono(int32_t input) = 0;
    virtual void ProcessStereo(int32_t &left, int32_t &right)
    {
        if (!GetTraits().supports_stereo)
        {
            const int32_t out = ProcessMono((left + right) >> 1);
            left = out;
            right = out;
            return;
        }
        left = ProcessMono(left);
        right = ProcessMono(right);
    }

    inline void ResetOutputDc()
    {
        out_dc_l_.Reset();
        out_dc_r_.Reset();
    }

    inline int32_t ProcessMonoDcSafe(int32_t input)
    {
        return out_dc_l_.Process(ProcessMono(input));
    }

    inline void ProcessStereoDcSafe(int32_t &left, int32_t &right)
    {
        ProcessStereo(left, right);
        left = out_dc_l_.Process(left);
        right = out_dc_r_.Process(right);
    }

    virtual void SetDeepParam(uint8_t index, uint16_t value_u16)
    {
        if (index < kMaxDeepParams)
        {
            deep_params_[index] = value_u16;
        }
    }

    uint16_t GetDeepParam(uint8_t index) const
    {
        return index < kMaxDeepParams ? deep_params_[index] : 32768;
    }

    virtual bool FormatDeepParam(uint8_t, uint16_t, char *, size_t) const { return false; }

protected:
    std::array<uint16_t, kMaxDeepParams> deep_params_{0, 0, 0, 0};
    DcBlockerQ15 out_dc_l_{};
    DcBlockerQ15 out_dc_r_{};
};

} // namespace citadel_dsp
