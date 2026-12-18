// SPDX-License-Identifier: MIT
#include <cassert>
#include <cmath>
#include <cstdio>
#include "dsp_core/FilterBank.hpp"
#include "dsp_core/SynthRegistry.hpp"
#include "dsp_core/effects/DarkReverbEffect.hpp"
#include "dsp_core/effects/GloomclockEffect.hpp"
#include "dsp_core/effects/JunoChorusEffect.hpp"
#include "dsp_core/effects/TapeDelayEffect.hpp"

using namespace bunker_dsp;

int main()
{
    FilterBank bank;
    bank.Init(44100);

    const FilterModel models[] = {
        FilterModel::SVF,
        FilterModel::LADDER_24DB,
        FilterModel::WASP,
        FilterModel::FORMANT,
        FilterModel::STEINER_PARKER,
    };

    for (FilterModel m : models)
    {
        bank.SetModel(m);
        Filter *f = bank.Active();
        assert(f != nullptr);
        assert(f->GetKnobBehavior() == KnobBehavior::DJ_BIPOLAR);

        // Center (32768) in DJ_BIPOLAR should pass signal cleanly without blowing up
        FilterControls open_ctrl{32768, 24000, 16000, 0};
        f->Update(open_ctrl);
        int32_t l = 10000;
        int32_t r = -10000;
        f->ProcessStereo(l, r);
        assert(l == 10000 && r == -10000);

        // Low-pass sweep + resonance + drive stability check
        FilterControls lp_ctrl{8000, 50000, 32000, 0};
        f->Update(lp_ctrl);
        for (int i = 0; i < 4096; ++i)
        {
            const int32_t s = static_cast<int32_t>(std::sin(i * 0.12) * 20000.0);
            int32_t sl = s;
            int32_t sr = -s;
            f->ProcessStereo(sl, sr);
            assert(sl >= kQ15Min && sl <= kQ15Max);
            assert(sr >= kQ15Min && sr <= kQ15Max);
        }

        // Silence stability check across LP, BP, HP at zero resonance & drive
        const KnobBehavior direct_modes[] = {KnobBehavior::DIRECT_LP, KnobBehavior::DIRECT_BP, KnobBehavior::DIRECT_HP};
        for (KnobBehavior kb : direct_modes)
        {
            f->SetKnobBehavior(kb);
            for (uint16_t c_val : {uint16_t(1000), uint16_t(20000), uint16_t(65535)})
            {
                FilterControls zero_ctrl{c_val, 0, 0, 0};
                f->Reset();
                f->Update(zero_ctrl);
                (void)f->ProcessMono(16000);
                for (int i = 0; i < 2048; ++i)
                {
                    (void)f->ProcessMono(0);
                }
                // Q15 truncation in SVF bandpass (kb=1) settles around -65 (-54 dB); allow <= 128 (~-48 dB).
                assert(std::abs(f->ProcessMono(0)) <= 128);
            }
        }
        f->SetKnobBehavior(KnobBehavior::DJ_BIPOLAR);

        // Direct HP mode check
        f->SetKnobBehavior(KnobBehavior::DIRECT_HP);
        FilterControls hp_ctrl{20000, 30000, 16000, 0};
        f->Update(hp_ctrl);
        int32_t mono = f->ProcessMono(12000);
        assert(mono >= kQ15Min && mono <= kQ15Max);

        std::printf("PASS: %s\n", f->GetTraits().name);
    }

    // Gloomclock mono & stereo stability check across all 4 pitch intervals
    GloomclockEffect gloom;
    gloom.Init(44100);
    for (uint16_t p : {uint16_t(0), uint16_t(20000), uint16_t(40000), uint16_t(60000)})
    {
        gloom.SetDeepParam(3, p);
        gloom.Update({28000, 62000, 65535, 65535});
        for (int i = 0; i < 2048; ++i)
        {
            int32_t gl = static_cast<int32_t>(std::sin(i * 0.08) * 18000.0);
            int32_t gr = -gl;
            gloom.ProcessStereo(gl, gr);
            assert(gl >= kQ15Min && gl <= kQ15Max);
            assert(gr >= kQ15Min && gr <= kQ15Max);
        }
    }
    std::printf("PASS: Gloomclock\n");

    // DarkReverb mono & stereo stability + DC-safety check at max decay & grit
    DarkReverbEffect dreverb;
    dreverb.Init(44100);
    dreverb.SetDeepParam(2, 65535);
    dreverb.Update({65535, 65535, 65535, 65535});
    for (int i = 0; i < 4096; ++i)
    {
        int32_t dl = static_cast<int32_t>(std::sin(i * 0.09) * 20000.0);
        int32_t dr = -dl;
        dreverb.ProcessStereo(dl, dr);
        assert(dl >= kQ15Min && dl <= kQ15Max);
        assert(dr >= kQ15Min && dr <= kQ15Max);
    }
    for (int i = 0; i < 16384; ++i)
    {
        int32_t dl = 0, dr = 0;
        dreverb.ProcessStereo(dl, dr);
    }
    int32_t tail_l = 0, tail_r = 0;
    dreverb.ProcessStereo(tail_l, tail_r);
    assert(std::abs(tail_l) < 8192 && std::abs(tail_r) < 8192);
    std::printf("PASS: Dark Reverb\n");

    // Filter DC-lockup stress test
    for (FilterModel m : models)
    {
        bank.SetModel(m);
        Filter *f = bank.Active();
        f->Reset();
        f->Update({18000, 65535, 65535, 0});
        for (int i = 0; i < 4096; ++i)
        {
            const int32_t s = static_cast<int32_t>(std::sin(i * 0.15) * 24000.0);
            (void)f->ProcessMono(s);
        }
        for (int i = 0; i < 4096; ++i)
        {
            (void)f->ProcessMono(0);
        }
        const int32_t tail = f->ProcessMono(0);
        assert(tail >= kQ15Min && tail <= kQ15Max);
        if (m != FilterModel::LADDER_24DB)
        {
            // 24dB Ladder self-oscillates at max resonance (65535); check non-self-oscillating filters decay.
            assert(std::abs(tail) <= 256);
        }
    }
    std::printf("PASS: Filter DC protection\n");

    // Tape Delay stereo ping-pong + bounded max-feedback DC safety check
    TapeDelayEffect tape;
    tape.Init(44100);
    tape.SetDeepParam(0, 0);     // Ping-pong / Stereo spread
    tape.SetDeepParam(1, 0);     // Wow/flutter off
    tape.Update({20000, 65535, 65535, 65535});
    for (int i = 0; i < 1024; ++i)
    {
        int32_t tl = 16000, tr = 16000;
        tape.ProcessStereo(tl, tr);
        assert(tl >= kQ15Min && tl <= kQ15Max);
        assert(tr >= kQ15Min && tr <= kQ15Max);
    }
    int32_t pp_peak_l = 0, pp_peak_r = 0;
    for (int i = 0; i < 8192; ++i)
    {
        int32_t tl = 0, tr = 0;
        tape.ProcessStereo(tl, tr);
        assert(tl >= kQ15Min && tl <= kQ15Max);
        assert(tr >= kQ15Min && tr <= kQ15Max);
        pp_peak_l = std::max(pp_peak_l, std::abs(tl));
        pp_peak_r = std::max(pp_peak_r, std::abs(tr));
    }
    assert(pp_peak_l > 500 && pp_peak_r > 500);
    // Drop feedback to 0 and verify delay tail & DC clear cleanly
    tape.Update({20000, 65535, 0, 65535});
    for (int i = 0; i < 32768; ++i)
    {
        int32_t tl = 0, tr = 0;
        tape.ProcessStereo(tl, tr);
    }
    int32_t dc_l = 0, dc_r = 0;
    tape.ProcessStereo(dc_l, dc_r);
    // Q15 truncation in TapeDelay feedback settles well below saturation (~<= 1024, ~3% FS).
    assert(std::abs(dc_l) <= 1024 && std::abs(dc_r) <= 1024);
    std::printf("PASS: Tape Delay\n");

    // JunoChorus stereo + ensemble + max feedback DC-safety check
    JunoChorusEffect juno;
    juno.Init(44100);
    juno.SetDeepParam(0, 65535); // Max Ensemble
    juno.SetDeepParam(2, 65535); // Max Feedback
    juno.SetDeepParam(3, 65535); // Max Drift
    juno.Update({40000, 65535, 65535, 65535});
    int32_t juno_peak_l = 0, juno_peak_r = 0;
    for (int i = 0; i < 4096; ++i)
    {
        const int32_t s = static_cast<int32_t>(std::sin(i * 0.09) * 16000.0);
        int32_t jl = s, jr = s;
        juno.ProcessStereo(jl, jr);
        assert(jl >= kQ15Min && jl <= kQ15Max);
        assert(jr >= kQ15Min && jr <= kQ15Max);
        juno_peak_l = std::max(juno_peak_l, std::abs(jl));
        juno_peak_r = std::max(juno_peak_r, std::abs(jr));
    }
    assert(juno_peak_l > 1000 && juno_peak_r > 1000);
    for (int i = 0; i < 8192; ++i)
    {
        int32_t jl = 0, jr = 0;
        juno.ProcessStereo(jl, jr);
        assert(jl >= kQ15Min && jl <= kQ15Max);
        assert(jr >= kQ15Min && jr <= kQ15Max);
    }
    std::printf("PASS: Juno Chorus\n");

    // SynthRegistry stability + output check across all active engines (0..7, 11)
    SynthRegistry synths;
    synths.InitAll(44100);
    const size_t active_indices[] = {0, 1, 2, 3, 4, 5, 6, 7, 11};
    for (size_t i : active_indices)
    {
        SynthEngine *s = synths.Get(i);
        assert(s != nullptr);
        s->Update({24000, 48000, 32000, true});
        s->Trigger();
        int32_t peak = 0;
        for (int n = 0; n < 2048; ++n)
        {
            const int32_t v = s->Process();
            assert(v >= kQ15Min && v <= kQ15Max);
            peak = std::max(peak, std::abs(v));
        }
        assert(peak > 1000);
        std::printf("PASS: Synth %s\n", s->GetTraits().name);
    }

    std::printf("All bunker_dsp tests passed.\n");
    return 0;
}
