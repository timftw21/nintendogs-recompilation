# knowledge/

Facts about the supported build, Nintendogs: Best Friends (USA, game code
AD5E, ROM version 0), read from the verified ROM. `nintendogs-tool extract`
and `nintendogs-tool census` regenerate every data file here except `hints/`
and `platform-bindings.tsv`; do not edit them by hand. The output is
deterministic, so a diff shows exactly what changed. Four files are written by
hand, each row with its evidence: `hints/recompiler_hints.tsv` (facts the
recompiler cannot derive), `hints/sdk_functions.tsv` (SDK routines step 3 binds
by address), `hints/cpu_reference_exceptions.tsv` (where Unicorn's model is not the core) and `platform-bindings.tsv` (hardware registers or SWIs that are
ignored on purpose).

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
| `jump_tables.tsv` | jump tables, bounded by a compare or by the shape of the table (see phase 2) |
| `code_gaps.tsv` | every run of bytes no function reaches and what it is (data, string, pointer table, zero, or code-like and unproven; none of the last remain) |
| `overlay_references.tsv` | references into the shared overlay region from outside it, and which overlays they can mean |
| `unresolved_transfers.tsv` | indirect calls and branches with no proven target: step 2's queue |
| `recompile_summary.json` | what `recompile` emitted: functions per image, instructions per CPU and state, call, branch, indirect, jump-table and overlay-dispatch sites, I/O sites by class, SWI and CP15 sites, the overlay targets no overlay serves, and the `unsupported` list (empty) |
| `transfer_classes.tsv` | every indirect call or branch dispatched at run time, with the class of its target (object field, static pointer, pointer table, ...) |
| `polling_loops.tsv` | loops whose only exit depends on a hardware register or on memory another CPU writes, and the register polled; each back edge calls `poll_wait` |
| `code_anomalies.tsv` | words reached that are not instructions, ARM/Thumb or code/data conflicts, targets outside every image, LLVM disagreements (all empty for this build) |
| `asset_extensions.tsv`, `asset_directories.tsv`, `asset_magics.tsv` | NitroFS file types, sizes and magic numbers, inside NARC archives and LZ77 streams too |
| `texture_formats.tsv` | texture formats and sizes in every NitroSystem model and texture file (standalone and in archives) |
| `sound_archive.tsv` | the SDAT sound archive: records, wave formats and sample rates, archived sequences |
| `messages.tsv` | the BMG message files: encoding and message counts |
| `hints/recompiler_hints.tsv` | hand-written: facts the recompiler cannot derive, with evidence |
| `hints/cpu_reference_exceptions.tsv` | hand-written: every case where the cores, per GBATEK, differ from Unicorn's model, with its evidence; `cpu --unicorn` reads it and fails when it and the code disagree |
| `hints/sdk_functions.tsv` | hand-written: SDK routines (interrupt dispatch, thread contexts, overlay loader, VBlank wait, PXI, microphone, backup chip, copy and fill) by address, with how each was proven |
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

After the overlay references are decided, a gap pass looks at every run of bytes
no function reaches: a 4-aligned word starts a function when it decodes cleanly
as ARM, does not overlap known code, reaches only known entries (or other
accepted gap code), ends every path in a return or a branch, and is not
conditional before it has set the flags it tests (a data word that happens to
decode as a conditional instruction fails here). Accepted words become
`gap`-sourced entries; a call from one gap function into another that is code
on its own enters the callee first. A pointer-table leaf with no `PUSH {LR}` is
accepted the same way when its pointer sits in a run of at least three pointer
words with two proven functions among them. Jump tables are bounded by the
compare before them, or, for `ADDPL`/`ADDGE` after `SUBS idx, src, #C` or `CMP idx, #0`, by the earlier
range check on `src`, or, for an `add pc, pc, Rn, lsl #2` followed by a NOP, by the run of
straight-line instructions after it (the unrolled loops of the ARM9 and ARM7 division routines).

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

## Findings from step 2, phase 1 (2026-12-14)

- **The census gained three corrections** while the emitter was built, each visible in its diff: (1) `MOV LR, PC; BX Rn` is a
  call that returns to the instruction after it (39 sites: 38 on the ARM7, one in ITCM), and `LDR LR, =K; BX Rn` is a call whose callee returns
  to K, not to the next instruction (four sites: the ARM9 and ARM7 IRQ dispatch loops, and the two start-up jumps, whose LR is the BIOS): the exploration used to stop at the
  `BX`, so the code that follows was never reached (+81 ARM9 and +179 ARM7 instructions, 525 unresolved transfers instead of
  518, `return_points` in `census.json`). (2) Overlay references decided only by the weaker pass were never recorded when the
  stronger pass had already decided others without finding a new function: 43 more references and seven more overlay
  functions. (3) CP15 `c7, c6, 2` is "invalidate data cache line by index" (the open item below). 446,140 instructions are now
  reached; every one is covered by a function body.
- **Function bodies:** an entry's body is every instruction reachable without entering another entry; a branch to another
  entry is a tail call. 1,551 instructions are held by more than one body (shared tails) and are emitted in each: 447,768
  instructions emitted for 446,140 reached.
- **Returns:** every generated function returns the guest address control goes back to (bit 0: Thumb); a caller compares it
  with its own return address, so the IRQ loops' `LDR LR, =K; BX Rn` and any longjmp-like return are reported, not followed.
