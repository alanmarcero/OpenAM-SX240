# OpenAM-SX240

Hardware-level emulator of the 1984 SX-240 programmable polyphonic analog synthesizer with 24-voice polyphony (3 stacked 8-voice hardware boards enabled by default), packaged as a VST3, AU, CLAP, LV2, and Standalone instrument. Each board executes the original dual Intel P8031AH (MCS-51) Master and Slave firmware ROMs in lockstep at 12.000 MHz and drives a circuit-level model of the SYN-54 analog voice board and ST-17 triple-phase BBD ensemble directly from the Slave CPU's live 8253 PIT dividers, 48-channel sample-and-hold DAC, and hardware latches.

Unofficial hardware preservation project; independent software instrument.

![OpenAM-SX240 hardware panel](docs/screenshots/preview.png)

[Install plugins with OpenVST Manager](https://github.com/alanmarcero/alan-m-OpenVSTManager/releases/latest) | [All plugins at alanmarcero.com/plugins](https://alanmarcero.com/plugins)

## Bring your own ROM

No proprietary stock or Tauntek EPROM binaries are included in this repository. Supply your own legally dumped Master and Slave EPROM files:

| File | Description | Size |
|---|---|---|
| `sx240mst.bin` (`SX240MST.BIN`) | Master 8031 EPROM (Tauntek Enhanced or Stock 27128; 32 KB 27C256 with `0x4000` offset supported) | 16 KB (or 32 KB) |
| `sx240slv.bin` (`SX240SLV.BIN`) | Slave 8031 EPROM (2764; 32 KB 27C256 with `0x4000` offset supported) | 8 KB (or 32 KB) |
| `sx240mst_stock.bin` (`SX240MST_STOCK.BIN`, optional) | Original Stock 1984 SX-240 Master EPROM for live OS switching | 16 KB |
| `factpres.syx` (optional; also accepts `patches1.syx`) | 48-patch factory SysEx bank exposed as a read-only **SX-240 Factory** bank in the browser | 7,008 bytes |
| `factseq.syx` (optional) | 8-sequence factory SysEx dump auto-loaded into NVRAM on cold boot | 8,726 bytes |

On startup, OpenAM-SX240 automatically searches:

1. `<plugin_or_executable>/roms/` and `<plugin_or_executable>/`
2. `<cwd>/roms/`
3. `<Documents>/OpenAM-SX240/roms/`
4. `<Downloads>`

You can also load ROMs or `.syx` banks at runtime with the **LOAD ROM** and **LOAD SYX** buttons in the strip under the keyboard.

## Bundled preset bank

OpenAM-SX240 ships with **Alan M Bank A** ([presets/Alan_M_SX240_Bank_A.syx](presets/Alan_M_SX240_Bank_A.syx), see [presets/README.md](presets/README.md)) — 48 original user-authored patches by Alan Marcero (20 JP-08 + 28 SH-01A translations; 7,008 bytes, no proprietary firmware or factory presets). It is embedded in the plugin as a read-only bank at the top of the Patch & Bank Browser (clicking a patch loads it into the active slot without overwriting the other 47 slots), and automatically seeds NVRAM on fresh boot when no saved state is present (even if `factpres.syx` / `patches1.syx` is on disk, which remains accessible as a read-only **SX-240 Factory** bank).

## Emulated hardware architecture

| Subsystem | Emulated hardware | Implementation details |
|---|---|---|
| 24-voice stacked boards | 3x SX-240 boards (`3 x 8 = 24` voices, enabled by default) (`src/PluginProcessor.h/.cpp`) | Board 0 is primary (VFD, LEDs, front panel, NVRAM, MIDI Out/SysEx readback, sequencer/EXT CLOCK); Boards 1–2 mirror ROMs, patches, CCs, SysEx, pitch bend, mod wheel, Release Cancel, and panic, and route incoming MIDI notes least-busy / round-robin per channel (respecting Mono, Poly-4, Dual, and Split modes). Boards 1–2 sleep automatically when idle so single-voice loudness and <=8-voice CPU stay identical to 1 board. |
| Dual microcontrollers | 2x Intel P8031AH (MCS-51) @ 12.000 MHz per board (`emu/Cpu8051.h/.cpp`, `emu/Sx240Board.h/.cpp`) | Full 256-opcode cycle-accurate core, 128 B IRAM, bit-addressable SFRs, 2-level interrupts, Timers 0/1, and Mode 1 UART @ 31,250 bps (`TH1 = 0xFF`). Master (16 KB EPROM + 8 KB 6264 NVRAM) scans the 61-key matrix, 6x8 panel switches, Memory Protect switch, quadrature Data Entry wheel, and External Clock, drives the 8-char 16-seg VFD and LEDs, runs the 1,500-note polyphonic sequencer, handles MIDI In, and sends commands to Slave. Slave (8 KB EPROM + 2 KB SRAM) runs the 122.07 Hz LFO/modulation/portamento engine, digitizes Pitch Bend via 8-bit SAR ADC, programs 10x 8253 PITs, refreshes 48 S&H CVs, and drives MIDI Out. |
| Programmable timers | 10x Intel 8253 PITs (`0x1000..0x1027`, 30 counters) (`emu/Pit8253.h`) | Upper/Lower DCO footage prescalers (`/2`, `/4`, `/8`), 8x DCO-1 Mode 2 rate generators, 8x DCO-2 Mode 3 square generators, and 12x switched-capacitor ADSR clocks (Upper/Lower VCF and VCA A/D/R). |
| DAC and control latches | 10-bit DAC + 6x CD4051 muxes (`0x2000..0x202F`) + latches `0x2030`, `0x2038`, `0x3000` | Latches all 48 S&H CVs live: DCO-1 slope, per-voice SSM2044 cutoff/KCV/bender, 3-group VCF/VCA/PW CVs, Upper/Lower mix/noise/HPF/VCA levels, Split/Dual routing, Ensemble sends, DCO-2 enables, and 8-bit voice gates. |
| SYN-54 analog voice board | 8x DCO-1/DCO-2 + BRASS ring mod + 8x SSM2044 VCF + 16x ADSR + BA6110 VCA (`dsp/AnalogEngine.h/.cpp`, `dsp/Ssm2044Filter.h`) | Bowed-ramp DCO-1 (`3.99234 MHz` clock, 96-counts/oct slope DAC, PolyBLEP4 + PolyBLAMP2, analog comparator, CD4013 `/2` sub-osc), DCO-2 square + 2x-oversampled balanced CMOS BRASS ring modulator, 8x SSM2044 4-pole active-capacitor VCFs (2-iteration Newton-Raphson TPT at adaptive 2x/4x oversampling, 36.0 DAC counts/oct KCV, trimmed self-oscillation at Res 99), 16x switched-resistor ADSRs (`3.3 kOhm / 100 nF`, wrapping `0x0000 = 65536` for 21.6 s pads), ROHM BA6110 diode-linearized OTA VCAs, Upper/Lower ZDF OTA HPFs, and 2SC536 avalanche noise. |
| ST-17 analog ensemble | Triple-phase BBD chorus (`dsp/BbdEnsemble.h`) | Shared ST-17 board with clickless 8 ms Upper/Lower FET sends (`latch 0x2030` bits 7 & 6), Signetics NE571 compander with matched 2.8 kHz pre/de-emphasis, 2x-oversampled 3-pole Butterworth Sallen-Key anti-alias/reconstruction filters (~8.5 kHz), 3x Matsushita MN3009 256-stage BBDs clocked at 45-90 kHz, dual 3-phase CD4049 ring LFOs (0.66 Hz slow + 6.60 Hz fast at 0/120/240 deg), and ST-17 summing (`L = A + B`, `R = B + C`). |

## Front panel and DAW integration

![OpenAM-SX240 live parameter editing on the 16-segment VFD](docs/screenshots/param_edit.png)

- 8-character 16-segment crimson `IDENTIFIER` driven from Master ports `0x2600..0x2707`. Click the display to open the patch list.
- Upper deck laid out like the instrument: `OPENAM`, `VOLUME` and `LOWER` sliders, `PARAMETER CURSOR`, `INCREMENT` wheel, `FAST/VIEW`, `UPPER/LOWER`, front-panel `UNISON` module (`UNISON`, `MODE` with right-click Model/Body/Vintage calibration, `VOICES`, `DETUNE`, `SPREAD`), and the printed 2×21 parameter matrix on the upper right (tri-color LEDs from Master ports `0x2501..0x2506`). Click a cell, or move with the cursor keys and the wheel.
- Lower deck laid out like the instrument: horizontal `BENDER`, `LFO START` / `DISABLE`, `KEY MODE`, `LOWER`, `UPPER`, `BANK A–F`, `SEQUENCER`, `TONE/SEQ. MEMORY 1–8`, `MEMORY PROTECT`, `WRITE`, `TAPE`, `EXCHANGE`, `TUNE`, and the striped `SX-240` mark.
- Patch-naming legend and playable 61-key C2–C7 keyboard. ROM load, SysEx, firmware, clock sync, reboot, the parameter editor, scope, voice meters, and the extra mod slider sit in a strip under the keys, off the hardware face.
- Live firmware switching from the strip under the keyboard between **Tauntek Enhanced OS** (dual MIDI channels, full CC control across 40+ parameters, SysEx dump/load, step sequencer) and **Stock 1984 OS**.
- Full 8 KB battery-backed NVRAM persistence in DAW plugin state, DAW parameter automation paced through Tauntek CCs, optional DAW BPM -> hardware `CLKI` sync for the onboard sequencer, and `.syx` import/export.

## Hardware verification

Measured at 48 kHz unless noted:

| Subsystem / metric | Measured result |
|---|---|
| SSM2044 self-oscillation (`Res=99`, C3-C8) | +/-0.20 cents max error, 0.08 dB flatness, 0.22% THD |
| SSM2044 sub-oscillation margin (`Res=98`) | -96.2 dBFS noise-seeded peak (0.00 wake DC step) |
| SSM2044 slope and 2x/4x crossover | -12.1 dB @ `fc`, -24 dB/oct rolloff, clickless 2x <-> 4x sweep |
| DCO-1 bowed saw aliasing (`PolyBLEP4+BLAMP2`) | -79.0 dBc @ C5, -72.9 dBc @ C6, -66.5 dBc @ C7 |
| DCO-1 `PW=0` (`shDac=613`) / `Pulse=OFF` (`1023`) | -74 dBc even-harmonic rejection / -91.7 dBFS silence |
| Switched-resistor EG (`3.3 kOhm / 100 nF`) | 2.2 ms min attack (`N=6`), 158.4 ms @ 50, 21.6 s tau @ 99 (`N=65536`) |
| ST-17 3x MN3009 + NE571 ensemble | -0.4 dB unity match, 0.11 dB L/R balance, -78.1 dBc clock-alias floor |
| Multi-sample-rate invariance (44.1 / 48 / 88.2 / 96 kHz) | +/-0.05 cents SSM2044, +/-0.08 dB BBD, 158.4 ms EG decay |
| All 48 factory patches (`factpres.syx`) | 48 / 48 OK: 0 silent, 0 clipping (`maxPeak = 0.916`), 0 DC/NaN |
| Single-board CPU (Dual 8031 + 8 voices + BBD @ 48 kHz; Boards 1–2 sleep when idle) | ~12% single-core (`8.3x` realtime; 8.0% analog DSP, 1.8% idle) |

## Building from source

Requires CMake 3.22+ and a C11/C++17 compiler. Formats default to VST3, CLAP and Standalone, plus AU on macOS and LV2 on Linux (override via `-DSX240_FORMATS=...`; `-DOPENAM_BUILD_CLAP=OFF` skips CLAP). JUCE 8.0.9 is fetched from GitHub unless `-DSX240_JUCE_DIR=/path/to/JUCE` is set.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

On Windows with LLVM `clang-cl`, Ninja, and `xwin`:

```powershell
.\build.ps1
```

Outputs are written under `build/OpenAMSX240_artefacts/Release/` (`VST3/OpenAM-SX240.vst3`, `CLAP/OpenAM-SX240.clap`, `AU/OpenAM-SX240.component` on macOS, `LV2/OpenAM-SX240.lv2` on Linux, and `Standalone/OpenAM-SX240`).

### Running tests

```bash
./build/test_8051
./build/test_analog_circuits
./build/test_presets
./build/test_sx240_hw
```

- `test_8051` (no ROMs required): checks Intel 8031 ISA, flags, XRAM/MOVC, timers, interrupts, and 31,250 bps UART framing.
- `test_analog_circuits` (no ROMs required): checks SSM2044 5-octave tracking, 4-pole slope, passband drop, 7 kHz crossover, BA6110 VCA, ZDF OTA HPF, ST-17 ensemble, DCO-1 comparator, switched-resistor EG, 2x BRASS ring mod, and avalanche noise across 44.1/48/96 kHz.
- `test_presets` (no ROMs required): validates `presets/Alan_M_SX240_Bank_A.syx` (7,008 bytes, 48 frames, framing/nibble ranges, internal checksums `u[0x45]`, patch names, and NVRAM round-trip).
- `test_sx240_hw` (uses `roms/`): boots Master and Slave ROMs, checks VFD output (`*MOVIN*`, `*STRING*`), panel switches and quadrature wheel, MIDI Note On/Off, 440.0 Hz DCO-1 tuning, SAR ADC pitch bend, SSM2044 self-oscillation, ST-17 ensemble, Release Cancel pedal, and Stock 1984 ROM compatibility.

## License

Distributed under the **GNU Affero General Public License v3.0 (AGPL-3.0)** — see [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md).
