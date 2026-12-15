# OpenAM-SX240

A 1:1 hardware-level VST3 / Standalone emulator of the **1984 Kawai SX-240** 8-voice programmable polyphonic analog synthesizer.

Instead of approximating the synth's behavior in high-level code, **OpenAM-SX240** executes the original dual **Intel 8031 (MCS-51)** Master and Slave microcontroller firmware ROMs in lockstep at **12.000 MHz** and drives a component-level replication of the analog voice and ensemble boards directly from the Slave CPU's live 8253 PIT dividers, 48-channel sample-and-hold DAC, and hardware latches.

Unofficial: not made, endorsed, or supported by Kawai Musical Instruments.

![OpenAM-SX240 hardware panel running *STRING* on Bank A-2](docs/screenshots/preview.png)

## Hardware Architecture Emulated

### Digital Control Board (1:1 Emulated Silicon)
- **Dual Intel P8031AH (MCS-51) CPUs @ 12.000 MHz** (`emu/Cpu8051.h/.cpp`):
  - Full 256-opcode cycle-accurate instruction set, 128B internal RAM, bit-addressable SFRs, 2-level priority interrupts, Timers 0/1, and Mode 1 UART @ **31,250 bps** (`TH1 = 0xFF`).
  - **Master 8031** (16 KB EPROM, 8 KB battery-backed `6264` NVRAM at `0x0000..0x1FFF`): scans the 61-key keyboard matrix (`0x2108..0x210F`), 6×8 front-panel switch matrix & Memory Protect switch (`0x2100..0x2105`), quadrature Data Entry wheel (`P3.4/T0`, `P3.5/T1`), External Sequencer Clock (`P3.3/INT1`), drives the 8-character 16-segment VFD display (`0x2600..0x2707`) and LED matrices (`0x2400..0x2507`), runs the 1,500-note polyphonic sequencer, handles MIDI In (`RXD`), and transmits commands to the Slave over its hardware UART (`TXD`).
  - **Slave 8031** (8 KB EPROM, 2 KB SRAM at `0x0000..0x07FF`): receives Master commands on `RXD`, runs the 122.07 Hz (`TH0 = 0xE0`) LFO/modulation/portamento engine, digitizes the analog Pitch Bender via its own 8-bit successive-approximation ADC routine using the shared 10-bit DAC and `P3.2 (INT0)` comparator, drives 10× Intel 8253 PITs, refreshes all 48 sample-and-hold analog CVs, and drives MIDI Out (`TXD`).