- **Calls into the overlay region from outside it** go through 73 generated stubs on the resident overlay. 28 of the targets
  (36 call sites, from static code) match no overlay function the exploration found: each stub stops with
  `overlay_not_resident` when called. They are listed, ranked, in `recompile_summary.json`
  (`overlay_targets_without_candidate`) with the overlays whose image covers the address.
- **I/O:** 2,201 sites reach a proven constant I/O address (367 distinct handlers, all stopping), 103,950 sites carry the
  inline range check, 12,688 constant sites are ordinary memory and 23,652 literal loads became immediates. The constant
  pass forgets every register at a call, so it proves fewer sites than the census's block-local pass (which assumes R4-R11
  survive a call).
- **Hand-assembled checks:** the word-fill routine at 0x02000900 runs natively in `selftest`. The ARM7's WRAM image
  (0x037F8000-0x03807D88) straddles a mirror boundary of its 64 KB WRAM; step 3's views must provide it.

## Findings from step 2, phase 2 (2026-12-14)

- **Unreached code.** The gap pass (above) entered 837 more functions (ARM9 268, overlays 497, ARM7 72, all `gap`),
  and 443 more came through the pointer tables (the relaxed leaf rule and pointers inside the new code), 44 through calls and
  2 through register targets: 8,364 functions became 9,690, 446,140 reached instructions
  became 457,323, and the bytes no function reaches (`other_bytes` in `code_coverage.tsv`) fell from 230,714 to 182,122
  (ARM9 static 201,348 to 167,216, ARM7 main 5,684 to 1,748, ARM7 WRAM 2,768 to 1,260, overlay 3 4,032 to 156, ITCM 370 to
  18). What remains is 122 runs, 179,082 bytes (`code_gaps.tsv`): 173,692 bytes of data in 86 runs (163,508 of them one
  block at 0x02124D2C: text, a pointer table and rodata, with no return or push-LR word), 2,924 of strings, 1,164 of
  pointer tables, 876 of small words and 426 of zeros. None is code-like and unproven; an earlier version of the gap rule
  accepted a pool of data words in overlay 4 as a function (a conditional ALU instruction was taken to set its own flags);
  the rule now requires the first flag setter before any conditional instruction.
- **Jump tables:** 822 (were 789). All 20 `add pc` tables that were unbounded are bounded: 34 by the shape `ADDPL/ADDGE`
  after `SUBS`/`CMP #0` with an earlier range check, 4 by the straight-line run after an `add pc` and a NOP
  (the Duff-device division loops at ARM9 0x0205DFBC and 0x0205E1B0, ARM7 0x03806FD8 and 0x038071CC, 102 entries each), and
  one by a register compare against literals (0x020CC910, 13 entries). A compare bound is used only for the unsigned
  conditions it proves; an `ADDGE` after `CMP idx, #0` is not an upper bound (its old 1-entry table was a mistake). There are
  no Thumb tables: the whole image holds 115 ARM9 and 22 ARM7 Thumb instructions.
- **Unresolved queue:** 509 in the census (was 525); the recompiler dispatches 510 sites at run time (503 calls, 5 branches,
  2 calls with an explicit return address). `transfer_classes.tsv` classifies each by where the target comes from: object
  field 206, static pointer 159, pointer table 78, computed 22, stack slot 15, argument 14, unknown 11, argument field 2,
  load into PC 2 (`ldrbt pc, [r9]` forms in overlay 6), constant 1 (the ARM7 `bxeq r0` at 0x038065D0, whose r0 is a literal). Another 849 transfers are proven constant calls or tails and 822 are jump-table
  switches. None of the 510 has a proven set of targets short of the whole function list; they dispatch by address and
  `stop_dispatch_miss` on a miss.
- **Overlay references:** the 28 targets without a candidate (36 call sites) were functions in overlays the exploration never
  reached: all 28 are now entered by the gap rule (15 in overlay 4, 8 in overlay 6, 5 in overlay 5), each in exactly one overlay, and their callers are live
  code; there are 75 stubs, none without a candidate. 45 target addresses are defined by exactly two overlays (one by
  three, 0x0215A0C0 by 24: every scene overlay is entered at 0x0215A0C0, see `hints/sdk_functions.tsv`); none of the pairs
  has identical first bytes. The resident overlay decides each at run time exactly as the hardware does, so there is no
  static conflict; a call with no matching overlay resident stops with `overlay_not_resident`.
- **Polling loops:** 137, in `polling_loops.tsv`: ARM7 SPI 78, ARM9 memory 23, ARM9 DIVCNT/SQRTCNT 17, ARM7 other I/O 6,
  ARM9 GXSTAT 4, ARM7 memory 3, ARM7 card 2, ARM7 IPCSYNC 2, ARM9 card 1, ARM9 IPCSYNC 1. None waits on VCOUNT, DISPSTAT
  or a timer: the game waits for VBlank through the SDK thread library. One loop (ARM7) also ends on a counter. A back edge of
  each loop calls `poll_wait(c, kind, address, pc)` (a no-op in `runtime.cpp`) before it jumps.
