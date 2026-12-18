# OpenAM-SX240 Bundled Presets

Original user-authored patch bank by Alan Marcero, licensed under the repository [MIT License](../LICENSE). Contains patch parameter data only — no proprietary Kawai or Tauntek firmware, EPROM images, or factory presets are included.

## `Alan_M_SX240_Bank_A.syx`

- **Browser name:** `Alan M Bank A` (read-only)
- **Author:** Alan Marcero
- **Slots:** 48 (`A-1`..`F-8`)
- **Size:** 7,008 bytes (`48 x 146 B`)
- **SHA-256:** `06e28027f4c2711b071e5f2e7d58cf7db8ab02373c850a214c732d83f2f12d46`
- **Format:** Kawai SX-240 / Tauntek SysEx (`F0 40 7E 06 <slot: 0x00..0x2F> <140 lo-first nibbles> F7`), valid internal NVRAM checksum `u[0x45] = sum(u[0x00..0x44]) & 0xFF` on all 48 slots
- **Composition:** 20 JP-08 + 28 SH-01A translations from Alan Marcero's original banks (19 Bass, 9 Lead, 6 Synth, 11 Pad, 3 Pluck; 24 dB 4-pole low-pass, no active PWM/sync/cross-mod; ST-17 ensemble off by default for dry fidelity)

## Usage

- **In the plugin:** Embedded at build time and pinned as the read-only **Alan M Bank A** bank at the top of the Patch & Bank Browser. Clicking a patch loads that single patch into the active NVRAM slot without overwriting the other 47 slots. On fresh boot with no saved state, NVRAM is automatically seeded with `Alan_M_SX240_Bank_A.syx` (even when `factpres.syx` or `patches1.syx` is present on disk; the discovered factory bank remains available as a read-only **Kawai Factory** bank in the browser).
- **Full bank / hardware:** Load `Alan_M_SX240_Bank_A.syx` via **LOAD .SYX** in the top bar, or transmit it over 31,250 bps MIDI IN to a Tauntek-equipped Kawai SX-240 with **MEMORY PROTECT** released (~50 ms pacing per frame).

## Patch list

| Bank | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|
| **A** | `BA01A101` | `BA01A102` | `BA01A103` | `BA01A104` | `BA01A105` | `BA01A108` | `BA01A207` | `BA01A305` |
| **B** | `BA01A308` | `BA01A801` | `BA01A804` | `BA01A805` | `BA01A806` | `BA01A807` | `BAJP0802` | `BAJP0803` |
| **C** | `BAJP0804` | `BAJP0805` | `BAJP0808` | `LD01A303` | `LD01A506` | `LDJP0813` | `LDJP0814` | `LDJP0816` |
| **D** | `LDJP0820` | `LDJP0842` | `LDJP0844` | `LDJP0848` | `SY01A403` | `SY01A501` | `SY01A504` | `SY01A708` |
| **E** | `SYJP0809` | `SYJP0815` | `PD01A603` | `PD01A606` | `PD01A608` | `PD01A705` | `PD01A707` | `PD01A808` |
| **F** | `PDJP0837` | `PDJP0841` | `PDJP0843` | `PDJP0855` | `PDJP0856` | `PL01A406` | `PL01A407` | `PLJP0864` |
