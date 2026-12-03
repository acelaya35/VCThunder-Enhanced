# PC Hydro Thunder: reading Hydro.fsd (research tools)

The 2001 PC release of Hydro Thunder keeps its data in one archive, `Hydro.fsd`. These tools
read the player's own copy of it. Nothing from the game is in this folder, and nothing they
write may be committed.

## Hydro.fsd

- `FSD\x02`, then 0x800 entries of 16 bytes, then 0x8000 32-bit block offsets (0x28004 bytes).
- An entry: the hash of its upper-case path (`H:\ART\HT.R2`), its offset, its size, and its
  first block. The hash adds each byte, signed, shifted 0, 8, 16, 24, 0, ... bits, then the
  path's length. Entries are sorted by hash.
- First block 0: stored whole at the offset. Otherwise it is in 8 KiB blocks from the block
  table; a block whose packed size is 8 KiB or more is stored, and the rest are `EDL`-packed.
- `EDL`: a 12-byte header (`EDL`, a method byte, then sizes) and LSB-first bit-packed data.

## The tools

- `lift.py` turns the `EDL` decoder in the player's own `Hydro.exe` (0x46efa0 and what it
  calls, disassembled with `objdump -d -M intel` into `edl_all.txt`) into C that runs it
  instruction by instruction. Its output is the game's code, translated: it is made on the
  player's machine and never committed.
- `fsd.c` lists and extracts the archive with it, naming the entries whose paths the exe
  mentions (`H:\...`) and the rest by hash.

The arcade-compatible `HT.R2` inside holds Catacomb (course letter D, `HDTXTR1TRH0`) and Castle
Von Dandy (the arcade's Loop 3 slot, letter M), and the console-style select screens' art is in
the `.EGF` textures: `EGF\x04`, a format byte, the size, then 16-bit ARGB1555 texels.

## The select screens' art and layout

`.EGF`: `EGF\x04`, then a 32-bit word: bits 0..5 the format (bit 0 set: ARGB4444, clear:
ARGB1555), bits 6..15 the width / 32, bits 16..31 the height / 32; then the texels.

The boat select screen is drawn from a table in `Hydro.exe`'s data (at 0x4f28a4, 0x28 bytes a
record, to 0x4f31dc): a record whose first word points at a texture path starts that texture;
each following record is a sprite, `x, y, w, h` on a 640 x 480 screen, then `u, v, w, h` in the
texture, then -1. In order: the backdrop, the 13 boats (`boat_pics1`, `boat_pics2`), their 13
shadows (placed relative to each boat), the BONUS and EASY banners, the 13 names (one shown, at
y 312), the MEDIUM and HARD columns, the difficulty words (`diff`), and CHOOSE BOAT. The centre
frame is chosen by difficulty in code (0x465230: `boat_frame_easy` ... `_bonus`).

## The arcade's select screens (HYDRO.EXE)

`cvsyms.py HYDRO.EXE` lists the arcade executable's own CodeView (NB11) symbols: 7,469 named
functions and variables. Segment 1 is at 0x1006b0, 2 at 0x29cc40, 3 at 0x342e70.

- `_wpr_select_*` runs both select screens; 0x5bc9b0 is the stage (0 tracks, 2 boats).
- The boat items: 9 of 0x54 bytes at 0x5bc67c (the current one at 0x5bdc6c). +0 shown, +1
  highlighted, +3 which of the item's two boats, +4 the two boat ids (the second a secret
  boat), +8 its group, +0xa its place along the wheel (0..8), +0xc the boats' players,
  +0x44/+0x48 the wheel band. The track items: 0x4c bytes at 0x5bd8bc (current 0x5bdcb0).
- `_wpr_select_Init` loads all 13 boats into the select scene (`HWTBTS_TRH0`), and the centre
  preview's camera has a place for each of the 13 (0x1f2e58), so a bonus boat already shows there.
- `_wpr_select_Work` steps the current item along the wheel with the bounds 0 and 8 in code.
