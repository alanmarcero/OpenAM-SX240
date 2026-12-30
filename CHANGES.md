# OpenAM-SX240 changes

## 0.3.9
- Added top-level `MIDI Learn` / `Cancel MIDI Learn` and `MIDI Unlearn (CC N)` items to every parameter right-click menu (front-panel faders, all 26 APVTS-backed parameter matrix cells, Analog Unison controls, and the `PARAMS` overlay), plus an in-editor MIDI Learn status and confirmation banner (Esc or click to cancel) and live hover-bar learn status.
- Guarded Channel Mode Messages (CC 120-127) so DAW transport stop never hijacks armed MIDI Learn, and wired all 7 Analog Unison parameters through live `MidiCcMapping` reads in both DSP and UI.

## 0.3.8
- Switched Windows builds to `ClangCL` (`/O2 /clang:-O3`), added `8051` direct XRAM fast-memory paths on both Master and Slave `8031` cores, and removed `boardMutex_` locking and per-tick vector allocation from the 30 Hz UI timer.

## 0.3.7
- Displayed the plugin version (`v0.3.7`) in the bottom-right corner of the hover bar, clear of hover text and the resize grip.

## 0.3.6
- Raised polyphony to 24 voices by stacking 3 hardware-level `Sx240Board` + `AnalogEngine` boards (`3 x 8 = 24` voices) enabled by default, with least-busy / round-robin per-channel routing, exact `(channel, note) -> board` Note Off tracking, Mono/Poly-4/Dual/Split mode handling, and automatic idle sleep on Boards 1–2 to keep idle CPU and single-voice loudness identical to 1 board.
- Excluded `python`/`python3*`/`pythonw` helper processes from writing `LastSessionState`.
- Added strictness-8 Windows `pluginval` validation and explicit `Release\VST3\*.vst3` binary verification before validation and zip packaging in CI.

## 0.3.5
- Wired the emulated 8031 `TAPE ENABLE` LED, removed the unused `FAST VIEW` LED slit, and decoded VFD quote and symbol characters accurately in hover readouts.
- Direct value entry parses formatted parameter text, popup menus anchor to their target controls, and widened the `A>B` toolbar button.
- Released off-keybed glissando mouse notes and keyboard-hide performance inputs cleanly, and cleared active MIDI CC overrides on default reset.

## 0.3.4
- The panel draws at the screen's pixel density. Labels stay sharp at the default 1280x650 size and at every display scale, where letters lost pixel columns or turned blocky before.
- The patch-naming legend sits over the key that enters each character, and SPACE, CLEAR and BACK sit over their keys. A name typed from the legend no longer gets the wrong character, and the keys under SPACE no longer clear the name.
- Patch names show the symbols that the naming keys enter ([ ] " $ % & < >) in the program list and the patch menu, where they showed as spaces before.
- DCO2 Coarse and Fine show the offsets that the instrument's display shows (-49 to +50, 0 at the centre) in the host and in the parameter editor.
- Hover names tell apart matrix cells and switches that share silk text, for example VCF LFO and VCA LFO, LOWER HOLD and UPPER HOLD, and the three cursor keys.
- Right-click and Alt-click on a toolbar button or the master volume do nothing. Before, they ran the button, moved the volume to the pointer or reset it to 0 dB.

## 0.3.3
- A note-off that the host sends in an empty (zero-sample) block now ends the note, and a note held back that way is dropped when the host bypasses the plugin instead of replaying as a stuck voice.
- Report a 165 s tail, which covers the longest VCA release, so offline bounces keep the whole release.
- Right-clicking a parameter no longer moves its slider, the volume slider menus open at the slider, and the ANALOG quick menu has Lock and MIDI CC items.
- Switch parameters restore as fully on or off after a session load, undo or an A/B switch.
- The LIM button stays lit only while the limiter is on.
- The A>B button is wide enough for its label in the Windows default font, and the VCA EG label no longer sits on the VCA frame line.
- Standalone crash recovery checks the settings file the app writes, and validator runs no longer overwrite the last-session file.
- The Guide tab, roms/README.md and the README match what the plugin loads and builds, including the CLAP format.
