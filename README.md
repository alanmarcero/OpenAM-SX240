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

### Analog Voice & Effects Boards (Component-Level DSP)
- **8 Independent Analog Voices (`dsp/AnalogEngine.h/.cpp`)**:
  - **DCO-1**: Band-limited PolyBLEP sawtooth ramp-core driven by live 8253 Mode 2 dividers (`3.99234 MHz` VCO master clock calibrated to A4 = 440.0 Hz), analog comparator PW/PWM directly from S&H channels `0x20..0x22`, and phase-locked `/2` flip-flop Sub-Oscillator.
  - **DCO-2 & BRASS**: Band-limited Mode 3 50% square wave (`latch 0x2038` bits 0–2) plus the SX-240's **BRASS** ring modulator (`DCO-1 × DCO-2`) for both thick detuned brass/strings and metallic bell/vibe/chime tones.
  - **8 × SSM2044 4-Pole Resonant Low-Pass VCF (`dsp/Ssm2044Filter.h`)**: 2× oversampled zero-delay-feedback (ZDF) nonlinear OTA cascade with differential-pair `tanh` saturation in all 4 poles, exact `36.0 DAC counts / octave` exponential KCV tracking, and Pin 2 resonance calibrated to the factory trim spec (`Res 98` = threshold of oscillation, `Res 99` = clean pure-sine self-oscillation).
  - **16 × Hardware Switched-Capacitor ADSR Envelopes**: RC charging/discharging curves clocked directly by the 12 8253 EG dividers and `0x3000` gate latch.
  - **Upper & Lower Linear-OTA HPFs & Bus VCAs**: Driven directly by Slave's linearized exponential HPF DAC (`0x2B/0x2C`) and VCA LFO-modulated level (`0x2D/0x2E`).
- **ST-17 Triple-Phase Analog BBD Ensemble (`dsp/BbdEnsemble.h`)**:
  - Replicates **3 × Matsushita MN3009** 256-stage Bucket-Brigade Device delay lines with **NE571** 2:1 / 1:2 analog companding, ~8.8 kHz anti-aliasing & reconstruction filtering, dual-rate 3-phase (0° / 120° / 240°) slow + fast LFO clock modulation, and independent Upper/Lower bus routing.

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

### Running Hardware & CPU Verification Tests

```powershell
.\build\test_8051.exe
.\build\test_sx240_hw.exe
```

`test_8051` verifies the Intel 8031 ISA, flags, XRAM/MOVC, timers, interrupts, and 31,250 bps UART framing.
`test_sx240_hw` boots the real Master & Slave ROMs, verifies VFD output (`*MOVIN*`, `*STRING*`), front-panel buttons and quadrature wheel, MIDI Note On/Off, exact 440.0 Hz DCO1 tuning, Slave SAR ADC pitch bending, SSM2044 self-oscillation at Resonance 99, ST-17 BBD Ensemble stereo output, and Stock 1984 ROM compatibility.

## License

MIT License — see [LICENSE](LICENSE).
