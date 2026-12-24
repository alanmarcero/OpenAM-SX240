# OpenAM-SX240 changes

## 0.3.3
- A note-off that the host sends in an empty (zero-sample) block now ends the note, and a note held back that way is dropped when the host bypasses the plugin instead of replaying as a stuck voice.
- Report a 165 s tail, which covers the longest VCA release, so offline bounces keep the whole release.
- Right-clicking a parameter no longer moves its slider, the volume slider menus open at the slider, and the ANALOG quick menu has Lock and MIDI CC items.
- Switch parameters restore as fully on or off after a session load, undo or an A/B switch.
- The LIM button stays lit only while the limiter is on.
- The A>B button is wide enough for its label in the Windows default font, and the VCA EG label no longer sits on the VCA frame line.
- Standalone crash recovery checks the settings file the app writes, and validator runs no longer overwrite the last-session file.
- The Guide tab, roms/README.md and the README match what the plugin loads and builds, including the CLAP format.