- **10 × Intel 8253 Programmable Interval Timers (`0x1000..0x1027`, 30 counters)** (`emu/Pit8253.h`):
  - `0x1000` / `0x1001`: Upper & Lower DCO footage prescalers (`/2` = 4', `/4` = 8', `/8` = 16').
  - 8 × **DCO-1** Mode 2 rate generators (`0x1002, 05, 08, 0A, 0D, 10, 12, 15`).
  - 8 × **DCO-2** Mode 3 square-wave generators (`0x1004, 06, 09, 0C, 0E, 11, 14, 16`).
  - 12 × **Switched-Capacitor ADSR clocks** (`0x1018..0x1026` — Upper & Lower VCF/VCA Attack, Decay, Release).
- **10-bit DAC (`P1` + `T0` + `T1`) + 6 × CD4051 Multiplexers (`0x2000..0x202F`)**:
  - All 48 sample-and-hold CVs latched live: DCO-1 ramp slope, per-voice SSM2044 cutoff + KCV + bender, 3-group (Voices 0–3, 4–5, 6–7) VCF LFO/EG/Sustain/Resonance/PW-PWM/VCA-Sustain, Upper/Lower Saw/Sub/Brass/Noise/HPF/VCA-Level, and Split/Dual bus routing.
- **Digital Control Latches**: `0x2030` (Upper/Lower Ensemble & mux address), `0x2038` (3-group DCO-2 enables & Group B Upper/Lower bus switch), `0x3000` (8-bit voice gate latch).

### Analog Voice & Effects Boards (Circuit-Level DSP)
- **8 Independent Analog Voices — SYN-54 Voice Board (`dsp/AnalogEngine.h/.cpp`)**:
  - **DCO-1 Ramp Core & Bowed-Ramp Comparator**: Driven directly by Slave's live 8253 Mode 2 dividers (`3.99234 MHz` VCO master clock calibrated to A4 = 440.0 Hz) and live **96-counts/octave exponential Slope Compensation DAC** (`shDac[0..7]`), modeling the bowed RC integrator ramp band-limited with **4th-order cubic B-spline PolyBLEP4 + PolyBLAMP2** (`-72.9 dBc` worst alias at C6, `-79.0 dBc` at C5), physical analog comparator (`shDac[0x20..0x22]`, exact `PW=0` midpoint `613` → `-74 dBc` even-harmonic rejection, `Pulse=OFF` pinned cleanly to `+1.0` rail → `< -91 dBFS` through the `0.47 µF` AC-coupling cap), finite `2SC536` ultrasonic reset rolloff (~16.5 kHz), and phase-locked `CD4013` `/2` Sub-Oscillator.
  - **DCO-2 & 2× Anti-Aliased BRASS Ring Modulator**: Band-limited Mode 3 50% square wave (`latch 0x2038` bits 0–2) plus a **2×-oversampled balanced CMOS ring modulator** (`DCO-1 × DCO-2`) with 2-pole anti-alias filtering and `0.1 µF` (~22 Hz) AC coupling to reject sub-sonic `f2 - f1` beat throb on unison brass/strings while rendering crisp clangorous sidebands on `VIBES`, `HARPSICD`, `CHIME`, and `SPACE`.
  - **8 × SSM2044 4-Pole Active-Capacitor VCF (`dsp/Ssm2044Filter.h`, US Patent 4,404,529)**: Time-varying derivative-state Trapezoidal Integration (TPT) solved via a **2-iteration Newton-Raphson implicit solver** with closed-form sparse 4×4 Jacobian and adaptive 2×/4× oversampling (100% clickless across the 7 kHz crossover). Models Dave Rossum's tight `±52 mV` (`2·V_T`) quiescent-zeroed asymmetric input/Q differential pair (`tanh(x + δ) - tanh(δ)` — authentic 1984 emitter-mismatch 2nd-harmonic warmth with exact `0.00` wake-from-idle DC step) vs wider internal active-capacitor mirror headroom, authentic `-10 dB` passband attenuation at high Q, exact `36.0 DAC counts/octave` KCV tracking, and factory-trimmed Pin 2 resonance (`Res 98` = dead silent `-96.2 dBFS`, `Res 99` = `0.22% THD` pure sine tracking within **±0.20 cents** across 5 octaves).
  - **16 × Switched-Resistor ADSR Envelopes (`8253 Mode 2 + CD4066 + 3.3 kΩ / 100 nF + TL082 + NJM4558`)**: Driven directly by the 12 hardware 8253 EG divisors (`N = 6 .. 65536`, `τ = 0.33 ms × N`, honoring the `0x0000 = 65536` wrap for ~21.6 s glacial pads) with fixed-rail (`+15 V`) attack charging into the `NJM4558` peak comparator (`shDac[0x13..0x15]`) and 2-pole `3.2 ms` S&H RC de-zippering (`< -52 dBc` @ 122 Hz LFO step rate).
  - **ROHM BA6110 Linearized-Diode OTA VCAs & ZDF OTA HPFs**: Monotonic 4th-order Pin 5 diode-linearized OTA transfer curve (`x / (1 + 0.18·x⁴)^(1/4)`, canceling 3rd-order distortion at nominal levels), Upper/Lower ZDF 1-pole OTA HPFs driven by Slave's exponential `0x1B71` DAC table (`0x2B/0x2C`), sample-rate-invariant reverse-biased `2SC536` avalanche noise, and a high-headroom `NJM4558` master output stage.
- **ST-17 Triple-Phase Analog BBD Ensemble (`dsp/BbdEnsemble.h`)**:
  - Single shared physical ST-17 board with clickless 8 ms Upper/Lower FET routing sends (`latch 0x2030` bits 7 & 6), **Signetics NE571** feedback 2:1 compressor + phase-independent feedforward 1:2 expander (`R1 = 10 kΩ, C_rect = 1 µF`) with matched 2.8 kHz pre-/de-emphasis (`±0.4 dB` unity-gain match across 24 dB range), **2×-oversampled 3-pole Butterworth Sallen-Key** anti-aliasing & reconstruction filters (~8.5 kHz), **3 × Matsushita MN3009** 256-stage discrete charge-transfer shift registers clocked by discrete `2SA564` VCOs (45–90 kHz, continuous-time boxcar staircase readout crushing clock aliases to `-78 dBc`), dual 3-phase `CD4049` ring LFOs (**0.66 Hz** slow + **6.60 Hz** fast at 0°/120°/240°), and exact ST-17 stereo summing (`Left = A + B`, `Right = B + C`).

### Measured Circuit & Performance Verification (48 kHz)
| Subsystem / Metric | Measured Result |
|---|---|
| SSM2044 Self-Oscillation (`Res=99`, C3–C8) | **±0.20 cents** max error, **0.08 dB** flatness, **0.22% THD** |
| SSM2044 Sub-Oscillation Margin (`Res=98`) | **-96.2 dBFS** noise-seeded peak (zero false oscillation, `0.00` wake DC step) |
| SSM2044 Slope & Crossover Continuity | Exact **-12.1 dB** @ `fc`, **-24 dB/oct** rolloff, clickless 2×↔4× sweep |
| DCO-1 Bowed Saw Aliasing (`PolyBLEP4+BLAMP2`) | **-79.0 dBc** @ C5, **-72.9 dBc** @ C6, **-66.5 dBc** @ C7 |
| DCO-1 `PW=0` (`shDac=613`) / `Pulse=OFF` (`1023`) | **-74 dBc** even-harmonic rejection / **-91.7 dBFS** silence |
| Switched-Resistor EG (`3.3 kΩ / 100 nF`) | **2.2 ms** min attack (`N=6`), **158.4 ms** @ `50`, **21.6 s** τ @ `99` (`N=65536`) |
| ST-17 3× MN3009 + NE571 Ensemble | **-0.4 dB** unity match, **0.11 dB** L/R balance, **-78.1 dBc** clock-alias floor |
| Multi-Sample-Rate Invariance (44.1 / 48 / 88.2 / 96 kHz) | **±0.05 cents** SSM2044, **±0.08 dB** BBD, exact **158.4 ms** EG decay |
| All 48 Factory Patches (`factpres.syx`) | **48 / 48 OK** — 0 silent, 0 clipping (`maxPeak = 0.916`), 0 DC/NaN |
| Full-Load CPU (Dual 8031 + 8 Voices + BBD @ 48 kHz) | **~12% single-core** (8.3× realtime; 8.0% analog DSP only, 1.8% idle) |

## Front Panel & Parameter Editing

![OpenAM-SX240 live parameter editing on the 16-segment VFD](docs/screenshots/param_edit.png)

- **True 16-Segment VFD Display**: Every single phosphor segment is rendered directly from Master CPU's `0x2600..0x2707` ports. Click the display to open a 48-patch Bank A–F browser.
- **2 × 21 Parameter Matrix**: Every red LED is driven live by Master CPU's `0x2501..0x2506` ports. Click any parameter cell to jump directly to it, or use the hardware `<`, `^/v`, `>`, and `FAST` buttons + machined **Data Entry** wheel (drag or mouse wheel).
- **Dual Firmware Support**: Switch seamlessly between **Tauntek Enhanced OS** (dual MIDI channels, full CC control for all 40+ parameters, SysEx dump/load, step sequencer) and **Stock 1984 Kawai OS** from the top bar.
- **DAW Integration**: Full 8 KB battery-backed NVRAM persistence in plugin state, DAW parameter automation routed through Tauntek CCs, optional DAW BPM → hardware `CLKI` sync for the onboard sequencer, SysEx `.syx` import/export, and an interactive 61-key C2–C7 keyboard (mouse & QWERTY playable).

## ROM Files

Original Kawai / Tauntek EPROM binaries are **not** included in this repository. Place your own EPROM dumps in `roms/` (or `<Documents>/OpenAM-SX240/roms/`):

| File | Description | Size |
|---|---|---|
| `sx240mst.bin` | Master 8031 EPROM (Tauntek or Stock 27128; 32 KB 27C256 with `0x4000` offset also supported) | 16 KB (or 32 KB) |
| `sx240slv.bin` | Slave 8031 EPROM (2764; 32 KB 27C256 with `0x4000` offset also supported) | 8 KB (or 32 KB) |
| `sx240mst_stock.bin` | *(Optional)* Original Stock Kawai Master EPROM for live OS switching | 16 KB |
| `factpres.syx` | *(Optional)* 48-patch factory SysEx bank auto-loaded into NVRAM on cold boot | 7,008 bytes |
| `factseq.syx` | *(Optional)* 8-sequence factory SysEx dump | 8,726 bytes |

You can also load ROMs or `.syx` banks at runtime with the **LOAD ROM** and **LOAD .SYX** buttons.

## Building from Source

Requires CMake 3.22+ and a C++17 compiler (JUCE 8.0.9 is fetched automatically if `-DSX240_JUCE_DIR` is not provided).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

On Windows with LLVM `clang-cl` + Ninja + `xwin`:

```powershell
.\build.ps1
```

### Running Hardware, Circuit & CPU Verification Tests

```powershell
.\build\test_8051.exe
.\build\test_analog_circuits.exe
.\build\test_sx240_hw.exe
```

- `test_8051` *(no ROMs required)*: verifies the Intel 8031 ISA, flags, XRAM/MOVC, timers, interrupts, and 31,250 bps UART framing.
- `test_analog_circuits` *(no ROMs required)*: verifies the circuit-level analog DSP across 44.1 / 48 / 96 kHz — SSM2044 5-octave 1V/oct tracking, 4-pole slope, passband drop, clickless 7 kHz crossover, ROHM BA6110 monotonic linearity, ZDF OTA HPF, ST-17 3× MN3009 + NE571 unity gain, L/R balance, aliasing floor & bypass flush, DCO-1 comparator `PW=0`/`Pulse=OFF`, `3.3 kΩ / 100 nF` switched-resistor EG timing, 2× BRASS ring modulator, and avalanche noise invariance.
- `test_sx240_hw` *(uses `roms/`)*: boots the real Master & Slave ROMs, verifies VFD output (`*MOVIN*`, `*STRING*`), front-panel buttons and quadrature wheel, MIDI Note On/Off, exact 440.0 Hz DCO1 tuning, Slave SAR ADC pitch bending, SSM2044 self-oscillation at Resonance 99, ST-17 BBD Ensemble stereo output, Master P1.6 Release Cancel pedal, and Stock 1984 ROM compatibility.

## License

MIT License — see [LICENSE](LICENSE).
