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

## Open items

- Read the VBlank wait count `n` (halfword at `*0x0214CDB8`) at the first frame (above).
- Decode how the ARM7 microphone handler (0x03805FC8) turns the requested rate into the timer 3 reload value.
- The 508 run-time dispatches have no proven target set. A trace of a real run (step 3) will show which are used; they stay
  in `transfer_classes.tsv`.
- Unicorn is QEMU: it cannot say what the real cores do where its model differs (the exception file lists those cases and
  GBATEK decides), and it has no ARM7TDMI. The ARM7's unpredictable multiply flags stay unpredictable.
