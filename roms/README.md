# OpenAM-SX240 ROM Directory

Place your own Kawai SX-240 EPROM dumps here (they are ignored by git):

- `sx240mst.bin` — 16 KB Master 8031 EPROM (Tauntek enhanced firmware or stock Kawai 27128 dump)
- `sx240slv.bin` — 8 KB Slave 8031 EPROM (Tauntek or stock Kawai 2764 dump)
- `sx240mst_stock.bin` — (optional) 16 KB original stock Kawai Master EPROM for live firmware switching
- `factpres.syx` — (optional) 48-patch factory SysEx bank (auto-loaded into battery-backed NVRAM on cold boot)
- `factseq.syx` — (optional) 8-sequence factory SysEx dump

The plugin automatically searches:
1. `<repo>/roms/` (during development)
2. `<Documents>/OpenAM-SX240/roms/`
3. Next to the `.vst3` / executable bundle
4. `<UserProfile>/Downloads/` (including extracted zip folders or `.bin` files)

You can also load ROMs or `.syx` banks at any time using the **ROM** and **SYSEX** buttons in the top bar.
