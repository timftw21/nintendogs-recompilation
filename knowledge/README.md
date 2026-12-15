# knowledge/

Facts about the supported build, Nintendogs: Best Friends (USA, game code
AD5E, ROM version 0), read from the verified ROM. `nintendogs-tool extract`
and `nintendogs-tool census` regenerate every data file here except `hints/`
and `platform-bindings.tsv`; do not edit them by hand. The output is
deterministic, so a diff shows exactly what changed. Two files are written by
hand, each row with its evidence: `hints/recompiler_hints.tsv` (facts the
recompiler cannot derive) and `platform-bindings.tsv` (hardware registers or
SWIs that are ignored on purpose).

| File | Contents |
|---|---|
| `supported_target.json` | the ROM (size, SHA-256, CRC-32, used area), header and its CRCs, both binaries (load layout, module parameters, autoload blocks, the images they become), the 30 ARM9 overlays, NitroFS summary, banner |
| `nitrofs_index.tsv` | every named NitroFS file: id, path, ROM offset, size, SHA-256, first bytes |
| `census.json` | census summary: instructions, functions, SWIs, I/O registers, CP15, jump tables, anomalies; assets, textures, sound |
| `instruction_mnemonics.tsv` | reachable instructions by mnemonic, per CPU and state (LLVM's ARM946E-S and ARM7TDMI decoding; overlays apart) |
| `instruction_forms.tsv` | the same by operand form, e.g. `ldr r, [pc, #]`; `<c>` marks a conditional form |
| `functions.tsv` | every function entry found, its state and how it was found (entry, call, pointer, ...) |
| `code_coverage.tsv` | per image: bytes reached as ARM and Thumb code, literal pools, tables, and the rest |
| `swi_sites.tsv` | every reachable SWI and the BIOS function it calls |
| `io_registers.tsv` | I/O registers reached through constant addresses: loads, stores, widths, first site |
| `cp15_operations.tsv` | the ARM9's CP15 operations and their meaning |
| `jump_tables.tsv` | jump tables bounded by a compare |
| `overlay_references.tsv` | references into the shared overlay region from outside it, and which overlays they can mean |
| `unresolved_transfers.tsv` | indirect calls and branches with no proven target: step 2's queue |
| `code_anomalies.tsv` | words reached that are not instructions, ARM/Thumb or code/data conflicts, targets outside every image, LLVM disagreements (all empty for this build) |
| `asset_extensions.tsv`, `asset_directories.tsv`, `asset_magics.tsv` | NitroFS file types, sizes and magic numbers, inside NARC archives and LZ77 streams too |
| `texture_formats.tsv` | texture formats and sizes in every NitroSystem model and texture file (standalone and in archives) |
| `sound_archive.tsv` | the SDAT sound archive: records, wave formats and sample rates, archived sequences |
| `messages.tsv` | the BMG message files: encoding and message counts |
| `hints/recompiler_hints.tsv` | hand-written: facts the recompiler cannot derive, with evidence |
| `platform-bindings.tsv` | hand-written: registers or SWIs ignored on purpose, with evidence |

## How the code census works

Reachability starts at both CPUs' entry points and autoload hooks and follows
direct branches and calls, PC-relative literal branches (`LDR PC, =x`), jump
tables bounded by a `CMP` (`ADDLS PC, PC, Rn, LSL #2`), and registers a
block-local constant pass proves (`LDR Rn, =x; BX Rn`, the IRQ vector stores).
Function pointers in literal pools and data count when the target pushes LR and
decodes cleanly. All overlays share one address, so a reference into that
region from outside it is judged against every overlay: strong evidence (a push
of LR) first, then calls to code that follows a return, once literal pools found
meanwhile can rule them out. The instruction text comes from LLVM-C, an
independent decoder, with one documented exception below; the recompiler's own
decoder (`src/recompiler/arm_decode.cpp`) classifies control flow and must agree
with it on every reached word. Nothing executes guest code.

## Findings from step 1 (2026-12-14)

- **The ROM** is the full 256 Mbit dump (33,554,432 bytes, SHA-256
  `64daa8c4…f941dc`); the used area ends at 0x1BDEC00 and the rest is 0xFF. A
  trimmed copy is accepted by the used area's hash. Header CRC 0x0451 and logo
  CRC 0xCF56 check out. The secure area is stored decrypted, so no BIOS key
  table is needed. All 30 overlays unpack to the sizes their table gives.
- **ARM9:** 730,324 bytes, BLZ-packed to its end, unpacking to 1,393,368. The
  module parameters (+0xB00) give SDK version word 0x02017530 (major 2, minor
  1, release step 30000). Its static part is 0x02000000-0x0214CBE0, followed by
  BSS up to 0x0215A0C0. Autoloads: 27,392 bytes of code to ITCM at 0x01FF8000
  and 3,040 bytes of data to DTCM at 0x027C0000. The IRQ handler lives in ITCM
  (0x01FFDC94), installed at the top of DTCM by the static code at 0x020008C0.
- **ARM7:** almost nothing runs where it is loaded. Its module parameters
  (0x02380158) have six words, no SDK version and no nitrocode; the 368-byte
  startup code at 0x02380000 copies two blocks: 64,136 bytes to 0x037F8000
  (shared and ARM7 WRAM, BSS 14,180) and 95,000 bytes to 0x027E0000 (main RAM,
  BSS 6,328). Two IRQ handlers are installed: 0x037FB458 by the startup code and
  0x0380646C later.
- **Overlays:** all 30 load at 0x0215A0C0, so at most one is resident. None has
  static initialisers (each table holds only its terminator). Every overlay
  begins with a function at 0x0215A0C0, which static data names as an entry
  point (24 overlays). The static code also calls overlays directly: 211 direct
  calls and 1,589 pointers reach 1,570 addresses in the region; 1,542 of them
  fit exactly one overlay, 27 fit two and only 0x0215A0C0 fits many. Step 2
  needs the resident overlay to dispatch these (DESIGN.txt section 2).
- **Instructions:** 445,880 reachable instructions: ARM9 286,566 (static and
  ITCM), overlays 123,351 and ARM7 35,963. The code is ARM-state almost
  entirely: 115 Thumb instructions on the ARM9 (the startup code's BIOS veneers
  and ITCM) and 22 on the ARM7 (its SWI veneers). 69 mnemonics, 658 forms.
- **Compiler habits:** 3,262 `SWPB`/`SWP` instructions, most of them used as
  byte stores whose loaded value is dead; the recompiler translates them as the
  load and store they are. 2,915 `MLA`, 2,269 `MUL` and 2,110 `SMULL`. Of the
  ARMv5TE additions, `SMLABB` (185), `SMULBB` (112) and `CLZ` (16) appear;
  `QADD`-family, `LDRD`/`STRD` and `PLD` do not.
- **LLVM and pre-v6 multiplies:** LLVM's ARMv4T and ARMv5TE decoders reject every
  ARM-state multiply (the pre-v6 encodings exist only for code generation in
  LLVM). The census decodes those 8,813 words again with v6 features and accepts
  only a multiply from that pass (`llvm_multiply_fallbacks`). With that, LLVM
  and the recompiler's decoder agree on every reached word: no undefined words,
  no ARM/Thumb or code/data conflicts, no targets outside the images.
- **Functions:** 8,357 entries: ARM9 5,297, overlays 2,140, ARM7 920. 789 jump
  tables are bounded (754 ARM9, 35 ARM7). 518 transfers remain unresolved: 462
  `BLX Rn` calls on the ARM9 (function pointers and virtual calls), 36 `BX Rn` on
  both CPUs and 20 tables whose bound is not a nearby `CMP`.
- **Coverage:** reachable code covers 82% of the ARM9 static part, 95% of ITCM,
  90% of both ARM7 blocks and 94% of the overlays' bytes. The rest is data
  (tables, strings) and code reached only through unresolved pointers.
- **BIOS calls reached:** ARM9: WaitByLoop, CpuSet and
  LZ77UnCompReadByCallbackWrite16bit (3 sites). ARM7: WaitByLoop, Halt, Sleep,
  SoundBias, CpuSet, GetCRC16, GetPitchTable and GetVolumeTable, all in one block
  of Thumb veneers at 0x03803D98. The sine table SWI is not reached.
- **I/O:** 113 ARM9 and 173 ARM7 register addresses are reached through
  constants. The ARM9 drives both 2D engines, the geometry engine (matrix,
  vertex, texture and polygon commands, `SWAP_BUFFERS`), display capture
  (`DISPCAPCNT`), the divider and square-root unit, VRAM bank control and the
  card. The ARM7 drives the sound channels and capture, SPI, RTC, power, card and
  the wireless hardware: 140 wireless registers and RAM words, so Bark Mode's
  driver is large.
- **CP15:** the ARM9 sets the protection regions, cachability, write buffer,
  access permissions and TCM regions, maintains the caches, and waits for
  interrupts through CP15 (c7, c0, 4). One operation, `c7, c6, 2`, is not in the
  ARM946E-S list this census knows; step 2 identifies it.
- **NitroFS:** 1,480 named files in 31 directories (27.6 MB) plus the 30
  overlay files. 541 NARC archives hold 1,991 members (NSBMD models, 2D cell and
  character data, palettes, layouts). 32 files are LZ77 streams (0.86 MB packing
  2 MB). One root file has a Shift-JIS name, stored with %XX escapes.
- **Textures:** 1,784 textures in 437 NitroSystem files: 1,114 4x4-compressed,
  351 256-colour, 236 16-colour, 65 A5I3, 15 A3I5 and 3 direct-colour. No
  4-colour textures. Sizes reach 256x256.
- **Sound:** one SDAT (6.5 MB): 147 sequences, 117 sequence archives holding
  3,033 sound effects, 159 banks, 168 wave archives with 1,142 waves (1,136
  IMA-ADPCM, 6 PCM8; mostly 16 kHz, also 32, 22.05, 8 and 24 kHz), 16 players,
  116 groups, no streams.
- **Text:** 15 BMG files in UTF-16, one language (English), 2,206 messages.

## Open items for step 2

- Identify the SDK routines DESIGN.txt binds by address: the overlay loader,
  the thread context switch, the IRQ dispatch, and the backup chip
  identification (which gives the save type).
- Resolve the 518 unresolved transfers and the 27 overlay addresses with two
  candidates.
- Find the polling loops (`knowledge/polling_loops.tsv`).
- Confirm the game's VBlank cadence and every microphone use.
