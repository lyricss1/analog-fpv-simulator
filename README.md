# AnalogFPV Sim

Real-time software simulator of a 5.8 GHz analog FPV video link (`VTX -> RF channel -> VRX`) written in C++20.

Instead of faking analog noise with a VHS/shader overlay, it encodes each frame into a 1D PAL/NTSC CVBS waveform, FM-modulates it into complex IQ samples, passes it through a simulated 5.8 GHz radio channel, and decodes it back with HSYNC/VSYNC + color burst tracking.

## Screenshots (Test Card)

### Clean Link (25 mW, 120 m)
![Clean link](screenshots/gui_clean.png)

### Concrete / Wall Echoes (Multipath + Fading)
![Multipath echoes](screenshots/gui_multipath.png)

### Wideband Signal Jammer (EW Sweep)
![Signal jammer](screenshots/gui_jammer.png)

## How the pipeline works

1. **Input frame** (MP4/AVI/MKV, built-in Test Card, or Live Screen Capture) -> Rec.601 YUV (+ optional OSD burned in *before* RF modulation)
2. **CVBS Encoder** (`PAL 625` / `NTSC 525`): HSYNC (`-0.3 V`), VSYNC, back porch, color burst (`4.43 MHz` / `3.58 MHz`) and QAM chroma
3. **VTX**: video lowpass, CCIR 405-1 pre-emphasis, FM modulator -> complex IQ (`16–18 MS/s`)
4. **RF Channel**: FSPL by distance & frequency, walls/trees attenuation, rain/fog fading, EW sweep jammer, multipath reflections, 2nd drone VTX interference, detuning, AWGN
5. **VRX & Decoder**: 4th-order Butterworth IF filter, quadrature FM discriminator, de-emphasis, sync separator + flywheel PLL, burst PLL + PAL delay-line comb + color killer

Because it simulates actual FM + CVBS physics, artifacts like FM sparklies, horizontal tearing, color drop to B&W, dot crawl, and multipath ghosts emerge naturally from the signal.

## Features

- Standalone Windows GUI (`AnalogFPV_Sim.exe`) with zero Qt/heavy SDK dependencies
- Live **5.8 GHz RF Spectrum (FFT)** and **1-line CVBS oscilloscope**
- **Screen Live** + click-through fullscreen **Overlay (`F9`)** with adjustable opacity (`F10`) for Borderless Windowed games
- MP4 export (preserves original audio via `ffmpeg`) and raw complex float32 `.cf32` IQ export
- `vtx_cli.exe` for headless batch processing
- `vtx_sim.dll` + `engine/vtx_sim.h` C API for embedding into games or custom overlays

## Build & Run (Windows)

Requirements:
- `g++` (MSYS2 UCRT64 / MinGW-w64) with C++20
- `ffmpeg` and `ffprobe` in `PATH` (for opening/exporting video files; Test Card and Screen Live work without them)

```bat
build.bat
```

Outputs in `build\`:
- `build\AnalogFPV_Sim.exe` — desktop app & game overlay
- `build\vtx_cli.exe` — CLI converter / IQ dumper
- `build\vtx_sim.dll` — reusable DSP library

## Hotkeys (Overlay mode)

- `F9` — toggle click-through fullscreen overlay (works while in game)
- `F10` — cycle overlay opacity
- `ESC` — exit overlay
