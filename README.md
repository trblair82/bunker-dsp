# Bunker DSP

Pure C++17 fixed-point (`Q15` / `Q32`) DSP library powering AD Harmonics' **Bunker** firmwares (**Artificer** and **FX Mage**) for RP2040 / RP2350 (zero-heap on embedded targets), with hardware-agnostic platform headers ([`DspPlatform.hpp`](dsp_core/DspPlatform.hpp)) for host builds and testing.

- **Web Patcher & HUD:** [ad-harmonics.com/bunker](https://ad-harmonics.com/bunker/) · [trblair82/bunker](https://github.com/trblair82/bunker)

## Contents (`dsp_core/`)

### Synth Engines (`dsp_core/engines/`, `SynthRegistry.hpp`)
- `Acid303Engine` — TB-303 style acid bassline synth
- `Dx7FmEngine` — multi-operator FM synth
- `WestCoastFoldEngine` — wavefolder synth
- `SupersawChordEngine` — detuned supersaw chord engine
- `KarplusStringEngine` — plucked string physical model
- `PhaseDistortionEngine` — CZ-style phase distortion
- `ModalBellEngine` — resonant modal bell/percussion
- `NoisePercEngine` — noise & percussive synthesis
- `GranularCloudEngine` — granular cloud synthesizer

### Effects (`dsp_core/effects/`)
- `GloomclockEffect` — dying-quartz clock repeater / bit-rot delay
- `DarkReverbEffect` — Voidverb (`VV-33`) stereo reverb
- `TapeDelayEffect` — tape delay with wow/flutter & saturation
- `JunoChorusEffect` — BBD-style stereo chorus

### Filters (`dsp_core/filters/`, `FilterBank.hpp`)
- `SvfFilter` — state-variable filter
- `LadderFilter` — 4-pole ladder filter
- `WaspFilter` — Wasp-style dual-mode filter
- `SteinerFilter` — Steiner-Parker style filter
- `FormantFilter` — vowel formant filter

## CMake Integration

`CMakeLists.txt` defines an `INTERFACE` target `dsp_core` (with all symbols living in the C++ `bunker_dsp` namespace):

```cmake
add_subdirectory(path/to/bunker-dsp)
target_link_libraries(your_target PRIVATE dsp_core)
```

Host build:

```bash
cmake -S . -B build
cmake --build build
```

### Legacy Build Macros

For compatibility with existing firmware CMake definitions, the following optional preprocessor macros keep their legacy `CITADEL_*` names: `CITADEL_SYNTH_FASTCODE`, `CITADEL_JUNO_FASTCODE`, `CITADEL_NO_LOCAL_CHORUS_BUF`, and `CITADEL_EXCLUDE_FORMANT_FILTER`.

## License

MIT — see [LICENSE](LICENSE).
