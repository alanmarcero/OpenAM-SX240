# OpenAM-SX240 ROM Directory

Place your own SX-240 EPROM dumps here (they are ignored by git):

- `sx240mst.bin` — 16 KB Master 8031 EPROM (Tauntek enhanced firmware or stock 1984 27128 dump)
- `sx240slv.bin` — 8 KB Slave 8031 EPROM (Tauntek or stock 1984 2764 dump)
- `sx240mst_stock.bin` — (optional) 16 KB original stock 1984 Master EPROM for live firmware switching
- `factpres.syx` — (optional) 48-patch factory SysEx bank (shown as the read-only **SX-240 Factory** bank in the patch browser; the bundled Alan M Bank A seeds NVRAM on cold boot)
- `factseq.syx` — (optional) 8-sequence factory SysEx dump

The plugin automatically searches:
1. `<plugin_or_executable>/roms/` and `<plugin_or_executable>/`
2. `<cwd>/roms/`
3. `<Documents>/OpenAM-SX240/roms/`
4. `<Downloads>`

You can also load ROMs or `.syx` banks at any time with the **LOAD ROM** and **LOAD SYX** buttons in the strip under the keyboard.
