// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include "SynthEngine.hpp"
#include "engines/Acid303Engine.hpp"
#include "engines/Dx7FmEngine.hpp"
#include "engines/GranularCloudEngine.hpp"
#include "engines/KarplusStringEngine.hpp"
#include "engines/ModalBellEngine.hpp"
#include "engines/NoisePercEngine.hpp"
#include "engines/PhaseDistortionEngine.hpp"
#include "engines/SupersawChordEngine.hpp"
#include "engines/WestCoastFoldEngine.hpp"

namespace citadel_dsp
{

/**
 * @brief Central zero-heap registry of the 9 active Citadel synth engines.
 * Indices 8..10 are reserved/null so GranularCloudEngine remains at slot 11.
 */
class SynthRegistry
{
public:
    static constexpr size_t kEngineCount = 12;

    SynthRegistry()
        : all_{&acid303_, &dx7_, &westCoast_, &supersaw_, &karplus_, &phaseDist_, &modalBell_, &noisePerc_, nullptr, nullptr, nullptr, &granular_}
    {
    }

    static constexpr size_t Count() { return kEngineCount; }

    void InitAll(uint32_t sample_rate)
    {
        for (SynthEngine *e : all_)
        {
            if (e)
            {
                e->Init(sample_rate);
            }
        }
    }

    void ResetAll()
    {
        for (SynthEngine *e : all_)
        {
            if (e)
            {
                e->Reset();
            }
        }
    }

    SynthEngine *Get(size_t index)
    {
        SynthEngine *e = index < kEngineCount ? all_[index] : nullptr;
        return e ? e : all_[0];
    }

    const SynthTraits &Traits(size_t index) const
    {
        const SynthEngine *e = index < kEngineCount ? all_[index] : nullptr;
        return (e ? e : all_[0])->GetTraits();
    }

private:
    Acid303Engine acid303_;
    Dx7FmEngine dx7_;
    WestCoastFoldEngine westCoast_;
    SupersawChordEngine supersaw_;
    KarplusStringEngine karplus_;
    PhaseDistortionEngine phaseDist_;
    ModalBellEngine modalBell_;
    NoisePercEngine noisePerc_;
    GranularCloudEngine granular_;
    std::array<SynthEngine *, kEngineCount> all_;
};

} // namespace citadel_dsp
