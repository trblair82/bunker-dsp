// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "DspPlatform.hpp"
#include "Effect.hpp"

namespace citadel_dsp
{

struct SynthControls
{
    uint16_t pitch = 32768;  ///< 0..65535 (mapped across ~5 octaves)
    uint16_t timbre = 32768; ///< 0..65535 (engine macro timbre)
    uint16_t env = 32768;    ///< 0..65535 (VCA / internal mod decay)
    bool gate = true;        ///< Gate / sustain state
    uint32_t freq_hz_q8 = 0; ///< Optional exact frequency in Q8 Hz (overrides pitch when > 0)
};

struct SynthTraits
{
    const char *name;
    const char *category;
    std::array<ParamDescriptor, 3> base_params;
    uint8_t deep_param_count = 0;
    std::array<ParamDescriptor, 8> deep_params{};
};

/**
 * @brief Portable fixed-point SynthEngine interface (shared by Bench VSTs and RP2040/RP2350).
 */
class SynthEngine
{
public:
    static constexpr size_t kMaxDeepParams = 8;

    virtual ~SynthEngine() = default;

    virtual const SynthTraits &GetTraits() const = 0;
    virtual void Init(uint32_t sample_rate) = 0;
    virtual void Reset() = 0;
    virtual void Trigger() = 0;
    virtual void Update(const SynthControls &controls) = 0;
    virtual int32_t Process() = 0;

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
    static inline uint32_t ResolvePhaseIncQ32(const SynthControls &c, uint32_t sample_rate)
    {
        if (c.freq_hz_q8 > 0)
        {
            const uint32_t sr = sample_rate > 0 ? sample_rate : 44100;
            return static_cast<uint32_t>((static_cast<uint64_t>(c.freq_hz_q8) << 24) / sr);
        }
        return PitchU16ToPhaseIncQ32(c.pitch, sample_rate);
    }

    /// Maps 0..65535 pitch control to phase increment in Q16.16 (~32.7 Hz C1 .. ~1046.5 Hz C6)
    static inline uint32_t PitchU16ToPhaseIncQ32(uint16_t pitch_u16, uint32_t sample_rate)
    {
        // Exponential 5-octave table (65536 steps = 5 octaves, 13107.2 steps/oct)
        static constexpr std::array<uint32_t, 6> kOctaveHzQ8 = {
            8372U,   // 32.70 Hz (C1)
            16744U,  // 65.41 Hz (C2)
            33488U,  // 130.81 Hz (C3)
            66977U,  // 261.63 Hz (C4)
            133955U, // 523.25 Hz (C5)
            267910U, // 1046.50 Hz (C6)
        };
        const uint32_t scaled = static_cast<uint32_t>(pitch_u16) * 5U;
        const size_t oct = std::min<size_t>(4, scaled >> 16);
        const uint32_t frac = scaled & 0xFFFFU;
        const uint32_t hz_q8 = kOctaveHzQ8[oct] + (((kOctaveHzQ8[oct + 1] - kOctaveHzQ8[oct]) * frac) >> 16);
        const uint32_t sr = sample_rate > 0 ? sample_rate : 44100;
        // phase_inc = (hz * 2^32) / sr = (hz_q8 * 2^24) / sr
        return static_cast<uint32_t>((static_cast<uint64_t>(hz_q8) << 24) / sr);
    }

    static inline int32_t SinLutQ15(uint32_t phase_q32)
    {
        static constexpr std::array<int16_t, 65> kSinQtr = {
            0,     804,   1608,  2410,  3212,  4011,  4808,  5602,
            6393,  7179,  7962,  8739,  9512,  10278, 11039, 11793,
            12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
            18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
            23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
            27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
            30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
            32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
            32767};
        const uint32_t idx_full = phase_q32 >> 24;
        const uint32_t quad = (idx_full >> 6) & 3U;
        const uint32_t pos = idx_full & 63U;
        const int32_t frac = static_cast<int32_t>((phase_q32 >> 9) & 0x7FFFU);
        const uint32_t lut_i = (quad & 1U) ? (64U - pos) : pos;
        const int32_t a = kSinQtr[lut_i];
        const int32_t b = (quad & 1U) ? kSinQtr[lut_i - 1] : kSinQtr[lut_i + 1];
        const int32_t val = a + MulQ15(b - a, frac);
        return (quad >= 2U) ? -val : val;
    }

    std::array<uint16_t, kMaxDeepParams> deep_params_{0, 0, 0, 0, 0, 0, 0, 0};
};

} // namespace citadel_dsp