- **SDK routines:** `hints/sdk_functions.tsv` (40 rows). The cadence of the game's frame loop is `60/n` Hz with `n` read from
  memory at the start of each frame (0x02003FA4); `n` is not a constant in the image, so 60 versus 30 Hz is open until the
  first frame runs (step 3 or the Unicorn checks read it). The microphone requests 0x105D (4,189) timer clocks per sample,
  8.0 kHz. The save chip identified by the game is type 0x1202: 256 KB.

## Findings from step 2, phase 3 (2026-12-15)

- **The reference.** Unicorn 2.1.4 (ARM only; GPL-2.0, used by the tool only, never linked and never shipped) is built by
  `third_party/unicorn/build.cmd` from the tarball TTYD pins (SHA-256 `ea8863f0...5601f4`, checked) into
  `data/local/unicorn/unicorn.dll` and loaded at run time by full path (`src/cpu/unicorn_oracle.cpp`, `unicorn_api.h`).
  Its ARM models are UC_CPU_ARM_926, 946, 1026, 1136, 1176, 11MPCORE, the Cortex-M, -R and -A cores, TI925T, SA1100, SA1110 and
  the PXA family. The ARM9 runs as UC_CPU_ARM_946 (ARM946E-S, ARMv5TE); there is no ARM7TDMI, so the ARM7 runs as
  UC_CPU_ARM_TI925T, Unicorn's ARMv4T core.
- **The tests.** `recompile --stage tests` writes `data/local/generated_tests/` (own `sources.cmake`; the tool builds without
  it): one test function per chosen reached instruction, emitted by the game's own emitter in a mode where every way out
  of the instruction is a returned address (3,044 functions in total). Each of the 993 operand forms of
  reached code, per CPU and state (ARM7 arm 327, ARM7 thumb 4, ARM9 arm 653, ARM9 thumb 9), has up to 8 real encodings (12 for a conditional form) that differ in
  condition, shift, immediate rotation, addressing mode, register aliasing and register list, and 301 probe encodings of
  semantics the game may not reach (multiply flags, halfword multiplies and Q, saturating arithmetic, LDRD and STRD, blocks with
  the base or PC in the list, user-bank transfers, stores of PC, PC as an operand, PSR transfers).
- **`cpu --unicorn`** runs each test on 1,000 random states: the registers of every mode, N Z C V Q, I, F,
  T, the mode and a 4 KiB scratch window plus the code around the instruction, on the translated function and on Unicorn
  at the same address. It compares every register of every bank where the instruction can touch them, the flags, the pc
  with its Thumb bit and all of memory. 3,024,000 cases (2,723,000 of reached
  forms, 301,000 of probes): 0 mismatches. 973 forms run against Unicorn;
  the other 20 (SWI and the CP15 operations that call the runtime) are checked against the documented effect
  (4,000 cases, 0 mismatches).
