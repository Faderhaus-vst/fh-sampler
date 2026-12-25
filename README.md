# FH Sampler

A sampler (VST3 instrument, Windows) by Faderhaus: load a song or loop, it detects key and tempo, chops it into 16 or 32 pads and you play them via MIDI.

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/Z6C22C3YPM)

![FH Sampler](docs/screenshot.png)

Part of [Faderhaus](https://github.com/Faderhaus-vst/faderhaus), the free open-source plugin suite. The easiest way to install it is the Faderhaus app.

## What it does

- **Load** a file by drag and drop or the folder button (WAV, AIFF, FLAC, OGG, MP3)
- **Key and BPM detection**, adjustable: search the tempo again in 50–100 / 75–150 / 100–200 / 150–300, own BPM with ½ and ×2, key with relative key and alternatives or chosen by hand
- **Waveform** coloured by frequency, bar grid with bar numbers, current bar, played part darkened, playhead. The bar grid always follows the original BPM of the file, so changing the project tempo never moves the bars
- **Auto-slice**: transients, grid, finds (distinct sounds, low to high), random. Drag the cut lines; hold **Ctrl** to snap to the nearest bar
- **16 or 32 pads**, starting at MIDI note 36 (C3 in FL Studio). Drag a pad onto another to swap them, right-click a pad for name, colour and MIDI note
- **Per pad**: level, filter, attack, release, pitch, tempo, reverse, keep tempo (time-stretch) or varispeed
- **Global**: key ±12 semitones, detune ±50 cents, tempo sync to the host, hold / one-shot / play on, poly / mono
- **Stems**: vocals, melody, bass, drums on or off for all pads. A quick separation is ready right away; the AI separation (Demucs v4 via demucs.cpp) runs in the background. Its model (about 84 MB) is downloaded once on the first click on a stem button, the result is cached per file
- **Drag pad as WAV** into your project or a folder

English by default, German can be set in the Faderhaus app.

## Build

Requirements: Windows 10/11, Visual Studio 2022 (Desktop development with C++), CMake 3.22 or newer, Git.

```
git clone --recursive https://github.com/Faderhaus-vst/fh-sampler.git
cd fh-sampler
cmake -S . -B build -A x64
cmake --build build --config Release
build\Release\PbSamplerTest.exe
```

`PbSamplerHostCheck.exe "<path>\FH Sampler.vst3"` loads the built plugin like a DAW. The AI separation needs a CPU with AVX2.

## Licences

AGPLv3 (see `LICENSE`). Third-party code and the AI model: see `NOTICE` (demucs.cpp and Demucs: MIT, Eigen: MPL 2.0, Signalsmith Stretch: MIT).