- **Where the model is not the core** (`hints/cpu_reference_exceptions.tsv`, 16 rules and 4 notes, GBATEK's page for each): the
  model does not rotate an unaligned load, does not force an unaligned store or the low bits of an LDM/STM base to the aligned
  address, keeps the loaded value of an ARM9 LDM that has its base in the list, stores the old base in an ARM7 STM, stores PC + 8 where the cores store PC + 12 (also
  for a PC read in a register-specified shift), refuses LDM/STM with ^ and writeback and has no cache-maintenance registers. Such a case
  runs Unicorn on an equivalent input and applies the documented difference to its result, so the translated code is checked
  against GBATEK, not tuned to Unicorn. The checks read the file and fail when its rules and the code's differ, or when a
  full run never applies one.
- **`cpu --unicorn-functions`** runs whole functions whose bodies need no I/O, SWI, CP15 or indirect transfer and whose calls
  lead only to such functions (4,958 of 9,686), on random arguments with pointers into a 64 KiB window,
  against Unicorn executing the original code from the same images: every comparable function (4,950;
  8 hold an instruction in the exception list), 4,684 of them with at least one case the model could run
  (the others read memory nothing maps): 114,551 cases compared, 0 mismatches. A case where the model is not the core
  (an unaligned access) or cannot run is skipped, and counted.
- **`cpu --smoke`** runs the SDK copy and fill routines of `hints/sdk_functions.tsv` against the host: 18,000 cases, 0 mismatches.
- **What the checks found in the translation** (all fixed, and the game code regenerated): the shifter's carry-out was read after
  the result overwrote the register (`LSLS R2, R2, #1`, `LSRS`, `ASRS`, `RRXS`, logical operations with a shift by register);
  an ARM9 LDM with the base in the list wrote the base back even without the `!`; MSR in User mode could change the mode and
  the interrupt masks; the ARM7 kept a Q flag. And in the analysis, four non-code words had been entered as functions (ARM9
  0x02000598 and 0x0200065C in the first 2 KiB of the image, which is data; overlay 6 0x02163DEC and 0x02163DF0): a halfword or signed
  load into PC, data processing into PC other than MOV, ADD or SUB and a load of PC from a base that is no stack are no
  longer taken for returns, so 9686 functions and 457,319 instructions are reached (508 run-time dispatches); `code_anomalies.tsv`
  is empty again.
- **The generated folders** are cleaned of every earlier output at any depth (the old cleanup looked at the top level only),
  files that are not ours are listed and left alone, and `recompile.json` and `recompile_summary.json` carry a fingerprint of
  the output (name and SHA-256 of every file): clean regenerations, in-place reruns and the tests agree.

## Findings from step 3, phase 1: the machine (2026-12-15)

- **What runs.** `nintendogs-tool run` boots the translated game on a machine: both CPUs' fixed-base 4 GiB views with the DS's physical
  memories mapped into them (`src/system/hostmem.cpp`, `memory_map.cpp`), one handler table for the I/O registers (`io.cpp`), the
  scheduler and virtual clock (`machine.cpp`), guest threads on host fibers and the BIOS's interrupt entry (`threads.cpp`), the BIOS routines
  (`bios.cpp`), the synthesised firmware (`firmware.cpp`) and process start (`boot.cpp`). The first run stops, in 0.13 s, at a named register:
  DMA0CNT+2 (read, width 2) by the ARM9 at 0x0206c40c, in thread 0.
- **Start-up equals the extraction.** After the translated start-up code ran (the ARM9's decompression of its own static binary, the autoload
  copies and the BSS clear; the ARM7's autoload copies), RAM equals the extracted images byte for byte, excluding BSS: arm9 1,393,344 bytes (equal); arm7 159,504 bytes (equal).
  The check runs inside the binding of the function each start-up routine ends in (bindings.tsv).
- **Memory.** Views are replaced zone by zone (a zone is a range of one CPU's space, rebuilt only when WRAMCNT, VRAMCNT or CP15 changed what it shows).
  The host maps and splits placeholders at 4 KiB granularity (tested on Windows 11; a view may start at any page of the backing section), so every
  mirror is a real view: main RAM mirrored through 0x02FFFFFF, shared WRAM per WRAMCNT mirrored every 32 KiB or 16 KiB, the ARM7's 64 KiB WRAM
  contiguous with the shared WRAM across 0x03800000, ITCM (32 KiB repeated across 32 MiB) and DTCM (16 KiB) from CP15, VRAM banks A-I by VRAMCNT with
  their mirrors, and an empty GBA slot (reads 0xFF). The initial map costs about 1,900 map calls and 0.15 s. Palette and OAM are 2 KiB in the first half of
  a 4 KiB page: the second half is not a mirror of the first (open item). Two banks mapped over the same addresses are left unmapped there and named (`vram_conflict`) until a later write resolves them (the bus would OR their data; phase 2: the game passes through such a state while it sets the banks); an access to them stops.
  Accesses to unmapped addresses fault in the host and become a stop that names the guest address, access and function.
- **Threads and interrupts.** Each guest thread runs on its own fiber; the SDK's OS_SaveContext and OS_LoadContext (both CPUs) are wrapped (the translated body runs, the
  binding switches fibers) and the IRQ handler's own thread switch is followed through the SDK's current-thread record
  (`hints/system_state.tsv`). A thread's fiber waits either in the context-load binding (resumed by returning to its call site, whose code is the epilogue the original
  reaches when OS_SaveContext returns a second time: checked in `hints/bindings.tsv`) or inside irq_service (resumed by ending the interrupt). A new thread
  starts on a new fiber at the address the loaded context names. Selftests drive both switches and the BIOS's interrupt entry and exit. (The thread counts of a real run are in the phase 2 findings:
  the survey run of this phase, which stopped before the SDK's first switch, is not evidence of them.)
- **Scheduling.** One host thread, fixed order (ARM9, ARM7): a CPU runs until it halts, waits for a time, polls (`poll_wait` at a polling loop's back-edge) or does an
  IPC operation. A polling CPU is not resumed until something it could be waiting for changed; when both are stuck the clock jumps to the next event, and with no
  event the run stops as a hang. The polling analysis now also accepts a loop that calls a function that only reads memory (the SDK's wait for the other CPU's PXI
  callback is one: `a9_02080cfc`); seven loops joined `polling_loops.tsv`. A watchdog thread dumps both CPUs, the parked threads and the guest functions on the host stack of
  the spinning thread when no progress is made for `--watchdog-ms`.
- **Frontier.** `run --survey` records every register and SWI nothing implements and goes on with a zero (a diagnostic run, never a result); a run that goes on
  meets reads of zero it cannot survive, so its list is a lower bound (this one ended at the BIOS read below after 12 entries in 2 devices). `boot --plan` follows
  every direct call from the entry points (226 ARM9 and 268 ARM7 functions, 13 and 7 run-time dispatches left) and ranks the registers
  they reach that nothing implements, by device: wireless 20, card 11, display 10, math 8, timers 7, system 4, sound 3, spi 2, dma 1, geometry 1, input 1, rtc 1. By access sites in the whole
  census: display 40 registers/850 sites, wireless 133 registers/391 sites, system 4 registers/200 sites, geometry 28 registers/199 sites, math 11 registers/105 sites, spi 2 registers/65 sites, timers 8 registers/32 sites, card 23 registers/29 sites. The IPC registers (with their interrupts and the hand-over to the
  other CPU at each send), the interrupt controller, DISPSTAT, VCOUNT, POSTFLG, HALTCNT, WRAMCNT and the VRAM bank controls are implemented.
- **Data the game reads from the BIOS.** The SDK's cartridge-module code (`a9_02000ee8`, called from the OS initialisation) copies 156 bytes from 0xFFFF0020, the ARM9
  BIOS ROM (`cpu_copy32` 0x0206cc0c, destination 0x0214cc04), after reading the GBA slot's header: the Nintendo logo the BIOS keeps (GBATEK, DS Cartridge Header
  and BIOS: the same 156 bytes as the header's logo at 0xC0, which the extraction verifies by CRC-16). Phase 1 stopped there as an unmapped access; phase 2 serves
  the window from the header's logo (below). The BIOS is never dumped.
- **BIOS.** Implemented from GBATEK: WaitByLoop (a timed wait: 4 cycles an iteration on the ARM7, 2 master cycles on the ARM9), Halt, Sleep (a halt: GBATEK gives no details),
  SoundBias (steps SOUNDBIAS), CpuSet, GetCRC16, LZ77UnCompReadByCallbackWrite16bit (the callbacks are the game's translated functions), GetSineTable, GetPitchTable.
  The three tables are rules whose output matches an independent reimplementation's tables entry for entry (phase 2, `bios_tables.tsv`). IntrWait and VBlankIntrWait are not implemented (the game does not call them).

## Findings from step 3, phase 2: the devices (2026-12-15)

Everything below is reproduced by the command named with it, on the final build (clean build 0 warnings; `selftest` 224 tests, all pass; `cpu --smoke` 18,000
cases and `cpu --unicorn` 3,024,000 cases (documented-effect 4,000 and probes 301,000 included) and `cpu --unicorn-functions` 114,551 cases in 4,684 functions: 0
mismatches; regeneration byte-identical in a clean tree and in place).

- **Where the run ends.** `nintendogs-tool run --frames 600` (exit 1) stops at frame 170, 2.837 virtual seconds, 0.32 host seconds, 38 MiB: the ARM9 starts a display capture
  (DISPCAPCNT 0x04000064 = 0x80370010, in overlay 3, from 0x020db7fc). The capture unit needs the rendered image, which is step 4. Before that the game has loaded
  874,496 bytes from the card in 1,708 blocks, read 227,499 bytes of the backup chip (the save), run 4,852 geometry commands with 2 SWAP_BUFFERS (the first 3D frames are
  submitted), divided 219,774 times and taken 1,276 timer overflows. `run --frames 1200 --survey` records the capture start and goes on: it completes 1,200 frames (20.05
  virtual seconds, 1.9 host seconds) with exactly one entry on the frontier, DISPCAPCNT (275 starts), and 1,032 SWAP_BUFFERS. `run --frames 5` completes (exit 0).
  Two runs of `run --frames 600` give identical frames, virtual cycles, device counts and thread counts; `--rtc 2009-02-13T23:31:30` gives a different run (the game reads
  the clock).
- **Threads in a real run (review item 1).** `run --frames 5`: ARM9 15 switches on 2 fibers, ARM7 30 switches on 7 fibers (`cpus[].thread_switches`, `fibers_created` in
  `run.json`); `run --frames 600`: ARM9 43,935 switches (3 fibers), ARM7 1,513 (7 fibers), every resume checked as below and none a ThreadFault. The phase 1 hand-back's
  "5 + 1 fibers" came from a build before the POSTFLG and HALTCNT fixes and no command of the final build reproduced it; it is withdrawn.
- **Thread resume checks (item 2).** `hints/thread_switch.tsv` pairs each CPU's OS_LoadContext call site with the return site OS_SaveContext's contexts resume at and the mode
  they may have (data, with its evidence). `switch_thread` stops with a ThreadFault naming both addresses when a thread parked in OS_LoadContext came from another call site,
  or is loaded to any address but that return site, in Thumb state or in another mode, and when a thread parked in an interrupt is loaded to anything but its interrupted address
  with its Thumb bit. The checks are plain functions (`thread_resume_fault`, `thread_park_fault`) with a selftest per case. A thread that is not parked (a new thread) is not checked: its
  first resume is the address its context names (open item).
- **BIOS tables (item 3).** `bios_tables.tsv` has each table's rule, reference and checksum. Sine and pitch are exact rules (round(sin(i pi / 128) 32767), round((2^(i / 768) - 1) 65536)) that
  reproduce DeSmuME's HLE BIOS tables (desmume/src/bios.cpp, commit 859d47e7ff99d0eef4adf318d8aa6fdc3afd3e5a) in all 64 and 768 entries. GetVolumeTable is the four-segment decibel rule
  (divider 16, 4, 2, 1 from indices 0, 483, 603, 663) that reproduces all 724 entries, but only with a fitted step: the reference has 126 where the formula rounds to 127 at indices
  602, 662 and 722, and 127 appears nowhere else, so the rule saturates 128 and above to 127 and steps an exact 127 down to 126. That step is the one thing not derived from anything
  independent; it is flagged in the TSV and in the hand-back. Selftests pin the SHA-256 of each table's bytes to the reference's. No table value is embedded.
- **BIOS logo (item 4).** The cartridge-module code's `cpu_copy32` from 0xFFFF0020 (156 bytes) is served from the header's logo by a binding (`hints/bindings.tsv`); a read of the BIOS range
  outside that window stops (`UnmappedAccess`). GBATEK documents the logo's position in the header and that the BIOS verifies only its CRC; it does not document the BIOS-side address, so the
  address and length are the game's own. Selftests copy the window and check that another source runs the translated routine.
- **Palette and OAM mirrors (item 5).** `knowledge/video_mirror_sites.tsv` (generated by `recompile`) lists every constant access to 0x05000800-0x05FFFFFF and 0x07000800-0x07FFFFFF: none.
  At run time every access to 0x05001000-0x05FFFFFF and 0x07001000-0x07FFFFFF faults and stops, and the unused second half of each 4 KiB page is a 0xDD canary checked at the end of the
  run (`devices.mirror_canary_violations`: 0 in every run above). Limit: a non-constant read of 0x05000800-0x05000FFF returns the canary unseen. Row in `platform-bindings.tsv`.
- **Smaller (item 6).** `run --rtc <ISO date-time>` (default 2000-01-01T00:00:00): the RTC reads that time plus the virtual time. A livelock verdict in the report: a hash of the guest RAM every 16
  frames, a verdict of "livelock" when it has not changed for 4 checks (64 frames) while the frames advance (`progress.livelock`; "advancing" in every run above). The `parked`, `graveyard` and
  `overlay_loads` vectors reserve 256 entries up front. `bios.cpp` cites GBATEK's WaitByLoop figures: GBATEK gives no cycles per iteration, only the r0 that waits 1 ms (20BAh on the ARM7, twice that on the ARM9 with the BIOS cached, half with it not), which is 4.00, 2.00 and 8.00 master cycles an iteration; the ARM9's cost now follows its CP15 state (instruction cache on and the region at 0xFFFF0000 instruction cachable, as the SDK's start-up code sets them).
- **Devices.** One source file each in `src/system/`, each with its GBATEK page and known-answer selftests in `device_selftest.cpp`:
  DMA (`dma.cpp`, DS DMA Transfers): immediate, VBlank, HBlank, DS card (one word a data-ready) and geometry FIFO (bursts of 112 words) start modes; runs instantly at its trigger.
  Timers (`timers.cpp`, DS Timers): prescalers, cascade, interrupts; the counter is computed from the virtual clock, one event per overflow. Divider and square root (`math.cpp`, DS Maths):
  every mode, division by zero and -MAX / -1, never busy. SPI (`arm7.cpp`, DS SPI Bus, Firmware, Power Management Device, Touch Screen Controller): the synthesised firmware (READ, RDSR, WREN,
  WRDI; a write stops), power management registers, touch X, Y, Z1, Z2, AUX and the temperature channels in the 12- and 8-bit packings, one byte per 8 baud periods. RTC (`arm7.cpp`, DS Real-Time
  Clock): the bit-banged protocol, status registers, the date and time and time commands, set and read in BCD with 12- and 24-hour modes. Sound (`sound.cpp`, DS Sound): 16 channels' registers and
  state, the mixer step every 1,024 master cycles (32,728.5 Hz), one-shot channels ending at their length, loops, two capture units writing the muted mix (zeros), POWCNT2 gating; no output.
  Wireless (`wifi.cpp`, DS Wifi I/O Map, Control, Baseband Chip, RF Chip): an empty radio environment, the register file the WM driver configures, the baseband (chip ID 6Dh) and RF serial
  interfaces, the microsecond counter, 8 KiB of RAM; transmit requests and the other unmodelled triggers stop. Card (`card.cpp`, DS Cartridge I/O Ports, Protocol, Backup, Firmware Serial Flash
  Memory): the ROM bus with commands 00h, 90h, 9Fh, B7h and B8h (KEY2 is transparent to software, so the plain image is served; 4 KiB wrap and the 0-7FFFh redirect from GBATEK; transfer time from the
  card clock and gap 1) and the 256 KiB backup flash with READ, RDSR, WREN, WRDI, PW, PP, PE, SE, DP, RDP and busy times from GBATEK's typical figures. Display (`video.cpp`): the 2D engines'
  registers stored for step 4, POWCNT1, the gaps between registers dropped, DISPCAPCNT stops when started. Geometry (`geometry.cpp`, DS 3D Geometry Commands, Status, Matrix Stack): the packed GXFIFO
  parser, the direct command ports, the 256-entry FIFO with its 4-entry pipe, each command's cycle count, SWAP_BUFFERS holding the engine until the VBlank, the position and projection stack pointers
  and the error flag, GXSTAT, the FIFO interrupt and the DMA request; write-only controls stored. Keys (`arm7.cpp`): KEYINPUT 0x3FF, EXTKEYIN 0x7F (nothing pressed, lid open).
- **A phase 1 bug found.** IF is write-one-to-clear: a halfword or byte write merged with the register's value cleared every pending bit outside the written bytes. IoReg has a `w1c` flag now.
- **Decisions that are not GBATEK's.** The power management device's register 0 starts at 0Dh and the touch temperature channels read constants (6ACh, 6D0h): the hand-off state and calibration values
  the SDK does not depend on on this path. Busy times of the baseband (64 cycles) and RF (96 cycles) transfers are invented (GBATEK gives none). The backup image is written when the run ends (DESIGN
  asks for an atomic write after each write or erase sequence: step 5). A read of the card ROM beyond a trimmed dump stops.
- **What is not computed.** Vertices, matrices and polygons are not processed: the geometry result registers (CLIPMTX_RESULT, VECMTX_RESULT, POS_RESULT, VEC_RESULT, RAM_COUNT, RDLINES_COUNT) have no
  read handler (a read stops), and BOX_TEST, POS_TEST and VEC_TEST stop when executed. The census has no read of any of them. The CPU geometry engine of DESIGN section 4 will do the math.

## Findings from step 3, phase 3: the first frame (2026-12-15)

Reproduced on the final build by the command named with each item (clean build 0 warnings; `selftest` 247 tests, all pass; `cpu --smoke` 18,000 cases, `cpu --unicorn` 3,024,000 and
`cpu --unicorn-functions` 114,551 cases in 4,684 functions: 0 mismatches; regeneration byte-identical in place, game output `63a58d24...`, tests `d6a19c0b...`).

- **The overlay image check ran never, and now it must.** `bind_a9_0208022c` acted when LR was 0x02088994, which is the address of the `bl` itself; a generated call leaves the return address, 0x02088998
  (`inspect arm9 0x0208898c`; the generated code has `r14 = 0x2088998u`). The selftest had set the LR the code expected. The call site is now data (`hints/bindings.tsv`, column `data`:
  `call_site=0x02088994:arm`), the machine derives the return address as the site plus 4 (plus 5 for Thumb), and the selftests derive LR from the row and also try the bl's own address.
  FS_StartOverlay's binding stops the run (OverlayMismatch) when the start returns without the check having run, and `run` fails (`ok` false, `overlays_without_a_passing_check`) for any load
  without a passing check. `run --frames 600`: overlay 3 loaded in frame 154, check passed (`checks` has its row; the binding saw 890 calls, 1 at the call site).
- **Guest addresses are data.** Swept `src/system`: the call site and the BIOS logo window (address, size, header offset) moved to `bindings.tsv`; the start-up and overlay stops take their pc
  from the binding rows; `thread_switch.tsv`, `boot_state.tsv`, `system_state.tsv` and `watch.tsv` already were data. What remains as literals is hardware (the BIOS range at 0xFFFF0000, the I/O
  map), two sentinels this machine invents (the return addresses 0xFFFF0050 and 0xFFFF0100 inside the BIOS range, never executed) and the DTCM label in `hardware_names.cpp` that only
  prints in reports. `run.json` has `bindings`: each binding's calls and how often its condition held (`never_fired`).
- **Device stops are attributed.** A stop a device handler raises takes the guest pc of the I/O instruction (`Machine::io_pc`, installed as the stop's pc hint) and so its image; a DMA's accesses keep
  the instruction that started it, events have none. The DISPCAPCNT stop is `pc 0x020db8f4`, image `arm9.static`, thread `0x02153f80` (printed in hex now).
- **The first frame (`run --frames 600`, `run.json` `first_frame`).** Both screens are display-enabled from frame 19 (virtual cycle 10.49 M, 0.31 s): engine A on the upper screen
  (POWCNT1 0x820F, bit 15), engine B on the lower; display mode 1, BG mode 0 with BG2 only on both; 3D off; master brightness 0x4010 on both (up, factor 16: full white);
  VRAM: A = engine A BG at 0x06000000, B = engine A BG at 0x06020000, C = engine B BG at 0x06200000, G = engine A OBJ at 0x06400000. The first SWAP_BUFFERS executes in frame 156 (cycle 87,641,377,
  2.615 s) and takes effect at the VBlank of frame 157: engine A shows BG0 as the 3D layer plus OBJ (BG mode 0, DISP3DCNT 0x1E, 3D on), engine B BG mode 3 with BG3 and OBJ; VRAM then: A and B
  3D texture slots 0 and 1, E texture palette, F engine A BG, G engine A OBJ, H and I engine B BG, C and D LCDC; master brightness is still 0x4010, full white, at frame 169 too.
- **Determinism by state.** `run --state-hashes` writes `data/local/reports/state_hashes.tsv`: per VBlank a hash of main RAM, both WRAMs, the VRAM banks, palette, OAM and the device state (interrupt
  controller, IPC, DMA, timers, 2D registers, SPI, RTC, sound, card with the save image, geometry FIFO and stacks, wireless), and the combined hash; `run.json` `state_hashes.series_sha256` summarises. Two
  runs of `run --frames 600 --state-hashes` give identical files (series `9159cf89...`); `--rtc 2009-02-13T23:31:30` changes the device state hash from frame 1 (the game sets the clock
  at start-up) and so every frame's combined hash after it (`094804d1...`). Selftests show a changed RAM word changes only its region's hash.
- **The VBlank wait count n** (`hints/watch.tsv`, sampled at every VBlank, `run.json` `watch`): n is 1 from frame 18 to 1,200, with the structure absent (unset) in frames 1-17 and 152-156 (it is
  reallocated while overlay 3 loads); the game runs at 60 Hz throughout those 1,200 frames (20 virtual seconds) and n never changes. The scenes beyond frame 1,200 are not reached.
- **The ARM7 microphone timer reload** is not reached in 1,200 frames: ARM7 timer 3 is written once, with control 0, in frame 3 (`run.json` `timer_writes` lists every distinct reload and control value
  each timer was given and when). The question stays open for step 5 (a run that asks for the microphone).
- **Snapshots.** `run --snapshot first-display,first-swap,169` writes raw video state to `data/local/snapshots/frame_<N>_<tag>/` (format and limits: `snapshot_format.txt`, version 1): both engines'
  registers, the nine VRAM banks, palette, OAM, the 3D control registers, the geometry commands since the previous SWAP_BUFFERS and those of the stream that ended with it, a log of every 2D register
  write with its scanline and a log of every DMA transfer. Frames 19, 157 and 169 were written: in none of them does a register write happen on a visible scanline other than the single scanline the
  game writes its registers on (118 at frame 157, 192 and 248 elsewhere), and every DMA is immediate: no per-line register change, HBlank DMA or palette change by DMA exists in those frames (the
  logs are there for when one does). Frame 157's previous-frame stream holds 13 commands (the first 3D scene submission); frame 169 shows the same stream (no swap in between).
- **Overlays in 1,200 frames** (`run --frames 1200 --survey`, `run.json` `overlays`): only overlay 3 is loaded (frame 154), its image check passed.
- **The mixer steps (item 7).** `sound_mixer_steps` is 14,424 of the 92,852 the clock allows in 170 frames because the mixer runs only while a channel plays or a capture runs: it sleeps otherwise (no
  event) and restarts on the next 1,024-cycle boundary, which no register can tell from stepping all the time. It is not gated by the master enable (`devices.sound_steps_taken_with_the_master_disabled` = 0).
  Steps per 100 frames of the 1,200-frame run: 11,672, 19,164, then 54,706 every 100 frames from frame 200 on = exactly 547.06 a frame (560,190 / 1,024): the sound driver plays all the time from
  about frame 200; before that it plays in bursts (`sound_channel_starts` 104, capture starts 0).
- **Measurements** (no instrumentation, `run --frames 1200 --survey`, 20.05 virtual s in 1.65 host s, peak 39 MiB; per frame, host seconds between VBlanks): all 1,199 frames mean 1.27 ms, median 1.04, p99 2.38,
  max 24.4; the 446 frames up to the card's last block (loading) mean 1.60, median 1.85, p99 5.6; the 753 steady-state frames after it mean 1.07 ms, median 1.04, p99 1.51, max 1.69. Frames 500-1,200: 1.068 ms,
  10,747 scheduler rounds, 4,920 guest slices and 5,860 events per frame: geometry 4,839, sound 547, line 263, HBlank 192, timer 16, SPI 3, card 0. The 170-frame run's 1,067,721 rounds and 546,738 time jumps
  are loading: 446,123 of its 548,064 events are card events (one per ROM word and one per backup-chip byte), 2,600 a frame. `run --profile` (rdtsc around the pieces, ~15 % overhead; a 200-microsecond
  sampler of the host instruction pointer; the link map names the functions): of 1.97 s, guest slices 1.27 s (65 %), event processing 0.56 s (28 %), scheduler 0.14 s (7 %); the I/O handlers, inside the slices,
  0.79 s (40 % of the loop) for 19.2 M accesses (16,000 a frame: GXFIFO 6.5 M writes, the divider and root registers 0.4-0.5 M each for the IRQ handler's save and restore at 207 interrupts a frame, AUXSPICNT,
  IF/IME/IE). Samples: translated guest code 6 %, the runtime and devices 63 % (Machine::io_write 14 %, Machine::run 13 %, Machine::io_read 8 %, geometry advance 4 %, Machine::schedule 4 %,
  Machine::fire 3 %, view rebuilds `sort_views`, `set_zone`, `remap` 4.5 % for 1,497 rebuilds), other modules 30 % (ntdll and KERNELBASE fiber switches 22 %, functions without unwind data 7 %, memcpy 1 %).
  The benchmark target is 1.000 ms per complete frame with rendering; the machine alone is 1.07 ms. Step 6 proposals (none made): one event per geometry command is 83 % of the events (batch: the engine
  needs an event only where a CPU or an interrupt can see a change: the half-full and empty crossings, idle for a GXSTAT poll, the VBlank release); give the constant-address I/O accesses the emitter
  knows (GXFIFO, the divider) a direct handler call instead of the table search and width split; wake a polling CPU by what its loop reads rather than by every change (5.6 M slices, 11 M fiber
  switches in 1,200 frames); run the muted mixer lazily (547 events a frame); rebuild the memory views only when CP15, WRAMCNT or VRAMCNT changed what they show; compute the card's word
  readiness from the clock at the read instead of an event per word and per byte.

## Open items

- Display capture (DISPCAPCNT start, first at frame 170, 275 starts in 1,200 frames) is the next stop of `run`; it needs the 2D renderer and the 3D output (step 4).
- Step 5: the sound capture units write silence because the mixer is muted; their buffers are game-visible RAM, so compute the real mix even when muted ("muted" only means it is not sent to the host).
  Step 5's audio comparison against hardware captures can also overturn the GetVolumeTable fitted step (`bios_tables.tsv`).
- The ARM7 microphone handler's timer 3 reload (0x03805FC8, the requested 0x105D clocks per sample) is not reached in 1,200 frames; decode it when a run asks for the microphone.
- The run-time dispatches have no proven target set; `run` lists the ones taken (`dispatch_targets_taken`).
- The first resume of a new thread is not checked against the thread's entry.
- Unicorn is QEMU: it cannot say what the real cores do where its model differs (the exception file lists those cases and GBATEK decides), and it has no ARM7TDMI.
