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
| `code_gaps.tsv` | every run of bytes no function reaches and what it is (data, string, pointer table, zero, or code-like and unproven) |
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
on its own enters the callee first. When the rule accepts only a later word of a function, because its
first part branches into the middle of another, the start is taken back to the first word from which
control comes straight down to that word. A pointer-table leaf with no `PUSH {LR}` is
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
- **ARM9:** 731,348 bytes, BLZ-packed to its end, unpacking to 1,393,368. The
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
- **BIOS calls reached:** ARM9: WaitByLoop and CpuSet. ARM7: WaitByLoop, Halt, Sleep,
  SoundBias, CpuSet, GetCRC16, GetPitchTable and GetVolumeTable, all in one block
  of Thumb veneers at 0x03803D98. The sine table SWI is not reached.
  The ARM9 also has three ARM semihosting calls (`svc 0x123456` at 0x02063748, 0x0206375c and 0x0206376c: SYS_WRITEC,
  SYS_READC and SYS_EXIT), the C library's console and exit stubs, which only a debugger answers; no run has reached one.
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
  pointer tables, 876 of small words and 426 of zeros. Since 2026-12-21, 80 runs (177,974 bytes) remain. 16 of them (292 bytes) are
  code-like and unproven: pieces of the C library's float and division routines and of the exception handler. They branch or run into the middle
  of known functions, which the gap rule refuses because data can do that too. Nothing calls them; one literal points to the exception handler,
  0x0208072C. An earlier version of the gap rule
  accepted a pool of data words in overlay 4 as a function (a conditional ALU instruction was taken to set its own flags);
  the rule now requires the first flag setter before any conditional instruction.
- **Jump tables:** 822 (were 789). All 20 `add pc` tables that were unbounded are bounded: 34 by the shape `ADDPL/ADDGE`
  after `SUBS`/`CMP #0` with an earlier range check, 4 by the straight-line run after an `add pc` and a NOP
  (the division loops at ARM9 0x0205DFBC and 0x0205E1B0, ARM7 0x03806FD8 and 0x038071CC, with 102 and 98 entries per CPU), and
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
  reached code, per CPU and state (ARM7 arm 327, ARM7 thumb 4, ARM9 arm 653, ARM9 thumb 9), has one test for every combination of these that reached code has (3,407 since 2026-12-21; at most 12 a form before):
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

## CPU correctness audit (Windows x64)

Reviewed all 30 files in `src/cpu` and the code that generates and invokes their helpers.
The AD5E cartridge header and the compressed end address in the ARM9 module parameters
both give 731,348 bytes for the stored ARM9 program. Checked both entry points and all
30 overlay records. The overlays share 0x0215A0C0. Targeted inspection of the extracted
images covered ARM9 startup at 0x02000A14–0x02000AC4, the IRQ transfers at 0x01FFDE20
and 0x037FB5B0, and the ARM9 halt at 0x02080C90.

| Files reviewed (both source and header where present) | Findings and fixes |
| --- | --- |
| `arena`, `layout`, `guest` | Checked both address maps and the inline memory helpers. Preserved the exclusive 4 GiB endpoint, checked write lengths before narrowing and removed a second Windows release pass that could free reused addresses. |
| `context`, `runtime`, `selftest` | Enforced CP15 privilege and writable bits, handled the two permission register formats and checked cache commands. Invalid mode writes and invalid exception returns stop before switching banks. Fixed a test that tried to enter Supervisor mode from User mode with MSR. |
| `dispatch`, `stop`, `cpu_guard` | Kept shared overlay addresses distinct in traces, reset residency on table installation and handled empty lookups. Isolated guarded stops by thread and fixed watchdog shutdown, time comparisons and timeout reporting. |
| `cpu_cases`, `cpu_state`, `cpu_exceptions`, `unicorn_api`, `unicorn_oracle` | Corrected PC-relative test inputs and reference results, ARM7 flags and page-boundary stepping of paired Thumb branches. Invalid MSR checks require the specific stop and operand. |
| `cpu_command`, `cpu_checks`, `cpu_smoke`, `cpu_insn_checks`, `cpu_function_checks`, `insn_tests` | Isolated memory between suites, restored stores including the return page, checked for stale instructions and missing functions, and tightened coverage and exception accounting. Filters selecting only CP15 or SWI checks now work. |

The emitter now routes each word of a block crossing the I/O boundary separately and
rotates unaligned SWP reads from I/O. The test generator distinguishes CP15 operations
and SWI numbers that share a disassembly form. It propagates reference limitations to
callers. Cache operations now reach the runtime for validation, so functions that use
them directly or indirectly leave the hardware-independent comparison set.

The register rules come from the [ARM946E-S manual, section 2.3](https://documentation-service.arm.com/static/5e8e3ee588295d1e18d3aa82)
and [GBATEK's DS control register description](https://mgba-emu.github.io/gbatek/#arm-cp15-control-register).
For memory accesses see GBATEK on [alignment](https://problemkaputt.de/gbatek-arm-cpu-memory-alignments.htm)
and [block transfers](https://problemkaputt.de/gbatek-arm-opcodes-memory-block-data-transfer-ldm-stm.htm).
The [Unicorn 2.1.4 API](https://github.com/unicorn-engine/unicorn/blob/2.1.4/include/unicorn/unicorn.h)
provides the target page size. On both models a Thumb BL pair required two steps when
the halfwords crossed a target page and one step elsewhere. The boundary check also
verified that the first instruction at the destination had not executed.

After regenerating the game and CPU tests, the Windows release build passed all 577
self-checks. Running `cpu --smoke --unicorn --unicorn-functions` gave zero mismatches.

- All 993 reached instruction forms had coverage. 969 ran against Unicorn in 3,020,000
  cases including 301,000 probes. The remaining 24 forms covered 29 distinct CP15
  operations and 11 BIOS call variants in 8,000 checks of the documented effects.
  The BIOS checks end at the handoff to the BIOS routine.
  No instruction cases were skipped. The 16 reference rules accounted for 206,746 cases.
- The six SDK copy and fill routines passed 18,000 cases. Whole-function checks compared
  113,690 cases across 4,656 of the 4,922 selected functions. The other 83,190 inputs
  were skipped, mainly for unmapped memory and unaligned accesses where the reference
  differs. 266 functions had no comparable input.
- With `tests/scripts/first_set.txt` and the RTC set to `2000-01-01T00:00:00`, both
  screen hashes matched the pre-audit build on every one of 9,200 frames. The rebuilt
  run also passed `--check-video`. This checks the scripted route against the earlier
  build and the CPU renderer. Physical DS output was not measured.

## Recompiler correctness audit (Windows x64)

The review covered all 29 files in `src/recompiler`, from image loading and the two
decoders through code discovery, generation, the census and CPU checks.
The [cartridge header layout](https://problemkaputt.de/gbatek-ds-cartridge-header.htm)
and the local AD5E cartridge agree on the two entry points, the two autoload
hooks and all 30 overlay records. Short reads at ARM9 0x020008D0 and 0x02000F90
and ARM7 0x0238008C also matched the extracted code. Both startup transfers
use LR = 0xFFFF0000. The two generated stops at that destination guard a
return to the untranslated BIOS.

- The analyzer retains a conditional value only for the same condition while
  the flags still apply. This preserves the ARM7 IRQ call at 0x038065D0.
  A preceding compare can bound a switch only if its flags and index survive.
  All 822 tables still resolve. The 1,605 overlay targets now use the final
  function map. An independent comparison with `functions.tsv` found all
  candidate lists equal, including 47 corrected lists.
- A call can change a register that the caller only writes on another path.
  Reloading every register the caller touches protects the result at a join.
  The emitter preserves flags across fall-through into another function, I/O
  and interrupt checks. An interrupt at a taken backward branch saves the
  target address and its instruction state. The [Arm calling convention](https://github.com/ARM-software/abi-aa/blob/main/aapcs32/aapcs32.rst#core-registers)
  describes the preserved registers. At ARM9 0x0206C660 the callee saves and
  restores r7, the base for the two EXMEMCNT accesses after the call at 0x02000F90.
- [GBATEK on alignment](https://problemkaputt.de/gbatek-arm-cpu-memory-alignments.htm)
  and [loads into PC](https://mgba-emu.github.io/gbatek/#arm-opcodes-memory-single-data-transfer-ldr-str-pld)
  guided literal rotation and destination alignment. Loading PC on ARM7 keeps
  the current instruction state. ARM9 uses bit zero to select Thumb.
  [DS memory maps](https://mgba-emu.github.io/gbatek/#ds-memory-maps) document
  ignored ARM9 byte stores to palette, VRAM and OAM and the ARM7 VRAM exception.
- At ARM9 0x01FFDCAC and ARM7 0x037FB470 a single LDM reads IE and IF as
  two 32-bit words. The census counts 2,189 I/O sites and 2,191 bus accesses.
  After the mode switch at ARM7 0x038064B8 the analysis treats r12 as potentially
  banked. The store at 0x038064F0 still goes through the runtime address check.
- The loop at 0x02028150 subtracts 24 and writes its own result. The list walk
  at 0x0207F9CC reads the head only on entry. Neither should yield the CPU.
  The ARM7 loop at 0x037FA698 does poll 0x04808210 with a timeout. There are
  162 recognized polling loops after these corrections.

The analysis stage now runs the emitter without writing sources. The census,
analysis and generation agreed on 457,319 reached instructions in 9,685 functions
across 36 images. There were no undefined instructions, decoder disagreements,
code/data conflicts, uncovered instructions or overlay calls without an entry.
The 507 indirect sites without a static target remain in the census. Generated
code dispatches 508 sites, including the conditional ARM7 call above, and stops
if the target is absent from the function map. Static coverage cannot prove all
possible targets at those sites.

The Windows release build passed 577 self-checks. A repeat generation changed
none of the 120 game files or 23 test files. Temporary synthetic checks covered
conditional calls, fall-through flags, explicit return addresses, switch guards,
interrupt back-edges, rotated literals, both cores' PC loads and video byte writes.
The operand and analysis decoders also agreed on every standalone Thumb halfword
for each CPU and 500,000 synthetic ARM words. This checks internal consistency.
The two decoders share the rejection of undefined instructions.

The CPU run passed 18,000 copy and fill cases, 3,020,000 Unicorn instruction
comparisons across 969 forms and 8,000 documented-effect checks across the
remaining 24 forms. All 301 probes ran. The project reference rules applied to
206,746 cases. Whole-function checks matched in 113,731 cases across 4,658 of
4,924 selected functions. The harness skipped 83,229 inputs, mainly for unmapped
memory and alignment differences, leaving 266 functions without comparable inputs.

The final release build replayed `tests/scripts/first_set.txt` for 9,200 frames
with the RTC set to `2000-01-01T00:00:00`. Both screens matched the pre-audit
hashes throughout. The GPU and CPU reference renderer also agreed on every frame.
This route does not cover the entire game or establish physical DS timing.

## Bath screen transition

Opening the bath with shampoo loads overlay 5. Sixteen frames later the game writes `0x020F` to POWCNT1 on scanline 65, changing the previous value of `0x820F`.
Only [the screen swap bit](https://mgba-emu.github.io/gbatek/#4000304h---nds9---powcnt1---graphics-power-control-register-rw) changes. The old renderer stopped because it assigned both screens once per frame.
The same stop occurred at frame 10,373 in play and at 3,704 when starting from a copy of the save, buying short-hair shampoo and confirming the bath.

Both renderers now route each line to the physical LCDs. Following the same timing as the other display writes, engine A feeds the top screen through row 65 and the bottom screen from row 66.
Display capture still reads engine A before brightness. The presenter and screenshot paths receive the two finished LCD images. Pixel differences are reported by screen, and replay can reconstruct a single engine across a swap.
The existing snapshot log contains the necessary writes. The frame report gives the initial assignment and lists subsequent changes in `power_changes`.

The checked run completed 4,650 frames with no differences between renderers. The hidden player matched both screens at seven checkpoints, including the swap and both adjacent frames.
Replaying frame 3,704 matched both screens on the CPU and GPU. A separate 5,250-frame run entered the bath, dragged the stylus and returned home.

## System correctness audit (Windows x64)

Reviewed all 41 translation units and 28 headers in `src/system`. Each name below covers both extensions where present. The shared frame-list parser in `src/common` also needed a fix because advancing a range past the largest frame number could wrap and never finish.

| Area | Files by base name | What was checked |
| --- | --- | --- |
| Boot and firmware | `boot`, `boot_plan`, `firmware`, `bios`, `hints`, `hardware_names` | Boot copies, reset state, BIOS calls, image checks, address hints and register names |
| Execution | `machine`, `fiber`, `threads`, `host`, `hostmem`, `memory_map`, `pacer`, `run` | Memory views, interrupts, scheduling, clock pacing, thread switching, faults and shutdown |
| Devices | `devices`, `io`, `ipc`, `dma`, `timers`, `math`, `arm7`, `card`, `wifi`, `save_file` | Register widths, transfer requests, counters, FIFO edges, SPI, RTC, flash and file replacement |
| Input and audio | `input_script`, `live_input`, `touch_command`, `mic`, `sound`, `sound_log`, `sound_command`, `audio_sink`, `audio_wav`, `audio_command` | Input order, calibration, conversion timing, mixing, capture, log replay and WAV files |
| Graphics and evidence | `geometry`, `video`, `video_system`, `video_commands`, `observe`, `frame_command`, `compare_command` | Geometry queue, display state, capture, video memory, snapshots, pixel traces and reference comparisons |
| Built-in checks | `device_selftest`, `system_selftest` | Expected values, test setup and agreement with register definitions |

### Findings and evidence

- The ARM9 was decoding DMA timing one bit too high. The interrupt bit could change when a copy ran. The ARM9 now uses bits 27–29 and the ARM7 uses bits 28–29. The count register returns the programmed value, display sync and card requests reach the right channels, and main-memory DMA bypasses private CPU memory. Two existing self-test inputs encoded the same error. See [GBATEK on DS DMA](https://mgba-emu.github.io/gbatek/#ds-dma-transfers).
- HBlank starts 1,606 master cycles into a line on ARM9 and 1,613 on ARM7. HBlank interrupt requests and visible-line DMA are separate. Engine B ignores engine A’s extra display modes and addresses. See [DS display timing](https://mgba-emu.github.io/gbatek/#dispstatvcount) and [display control](https://mgba-emu.github.io/gbatek/#ds-video-bg-modes--control).
- The verified US AD5E cartridge header at offset `0x60` specifies a leading gap of 1,623 clocks and a one-clock gap per 512 bytes, at five master cycles per clock. The second gap was missing. The bus now also retains the reset-release bit. See [ROMCTRL](https://mgba-emu.github.io/gbatek/#40001a4h---nds7nds9---romctrl---gamecard-bus-romctrl-rw). The SPI clock divisors and sector timing were cross-checked against melonDS 1.1 in `SPI.cpp` and `NDSCart.cpp`.
- A partial page write used to erase untouched save bytes. Page Write now replaces only the addressed bytes and Page Program can only clear bits. Transfers wrap inside the same 256-byte page. The file writer checks size, flush and close before replacement. Shutdown can save a completed operation even if the next command is in progress. A headless run that reads its own scratch save writes the result to `run_scratch_next.sav` to protect the input. See the [M45PE20 datasheet, Page Write and Page Program](https://dtsheet.com/doc/1384674/m45pe20).
- Disabled IPC reads now peek, and clearing the FIFO resets the last received word. Timer interrupt changes preserve the prescaler phase. Button and lid edges use the same logic for live and scripted input. Touch conversions keep the most significant bits in eight-bit mode. The RTC preserves a programmed weekday and sets the afternoon flag in both clock modes. See [IPC FIFO notes](https://mgba-emu.github.io/gbatek/#4000184h---nds9nds7---ipcfifocnt---ipc-fifo-control-register-rw) and [RTC time registers](https://mgba-emu.github.io/gbatek/#time-registers).
- BIOS CpuSet copies in increasing address order, including overlapping regions, and routes device addresses through the I/O table. Boot hints, memory views and firmware-copy bounds are checked before use. The watchdog reads an atomic progress counter. Exit and error paths release fibers, sampling handles and exception handlers.
- Snapshot replay receives the VRAM from the start of the visible lines, before capture overwrites it. Snapshots retain every parameter of multiword geometry commands. Fault handlers check the actual protected page, and the page benchmark only handles its own write. Static I/O coverage checks the access direction. An empty comparison, a missing sheet image or stale screenshots cannot pass as a match.
- WAV analysis keeps both channels and their original levels. Malformed lengths and sample rates are rejected. The script loader decodes microphone clips before running the guest. Sound logs check their format and record widths, and the sequencer comparison assembles registers written in pieces.


### Verification and limits

The release build and the US AD5E cartridge verification passed on Windows x64. These were headless checks. Linux, physical DS timing, live microphone and controller input remain unverified.

| Check | Result |
| --- | --- |
| Built-in checks and touch calibration | All 577 self-tests passed. All 196,608 touch samples over 49,152 pixels converted correctly. The boot plan, geometry checks, dirty-page benchmark and Vulkan validation also passed. |
| Two runs of `tests/scripts/first_set.txt` | Both reached frame 9,200 with identical screen hashes and identical 262,144-byte saves. The checked run had no CPU/GPU differences on either screen. It executed 930,374 DMA transfers and 32 flash programs. |
| Capture and replay | Lazy and eager capture produced identical VRAM hashes at five checkpoints through frame 3,600. Two 240-frame runs produced identical state hashes. Replaying the snapshot at frame 176 matched both live screens. |
| Saving and restarting | The portrait at frame 9,150 matched the portrait after restart at frame 2,800. Comparing against a title frame failed as expected. Starting both emulators with the saved dog gave four exact touch-screen matches at frames 600, 1,500, 2,100 and 2,600. |
| Audio files and error paths | A 25% signal peaked at 8,192. Opposite-phase stereo retained its peak and both clipped samples. Invalid lengths, zero sample rate, impossible dates and an unknown scene all failed. |
| Sound hardware | The 3,600-frame game log replayed exactly for 1,969,270 mixer steps against the recorded run and the melonDS 1.1 mixer with identical writes. Twelve synthetic runs of 150,000 steps passed. Of the six runs using GBATEK rules, 2,050 steps differed from melonDS in total. Switching to its documented rule choices accounted for all of them. |

**Independent sound playback.** With the two emulators running the game independently over the 3,600-frame comparison window, the log comparison counted 535 channel starts here and 590 in melonDS. Up to the first scripted input the sequencers are equal (see the phase 2 notes): the game picks its first two sounds from the clock, and two sequences start at offsets that depend on the loading times. The rest of the window was not compared note by note: the inputs fall at another point of the music in each emulator.

**The cold-start reference comparison regressed from 43 to 36 matches out of 43.** The same comparator passed the archived run. All 31 scenes marked deterministic still matched. The seven differences below are on the touch screen. The inputs, masks and reference images for this comparison were unchanged.

| Scenes | Differing pixels per scene | Bounds, inclusive |
| --- | ---: | --- |
| `dog-details` | 1,382 | (41, 106)–(214, 141) |
| `dog-confirm`, `dog-chosen`, `new-life`, `saving` | 319 | (41, 136)–(213, 141) |
| `home-nervous` | 290 | (80, 59)–(174, 68) |
| `home-whistle-tip` | 37 | (164, 85)–(176, 92) |

For a separate timing check, I delayed only the breed selection from frame 2,700 to 2,701 in a temporary copy of the script. Both the native run and melonDS then changed the puppy description and the narrow strip below it, in the same regions as the first five differences. Moving the initial clock forward 30 seconds in melonDS alone left all seven reference touch screens unchanged. The four bytes at `0x021A28D8` at frame 2,700 still agreed with the earlier seed observations for each emulator.

With the saved dog, melonDS reproduced both differing home messages from the native cold start, pixel for pixel, at frames 1,600 and 2,000 of the restart. These observations point to different puppy traits. They do not identify the exact event that changed the puppy selection. The seven scenes remain recorded as failures.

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
  the spinning thread when virtual time has not moved for `--watchdog-ms` and the emulation thread is in no host wait that says so (the pacer's, the pause included, and the GPU's
  fences, which have their own 10 s limit).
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
- **BIOS.** Implemented from GBATEK: WaitByLoop (a timed wait: 4 cycles an iteration on the ARM7, 2 master cycles on the ARM9), Halt, Sleep (a halt that ends when IE & IF is nonzero; on the console most of the hardware, sound and
  video included, is paused meanwhile (GBATEK, DS Power Control), while here virtual time, VBlanks and timers go on, so `OS_GetTick` moves by the length of the sleep; nothing found in the game uses the difference),
  SoundBias (steps SOUNDBIAS), CpuSet, GetCRC16, GetSineTable, GetPitchTable.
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
  interfaces, the microsecond counter, 8 KiB of RAM; transmissions run with their timing and nobody hears them; a frame to one station, a command to clients and unmodelled registers stop. Card (`card.cpp`, DS Cartridge I/O Ports, Protocol, Backup, Firmware Serial Flash
  Memory): the ROM bus with commands 00h, 90h, 9Fh, B7h and B8h (KEY2 is transparent to software, so the plain image is served; 4 KiB wrap and the 0-7FFFh redirect from GBATEK; transfer time from the
  card clock and gap 1) and the 256 KiB backup flash with READ, RDSR, WREN, WRDI, PW, PP, PE, SE, DP, RDP and busy times from GBATEK's typical figures. Display (`video.cpp`): the 2D engines'
  registers stored for step 4, POWCNT1, the gaps between registers dropped, DISPCAPCNT stops when started. Geometry (`geometry.cpp`, DS 3D Geometry Commands, Status, Matrix Stack): the packed GXFIFO
  parser, the direct command ports, the 256-entry FIFO with its 4-entry pipe, each command's cycle count, SWAP_BUFFERS holding the engine until the VBlank, the position and projection stack pointers
  and the error flag, GXSTAT, the FIFO interrupt and the DMA request; write-only controls stored. Keys (`arm7.cpp`): KEYINPUT 0x3FF, EXTKEYIN 0x7F (nothing pressed, lid open).
- **A phase 1 bug found.** IF is write-one-to-clear: a halfword or byte write merged with the register's value cleared every pending bit outside the written bytes. IoReg has a `w1c` flag now.
- **Decisions that are not GBATEK's.** The power management device's register 0 starts at 0Dh and the touch temperature channels read constants (6ACh, 6D0h): the hand-off state and calibration values
  the SDK does not depend on on this path. Busy times of the baseband (64 cycles) and RF (96 cycles) transfers are invented (GBATEK gives none). The backup image is written when the run ends (DESIGN
  asks for an atomic write after each write or erase sequence: step 5). A read of the card ROM beyond a trimmed dump gives FFh, what the full dump holds there.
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
- **The ARM7 microphone timer reload** is not reached in 1,200 frames (ARM7 timer 3 is written once, with control 0, in frame 3); a longer run reaches it at frame 1,137: answered in the step 5 phase 2 findings (reload 0xEFA3 = 0x10000 - 0x105D).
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

## Findings from step 4, phase 1: both 2D engines on Vulkan (2026-12-15)

What exists: `src/video/` (the data both composers share: `types.h`; the front end `frontend.cpp` that turns a frame's register log into the registers of every scanline, the VRAM page maps and the
window latches; the CPU reference `ppu_reference.cpp`; the known-answer tests `video_tests.cpp`; the snapshot reader and the pixel comparison), `src/graphics/` (Vulkan device `vk_device.*`, the GPU composer
`ppu_gpu.*`, compute shaders `shaders/*.comp` compiled by the SDK's glslc at build time and embedded, PNG output) and `src/system/video_system.cpp` (the machine's side: per-line state, uploads, capture).
Commands: `run --render | --reference | --check-video | --screenshots <frames> | --vk-validation | --eager-capture`, `replay <snapshot dir>`, `gx --check`, `gx --bench-dirty`.

**Evidence (all reproducible).**
- Frames 1-156 (3D off): `run --frames 156 --check-video` composes every frame with the CPU reference and the GPU and compares 2 x 256x192 pixels, the composed screen before brightness, the problem flags and
  (after a capture) the VRAM: 156 frames, 0 mismatches (`run.json` `video.mismatches_between_gpu_and_reference`); with `--vk-validation` 0 validation errors or warnings. The run stops at frame 157, which
  enables the 3D layer, naming it (`unsupported_video`: "the 3D layer (BG0 of engine A) is enabled: the rendering engine is step 4 phase 2"): a frame that needs a feature that does not exist yet is never drawn without it.
- `gx --check`: 109 known-answer cases (each BG type: text 4/8bpp with flips, palette banks, scroll, the four sizes, extended palettes with slot select, mosaic, engine B; affine with wrap, magnification,
  transposition; extended 16-bit-map, 256-colour bitmap and direct-colour bitmap in all four sizes; both large bitmap sizes; every sprite type: normal 4/8bpp in 1D and 2D mapping, flips, boundaries, X < 0,
  vertical wrap, priorities, rotation/scaling with and without double size, bitmap OBJs in 1D and 2D, extended OBJ palettes, OBJ mosaic, both time limits; windows 0/1/OBJ with wrap, X2 = 0, X1 = X2 = 0, the
  Y latch, effects switched off by a window; alpha blending, brightness up and down, clamps, semi-transparent OBJs; master brightness; display modes 0-3 and forced blank; capture modes 0-3, every size,
  wrap in the bank, overlapping read and write ranges, refusals) pass on the GPU (`gpu_passed` 109); the GPU equals the CPU reference on all 109 (`gpu_equals_reference_on_every_case`); a renderer that draws
  nothing fails all 109 (`control_...`: the harness can fail) and the comparison detects a one-pixel change in each output it compares. `selftest` (382 checks, all passing) holds the CPU reference to the
  same 109 cases plus 26 front-end cases. Every expected value in them is worked out from GBATEK's rule in the case's comment, never from the code under test.
- `replay`: `run --reference --snapshot 19,60,100,156 --screenshots 19,60,100,156` then `replay <dir>` for each: the PNGs are byte-for-byte the live run's (4 frames x 2 screens), and `gx --check --snapshot-dir ...` finds the GPU
  and the reference identical on all four. The state hash series of `run --frames 156 --state-hashes` is identical with and without `--render` and `--check-video` (`5e8158a0...`): composing does not change the guest.
- Screenshots (`data/local/screenshots`, 256x192 each): frame 19 is white on both screens (master brightness white), frame 60 the Nintendo logo on the upper screen and the copyright text on the lower one (14-15
  colours each), frame 156 white again (the fade to the 3D intro).
- Per-frame cost on the reference machine, frames 1-156: the GPU composer 0.035 ms of GPU time (median 0.0356, p99 0.0376), 0.03 ms of CPU time to record and submit (median 0.027, p99 0.093; `run --render`), the
  CPU reference 1.80 ms, the machine-side tracking (dirty scan at scanline 0, the check at VBlank, the register rebuild) 0.036 ms. These frames are nearly empty; the numbers say what the machinery costs, not a
  full scene.

**Modelling decisions** (GBATEK is silent or ambiguous; each is in the code with its reason and checked by a case):
- *Colour.* GBATEK gives no 5-to-6-bit rule: a 5-bit channel is shifted left one (white is 62, not 63), effects work in 6 bits with `>> 4`, the output widens 6 to 8 bits by bit replication (62 -> 251). Master brightness:
  up `v + ((63 - v) * f >> 4)`, down `v - (v * f >> 4)`, factors above 16 count as 16 (truncating; hardware rounding is not documented). Verify against a hardware capture in phase 3.
- *Effective scanline.* A register write on scanline y is in effect from y + 1 (VBlank writes from scanline 0). Affine reference points reload from BG2X/Y, BG3X/Y when written and at VBlank and advance by PB/PD after
  each visible line. The window Y latch: set on the scanline numbered Y1, cleared on the one numbered Y2 (Y1 = Y2: never on), compared on the low 8 bits of a 0..262 counter and carried across frames
  (so Y1 = 250, Y2 = 5 clears inside the VBlank); X: X2 = 0 means 256, X1 > X2 wraps, X1 = X2 = 0 is off. These live in the front end, which both composers share: known-answer cases cover it, but a mistake there would not be
  seen by comparing the composers.
- *Sprites.* The initial GBA timing model was superseded by the DS limits in the video audit below. That audit and the graphics audit also cover the current blend and window rules. OBJ mosaic blocks are screen-aligned.
- *Capture.* The capture reads the composed graphics screen before master brightness (6 -> 5 bits by dropping the low bit, alpha 1), source B whole line before the line is written (so an overlapping range behaves
  sequentially: `capture reads each line ...` case), blends truncating, wraps within the bank's 128 KiB, copies source B unchanged in mode 1. It runs in frame F when DISPCAPCNT bit 31 is set at scanline 0 of F;
  the bit clears at scanline 192; a start during the visible lines runs in the next frame. Capture into a bank that is not LCDC, 128-pixel-wide captures (no stride in GBATEK), source A = 3D, a FIFO source with no
  data are refused with the reason.
- *Per-line state.* Palette and OAM changes between scanlines make a new version from the next scanline (up to 256 versions a frame; `run.json` `video.per_line_state` counts them: frames 1-156 have 1 OAM change on a
  scanline and none in the palette). VRAMCNT writes during the visible lines make a new page map from the next scanline. POWCNT1 now follows the same rule (see [Bath screen transition](#bath-screen-transition)). The step 3 snapshot gap is closed for registers, palette,
  OAM and VRAMCNT (snapshot format 2: `snapshot_format.txt`) and DETECTED for VRAM: VRAM written by a CPU between scanline 0 and VBlank is not in the frame (it is composed from VRAM as it was at scanline 0);
  where the write landed on a page the composition read, the reference (which records the pages it reads) stops the frame; GPU-only runs count such frames (`frames_where_that_cannot_be_told_gpu_only`). Frames 1-156 have none.
  Proposal for step 6: a store-address check in the emitter (`(address >> 26) == 1`, free on the fast path) would log the scanline of each VRAM store and make this exact; it needs the translated code regenerated.

**Dirty pages (`gx --bench-dirty`, this host).** A GPU mirror of the nine banks is kept and only the pages written since the last frame are uploaded (frames 1-156: 17 pages after the first full upload of 164).
`GetWriteWatch` does not work on the file-mapping views the machine's memory is made of (error 87). Candidates, measured: scanning the 164 pages against a shadow copy 11.4 us a scan, twice a frame (at scanline 0, which
finds the pages to upload, and at VBlank, which finds mid-frame writes) plus a 0.05 us palette/OAM check on each scanline (9.9 us a frame); write protection costs 0.5-7.5 us to protect one page in 1-16 views and
3.3-10.3 us for the protect + first write fault + unprotect round trip, and a page has to be protected again each time it was written and every view of the 4-8 mirrors a VRAM page has takes a call: 80-1,200 us a frame
to re-arm everything, or per written page a fault in the middle of a guest store (a game streaming 30 tiles pays 30). The scan is chosen: 23 us a frame fixed, deterministic, no fault handler in the hot path, exact at scanline 0.

**Display capture design (`--eager-capture` selects the simple alternative).** The capture is a compute pass on the GPU that writes into the VRAM mirror, so the next frame's composition reads it with no copy. The game
must also see the exact bytes: the pages the capture wrote become GPU-owned and inaccessible to the CPUs (`VirtualProtect` on every view of both CPUs and on the host's own mapping, which the new views of a later VRAMCNT
remap inherit); the first access of any kind (guest load or store, DMA, a device) faults, the fault handler waits for the GPU (time-limited), copies the pages into the guest's memory, lifts the protection and the access
repeats. Nothing waits in a steady state in which the CPUs do not touch the captured pages (the usual 3D game: capture one frame, display it the next); when they do the cost is one sync, 0.22 ms for a 256x192
capture (24 pages, `gx --check` `capture_sync.sync_ms`), at the access. It is deterministic: the access that syncs and what it reads are fixed by the guest's program, not by timing. The dirty scan skips owned pages;
a guest write after the sync is found by the scan and uploaded. Runs that read VRAM themselves (`--reference`, `--check-video`, `--screenshots`, `--snapshot`, `--state-hashes`) use the eager mode. Tested by `gx --check`:
a capture on the machine leaves 24 pages owned and protected; the first guest read sees `0x83e0` (the captured green) in both the first and the last word, one sync, protection gone; the mirror equals the guest's VRAM
after a guest write; the lazy and the eager mode give identical words. End to end with the game needs the 3D layer (phase 2): the first capture is at frame 170. Windows only (Linux has no handler: lazy mode is off there).

**Threads.** The composer runs synchronously in the emulation thread at VBlank (record, submit, no wait except for a read-back); pipelines, descriptors, buffers and command buffers are created in the constructor and
never later; a wait has a 10 s limit and a failure or timeout stops the run as `gpu_fault` naming the last 24 dispatches (and, on NVIDIA, the checkpoint the GPU reached); `--vk-validation` counts validation messages by id
in the report. A render thread is not added: the composer's cost per frame is 0.03 ms of CPU, below what a thread would save.

**Open (phase 1).** The 3D layer, the 3D source of capture and the main memory display FIFO's DMA are refused. Frames after 156 need phase 2. The colour widening and the brightness rounding need a hardware reference.
The front end is shared by both composers. The sprite time limit and the bitmap OBJ alpha are models.

## Findings from step 4, phase 2: the geometry engine and the 3D rendering engine (2026-12-15)

What exists: the geometry engine (`src/video/geometry.cpp`, `gx.h`: matrices and stacks, vertex transform, lighting, texture-coordinate transforms, primitive assembly with strips, culling,
clipping, viewport, the test commands, the polygon and vertex RAM limits, the SWAP_BUFFERS list with opaque-first Y-sorting), driven from `system/geometry.cpp` behind step 3's FIFO, pipe and
timing (the old command-counting model is gone: the engine runs each command with all its parameters when its time comes); every result register is computed (GXSTAT's stack bits, bit 0 test busy and
bit 1 box-test result, RAM_COUNT, POS_RESULT, VEC_RESULT, CLIPMTX_RESULT, VECMTX_RESULT, DISP3DCNT's status bits 12-13); the CPU reference rasteriser (`rasterizer_reference.cpp`); the GPU
rasteriser (`graphics/shaders/r3d_{clear,lines,final}.comp`, `r3d_common.glsl`, `ppu_gpu.cpp`); the 3D layer in both 2D composers (engine A BG0, alpha blend with the layer below, capture source A).
Where GBATEK is silent the code follows melonDS 1.1 (GPU3D.cpp, GPU3D_Soft.cpp, GPU2D_Soft.cpp, read as evidence, rewritten here, each function naming its counterpart; none copied).

**Evidence (reproducing commands).**
- `gx --geometry`: 22 geometry cases (matrix load/multiply/scale/translate, stacks and their errors, mode 2, CLIPMTX, POS/VEC/BOX tests, lighting, primitive assembly, culling, the clipper's new vertices
  worked out by hand, the viewport, texture coordinates, polygon RAM limit, the swap order) and 9 rasteriser cases on the CPU reference, all passing (`selftest` includes them: 416 checks).
- `gx --check`: the same rasteriser cases pass on the GPU; the GPU equals the reference bit for bit on 400 random scenes built through the geometry engine (75,912 polygons, 19,660,800 pixels, 0 differing;
  45,907 textured polygons of every format incl. 6,667 compressed 4x4, 36,582 translucent, 887 wireframe, 2,814 shadow and 1,971 shadow-mask polygons, 3,299 clipped or strip polygons, 109 W-buffer, 192
  anti-aliased, 203 edge-marked, 156 fogged, 140 toon, 127 highlight and 40 clear-image scenes).
- The game: `run --frames 3000 --check-video --vk-validation` composes every frame with the reference and the GPU: 3,000 frames (2,844 with 3D, 321,332 polygons), 0 mismatches of the screens, the 3D image,
  the VRAM mirror and the captured VRAM, 0 validation messages. `replay` of snapshots 175, 300 and 399 (format 3 holds the polygon list) gives PNGs byte-for-byte equal to the live run's and
  `gx --check --snapshot-dir` finds GPU and reference identical.
- A plain `run` (the GPU renders by default; `--no-render` is the old stop) goes past frame 170 with display capture working and runs 30,000 frames (501 virtual seconds) without stopping, the frontier queue empty:
  the game draws the intro (the house and door, 3D, from frame 157), captures 275 times in the first 1,200 frames and from about frame 450 waits at "Please knock!" for the touch screen: the next frontier is
  scripted input (the touch, SPI and key registers are implemented and polled: `hardware.input` 3 of 4 hit). Screenshots: frames 158, 175, 300, 399, 600, 12000 in `data/local/screenshots`.
- Lazy capture end to end: `run --frames 1500 --vram-hashes 171,172,200,300,500,700,1000,1190` in the lazy mode, with `--eager-capture` and with `--check-video` give the same VRAM hash at every one of those
  frames and at the end (e.g. 171 `369370bd`, 300 `02097b93`, 1500 `651e02d7`). In the lazy mode a guest access caused 0 syncs in 30,000 frames (275 captures left on the GPU, at most 48 pages owned at once): the game
  never reads a captured page itself in this scene; the 5 syncs in the hash run are the forced ones.
- A guest access to the capture destination while the capture is writing (the destination's pages are protected from scanline 0 to VBlank of a capturing frame): 0 in the 275 captures of the run
  (`display_capture.guest_accesses_to_the_destination_while_a_capture_wrote_it`); the reference and check runs would stop on one, GPU-only runs count it.
- The state hash series is identical across runs and with `--check-video` and, for frames 1-169, with and without rendering (it changed from step 3's because the geometry engine's state is hashed now).

**Bugs the checks found.** The vertex texture coordinate's second component was lost when a polygon was clipped (a 4-byte copy of two 4-byte fields): every texture had streaks until fixed; the default
viewport's Y was inverted; the reference kept the previous frame's captured VRAM when a frame did not capture (the GPU did not); a detached watchdog thread could read the freed machine at exit (a segmentation
fault in about 2 of 100 short runs with `--reference --snapshot`; the thread is joined now, 0 in 200).

**Modelling decisions.** The 3D engine widens a 5-bit colour as `(c << 1) + 1` for c > 0 (31 -> 63), the 2D palette path as `c << 1` (31 -> 62): two rules, both from melonDS, to be checked against hardware in phase 3. The 3D
layer's blend with the layer below is melonDS's ColorBlend5 with its rounding (`+ 0x10 >> 5`) whatever BLDCNT's effect and the window's effects bit say, while phase 1's 2D effects truncate (phase 3 decides
both). The depth and sorting choices now apply to the following list (see the video audit below). A polygon's registers are latched at the VBlank that swaps (melonDS VBlank()); the list drawn in frame F is
the one swapped at the previous VBlank. The GPU draws each scanline from scratch (edges set up at that scanline, no state carried between scanlines): equal to the reference's stepping (which follows melonDS); the
shadow stencil row is cleared at the start of each scanline in both (melonDS carries it, and the "previous polygon was a mask" flag, across scanlines: a case where the last polygon on a scanline is a mask differs).
RDLINES_COUNT (0x04000320) returns 46, the fewest lines the renderer was ahead during the previous frame when it never falls behind (GBATEK, DS 3D Status; the game never reads it); the polygon-pipeline timing details are not modelled (the nominal per-command cycles of step 3 stay).

**Measurements** (this host, the intro scene: 4,566 geometry commands and up to 449 polygons a frame). Geometry engine arithmetic 0.137 ms of host time per frame (rdtsc around each command, calibrated;
includes the timer's own cost); CPU reference 2D + 3D 4.2 ms a frame; GPU composition median 3.35 ms (p99 5.6 ms), of which the three 3D passes median 3.18 ms (p99 5.5 ms, max 6.4 ms): one invocation per scanline
walks the polygon list serially, which leaves the GPU nearly idle (a step 6 item: tiles or binning); the render call's CPU time median 1.5 ms is mostly the wait for the previous frame's GPU work; capture syncs
0 a frame. Frames per host second 3,000 in 9.6 s (the render, not the machine, limits them).

## Findings from step 4, phase 3: references, scripted input and the first reference set (2026-12-15)

**What exists.** `tests/README-input-script.txt` (format version 1, parser `src/common/input_script.h`, shared with the harness) and `nintendogs-tool run --script`; `tools/melonds-frames/` (melonDS 1.1's core,
headless; README there); `nintendogs-tool compare` and `knowledge/references.json` (42 scenes); `run --capture` and `frame`; `tests/first-set.cmd` runs the whole first set (harness, our run, compare) from the ROM: exit 0,
42 of 42 scenes match. Reproduce: `cmd /c D:\nintendogs-recompilation\tests\first-set.cmd` (about 3 minutes).

**Scripted input.** Events apply at the start of scanline 0 of their frame (`line` moves them), through KEYINPUT, EXTKEYIN (X, Y, the pen bit 6 low while down, the hinge bit 7), the touch controller (16 ADC counts a
pixel: the synthesised calibration is exact, and melonDS's reading of a pixel is the same) and the key interrupt (KEYCNT bits 14-15), and the lid's opening raises the ARM7's interrupt 22. Deterministic: the same script
gives the same state hashes. `mic`, `blow` and `voice` are rejected naming step 5. The script that reaches every first-set scene needs no microphone: A knocks (a stylus tap on the door does not), then taps on the
dialogs' arrow at (208,164), Buy (45,75), the breed (130,53), the puppy (40,78), Confirm (73,160) and Yes (71,165); the puppy's name is taught by voice after the Whistle, so the set ends at the home screen.

**The melonDS harness.** Direct boot with FreeBIOS and melonDS's generated firmware (no dumps). Matched to our synthesised machine: the 0x100 user-settings bytes (owner, birthday, language, touch calibration), the RTC
(2000-01-01 00:00:00, 12-hour), a blank 2 Mbit flash save, and the wireless MAC address (below). Frame F is the F-th `RunFrame`; its framebuffers hold the 192 visible lines whose VBlank is number F: the numbering of
`run --screenshots`. 9,150 frames take 84 s on melonDS, 40 s here (GPU rendering on).

**Frame alignment.** The two timelines differ: translated code counts no cycles, so every load-bound wait (the logo hold, the card reads between scenes) is shorter here (the Nintendo logo holds 47 frames here, 170 in
melonDS) while frame-counted animations are identical. After an input both game logics answer in the same frame (the offset returns to 0 after the knock). So `compare` aligns each scene on identity, not on a frame
number: `run --frame-hashes` and the harness's `--hashes` write an FNV-1a of each screen for every frame; for a scene, the frames of ours inside the scene's search window whose two screens equal the reference's
are the candidates, the one whose +-4 neighbours agree with the reference's neighbours best is chosen (ties: nearest the expected offset), and the two PNGs are then compared pixel by pixel per screen, with masks and a
tolerance (default 0). When no frame is identical the nearest by differing pixels is taken from the images of the window (`run --screenshots refs` writes the windows the catalogue asks for). The diff is written as
ours | reference | difference (`data/local/compare/<id>.png`).

**Result.** 31 scenes, all of boot (white, logo fade in/steady/out, the fade into the house, the walk up to the door in 3D, "Please knock!", the door opening and the hall in 3D) and the kennel up to the breed list, match
melonDS bit for bit on both screens, with the offsets -39 .. -188 frames in the load-bound boot and 0 from the knock on; 602 consecutive frames of 3D (the house walk) are identical. 11 scenes (the puppies, from
"Which dog would you like?" to the home screen) have random content and are compared with the 3D view masked (and the three puppy faces / the dog's icon where the coat shows): those match too; the unmasked
differences are exactly the 3D view and the coat colours. The timeline matches hash by hash in 2,758 of the first 8,900 melonDS frames and the bottom screen alone in 7,497.

**Why the puppies differ (not a rendering difference).** The game draws the puppies' coats, personalities and movements from its random number generator. Its seed block is at 0x021A28D8: melonDS 37 00 00 01, ours
1B 00 00 01 at frame 2700 (found by diffing the two machines' main RAM at the frame before the first visible difference: 62 words differ of 1M, tick counters and this). The low bytes are the wireless MAC address (it
was 11 22 33 in melonDS's default firmware: with ours in both, the puppies' personalities and the text on their detail screen became identical), the high byte a time-dependent value; changing `--rtc` by 30 s changes the
same words in both emulators by the same amount. What stays different is a value read at a different point of the frame: the translated code takes no time, melonDS's takes the cycles of the instructions before the
read. By design (DESIGN.txt section 3), not a bug; those scenes cannot be reproduced exactly by an emulator that does not count CPU time, and `references.json` says so in `notes` and masks only what depends on it.

**Fixes the first set forced.**
- The bitmap sprite alpha: the boot fade (frames 360, 362, 364 of melonDS) differed because bitmap sprites blended with BLDALPHA's EVA/EVB; melonDS's rule (alpha 0 hides the sprite, otherwise EVA = alpha + 1, EVB = 16 - EVA,
  BLDALPHA ignored, a second target needed below) makes the game's fade between two bitmap sprites smooth where BLDALPHA's flickers one frame in two. GBATEK gives no rule. Implemented in the reference and the GPU
  (`ppu_reference.cpp`, `sprites.comp`, `compose.comp`: the alpha rides in spare bits of the sprite word); 4 known-answer cases. Open until hardware.
- Rounding of the 2D colour effects (phase 1's truncation was a placeholder): alpha blend `(a * EVA + b * EVB + 8) >> 4`, BLDY brightness up `+ ((63 - c) * f + 8) >> 4`, down `- (c * f + 7) >> 4`, master brightness up
  bias 0, down bias 15 (the exact result rounded down): melonDS's biases. The first set's fades (master brightness up) cannot tell the readings apart, so this too is open until hardware.
- The 3D colour widening `(c << 1) + 1`, the 2D `c << 1` and the 3D layer's ColorBlend5 whatever BLDCNT says stay: every 3D scene of the set (textured, lit, translucent) is bit-identical with them.
- The ARMv4T indirect call idiom `ADD LR, PC, #0; BX Rn` (the SDK's second ARM7 interrupt dispatcher, 0x038065cc) was unknown: a key press made the ARM7 take it (`return_mismatch`); it is `links_from_pc` now. The
  dispatcher ends the interrupt with `bxeq r0` at 0x038065d0, r0 = 0x037fb4ac, the first dispatcher's shared epilogue, which never returns through LR: it pops the LR the dispatcher pushed (`ldr pc,[sp],#4`, 0x037fb540)
  and so returns to the interrupt entry's BIOS return address. That one call unwinds to an outer frame; it is the only one, and it is allowed narrowly: `knowledge/hints/outer_frame_returns.tsv` lists the site (CPU, call
  address, callee, `irq_entry`, the disassembly as evidence; a stale row stops `recompile`), only a listed site emits `unwind_return`, every other call through a register keeps `stop_return_mismatch`, and
  `unwind_return` allows the return only when the call went to the listed callee and a native frame on the running guest thread expects the address: the interrupt entry pushes a `ReturnFrame{kBiosIrqReturn}`
  (a chain on the fiber's host stack, `Context::frames`, saved and restored across a thread switch), so a `got` that no active frame expects stops with ReturnMismatch. `thread_entry` no longer dispatches whatever its
  function returns: only the context's own exit address is accepted (the LR the loaded context carries), anything else stops. `run.json` lists each unwind per CPU (`calls_that_unwound_to_an_outer_frame`: site,
  expected, returned to, count; 1,154,481 at 0x038065d0 on the ARM7 and nothing on the ARM9 in the first set's 9,150 frames). 6 runtime and 3 emitter selftests. The instruction tests decode the instruction again,
  so a test never sees the idiom.
- A wait loop that calls a function which checks GXSTAT bit 27 and only then goes on (the SDK's G3X_GetClipMtx and its kind, 13 loops) is a polling loop now (`polling_loops.tsv`: kind gxstat): the puppy choice hung
  in `while (GetClipMtx() != 0)` because nothing advanced virtual time.
- Byte reads of the readable display registers (the game reads engine B's WININ a byte at a time from 0x02007848) read that byte of the register (`subword`); melonDS's GPU2D Read8 does the same.
- Input: EXTKEYIN's pen bit is bit 6, the hinge bit 7 (the first draft of the application had the pen low bit wrong).

**Review notes.**
- Shadow stencil: `shadow_stencil_carry` finds, from the polygon list alone, the scanlines where melonDS's carried stencil state (its row is cleared only when the previous polygon drawn was not a mask; rows alternate
  by scanline parity) could differ from our per-scanline clear: a first mask arriving with the flag still set, or a shadow polygon before any mask of its line. Exact modelling needs the stencil of two scanlines ago,
  which only a serial rendering of the scanlines gives; the GPU renders them independently, so it is detected, not modelled. `run` reports `video.shadow_stencil` (frames with shadow polygons, frames and lines
  affected, the first). The first set (9,150 frames, the house, the kennel, the puppies, the home) draws no shadow volume: 0 of each. 6 known-answer cases.
- The first set requested W-buffering on all 8,869 swaps in this run. The video audit below documents when the selection takes effect.
- Texture VRAM: the 3D reference's `tex8`, `pal16` (and so the clear image) mark the 4 KiB pages they read in `vram_pages_read`; a write to one of them during the visible lines is the same problem as on the 2D side
  and stops reference and check runs, naming the page and bank (GPU-only runs count it). In the first set one frame (4896, the load after "Your new life...") writes bank H (engine B's extended palette) during its
  visible lines. The write's line is not known, so the reference renders the frame twice, with the VRAM as the lines began and as they left it: the true output is, line by line, one or the other, and the two
  renderings are identical (both screens, the 3D image, the pre-brightness screen), so the write cannot have changed the frame whenever it came (`video.mid_frame_vram_writes_proved_harmless`, the frame listed).
  Where they differ the run still stops (`--survey` goes on, a diagnostic). Our frame 4896 equals melonDS's frame 4899 on both screens (a static "Saving..." scene: 4896-4902 are all identical;
  catalogue scene `saving-bank-h-write`). Hardware reads textures live from about line 215 of the previous frame; melonDS snapshots them at 215; this model at the frame's line 0. The first set does not tell
  them apart.
- With `run --script tests/scripts/first_set.txt --frames 9150 --check-video --vk-validation` (no `--survey`): 0 mismatches between the GPU and the CPU reference, 0 problems, 0 validation messages (`gx --check` covers the known answers and the 400-scene
  differential).

**GPU 3D time and a tiling proposal (a step 6 item; superseded: the polygon pass now runs a workgroup a scanline, see the performance round of 2026-12-18).** On the first set the GPU's three 3D passes take a median 3.85 ms (p99 8.9, max 9.6 ms) with up to 1,426 polygons in a frame, composition included a median 3.98 ms
(p99 9.0): the budget is 1.000 ms at 1x. `r3d_lines.comp` runs one invocation per scanline (192) and each walks the whole polygon list, testing every polygon against its line, setting its edges up from scratch and drawing
its span serially: the GPU is nearly idle and the heaviest lines set the time. Proposal: (1) the CPU already knows each polygon's y range when it uploads the list: bin the polygons into per-scanline lists in submission
order (CSR: counts, offsets, indices) so a line walks only its own polygons (the walk shrinks from the list to the polygons covering the line); (2) split each scanline into x tiles of 32-64 pixels, one invocation per
(line, tile), with the tile's depth, colour and attribute pixels in shared memory, and bin each polygon to the tiles its x extent touches (a conservative extent from the vertices, per line); a span is set up whole
in every tile that holds a piece of it and the anti-aliasing coverage `xcov`, which the reference accumulates pixel by pixel along the span, is evaluated in closed form from the pixel's distance to the span's start
(the slope is an integer), so tiles are independent and the result stays bit for bit the reference's; (3) keep polygon order within a tile (depth and blending are order dependent), and parallelise only across
lines and tiles (768-1,536 invocations instead of 192); (4) the final pass (edge, fog, toon, anti-aliasing) is per pixel already. Expected: the walk drops by the ratio of the list to the polygons on a line (about 5-10 here)
and the invocations are 4-8 times as many: the target for the 3D passes is under 0.5 ms. Measure with the same first-set run.

**Commands added.** `run --save file.sav` starts a headless run from a backup image (a copy: the file itself is never touched), `run --touch-trace file [--touch-trace-frames A-B]` records every touch controller conversion and EXTKEYIN
read with its virtual time and ARM7 address, `compare a.png b.png --rect x,y,w,h` counts only a rectangle (step 5, phase 1). `run --script file`, `--screenshots` ranges (`A-B/STEP`, or `refs`: the catalogue's windows), `--screenshot-dir`, `--frame-hashes file`, `--ram-dump frame:file,..` (main RAM at the end of
those frames; the harness has `--ram-dump FRAME,..` too), `--capture frames` (full captures in the snapshot format, `data/local/captures/frame_<n>_frame`, and `captures/summary.tsv`: a line for every VBlank with the
commands, polygons, register writes, palette and OAM versions, VRAM pages changed, mid-frame writes, capture and problems). `frame <capture dir>` takes a capture apart (both engines' registers and the lines where
they change, the polygons with their attributes and the shadow findings, `--polygons`, `--lines`, the reference's problems); `frame <dir> --pixel top,128,100` traces one pixel through the six layers (enabled, allowed
by the window, the colour, the priority, the top two layers and the rule that coloured it, before and after master brightness) and, when engine A shows the 3D layer there, through every polygon that reached the
pixel (depth test against the buffer, the interpolated vertex colour, the texture coordinate, the texel and its alpha, the polygon's pixel and alpha, the engine's final pixel).
`compare a.png b.png [--tolerance n]`, `compare --refs file --ours dir [--scene id,..]`, `compare --sheet dir --frames list --out file.png` (a contact sheet), `compare --reference-frames` (the list the harness takes with
`--frames @file`).

**Open item: the dog is not yet checked against a reference.** The puppy scenes mask the whole 3D view, so the dog's rendering is checked only GPU against our own CPU reference (and the 3D engine against melonDS only
on the deterministic scenes: the house, the door, the hall). Plan for step 5, where saves land: write one backup image (a save with a dog already in it, made by playing it through once in either emulator) and load the
same image in both (`run --save`, the harness's `SRAM`), so the dog comes from the save and not from the random number generator, then compare the home scene with as little masked as possible (the dog's pose still
depends on the frame it was loaded at, which `compare` aligns by identity). An exact seed match is not achievable cheaply: the harness has a diagnostic `--poke FRAME:ADDR=VALUE,..` (never part of a result); poking
our values for all 62 words of main RAM that differ at frame 2700 into melonDS leaves the first differing frame where it was (2761), so the remaining difference is in state outside main RAM (the timers, the CPUs'
registers at the read), which a machine that counts no cycles does not reproduce.

**Limits.** The reference set is melonDS's, not hardware's: `hardware_confirmation` in `references.json` lists what only footage can settle (the bitmap alpha rule, the effects' rounding, the 3D layer's blend, the shadow
stencil carry, when textures are read). The 11 puppy scenes are compared with the random content masked; the microphone scenes (teaching the name) are not reached. melonDS's timing is its own: the
two timelines are aligned by identity, so a scene whose frames never coincide is compared by nearest pixels and reported so. A mid-frame write to VRAM the frame reads is detected, not applied per line.

## Video correctness audit (Windows x64)

Reviewed all 19 files under `src/video`, including the test drivers, and checked the machine and Vulkan code that shares their inputs.

- **Cartridge.** Checked the AD5E cartridge ID and seven FAT entries against `nitrofs_index.tsv`. Their TEX0 dictionaries contained 54 textures in formats 4, 5 and 6.
  The dog model at file 728 has one 1,308-byte mesh command list. With a projection chosen to keep the mesh inside the view and both faces enabled, its 243 non-padding commands
  produced 72 vertex submissions and 52 triangles, matching the MDL0 counts. An independent decoder agreed with both rasterisers on all 4,096 texels of its 64×64 compressed texture.
  The file offsets and command packing follow [GBATEK's model and geometry sections](https://mgba-emu.github.io/gbatek/).
- **Geometry.** A far-plane rejection used to leave two shared strip vertices in the next clipping pass. The clipper now stops on rejection, bounds its output and uses full-width
  distances. Matrix products and direction tests retain the required low bits without signed overflow. VEC_RESULT extends bit 12. [GBATEK's SWAP_BUFFERS description](https://mgba-emu.github.io/gbatek/#ds3ddisplaycontrol)
  assigns both parameter bits to the following list and describes the lock on an incomplete primitive. Completed strips have two shared vertices left over and can swap normally.
- **Memory limits.** The [NITRO Programming Manual](https://www.scribd.com/document/52151943/NDS-NITRO-Programming-Manual-V1-44), pp. 220–222, describes three limits.
  There are 2,048 ordering slots, a 40 KiB polygon area and 6,144 vertex slots. A triangle needs 20 bytes of polygon storage and each extra vertex adds four.
  Connected quads therefore stop at 1,706. Sharing ends at clipping and, in Z mode, across a change of stored W precision. After overflow the list stays closed until the next swap.
- **Sprites.** Table 5-8 of the same manual gives six cycles per dot and a six-cycle setup. The two budgets are 2,124 cycles or 1,530 when DISPCNT bit 23 excludes HBlank.
  A skipped entry costs two cycles. The precise cut-off with disabled entries and a partly visible last sprite remains a hardware check.
- **VRAM and capture.** The CPU and both renderers now use one table for the extra mappings of banks F–I, following [melonDS 1.1's bank mappings](https://github.com/melonDS-emu/melonDS/blob/1.1/src/GPU.cpp#L553-L764).
  Frame copies own their copied bytes. Capture follows the [scanline order](https://github.com/melonDS-emu/melonDS/blob/1.1/src/GPU2D_Soft.cpp#L159-L235).
  An independent pixel check covered all four capture sizes at all four destination offsets and a bank remapped to a bitmap after 64 lines.
- **Replay and diagnostics.** Snapshot loading bounds reads, checks record layout, chronology, register values, polygon flags and vertex data. Nine altered inputs failed as expected.
  Pixel traces keep the source polygon index and report rejected translucent pixels. A failed or incomplete render can no longer pass a comparison just because both outputs are empty.

**Verification.** The Windows build passed `selftest`, all 37 checks in `gx --geometry`, 114 2D cases, nine GPU raster cases and 400 generated scenes
(75,912 polygons and 19,660,800 3D pixels, no differences). The geometry code also passed an undefined-behaviour sanitizer run on 25,000 clipping inputs and 4,000 command batches.
The first-set script ran for 9,200 frames with zero CPU/GPU disagreements. All 43 selected reference scenes matched under their existing masks.
Both renderers reproduced both live screen hashes for snapshots at frames 508, 509, 1,203, 1,204, 3,011 and 3,012. The final build reproduced the checked run's complete screen hash log.
Leaving all 427 captures on the GPU produced the same VRAM hashes at all six requested frames. All eight shader stages validated. Vulkan reported no validation errors and three loader warnings
about the name of the installed Galaxy overlay layer. These checks do not establish hardware parity for masked movement, line cut-offs or capture timing.

## Graphics correctness audit (Windows x64)

The audit covered all 23 files under `src/graphics`, including the two shared GLSL headers. These findings supersede the early assumptions in step 4.

- **Cartridge evidence.** The AD5E allocation table agreed with the index for files 728, 955, 956, 963, 964, 967 and 968. Their model dictionaries contained 54 textures using formats 4, 5 and 6.
  A separate check took just the 1,024 bytes of texel indices, 512 bytes of block attributes and 544 bytes of palette from file 728. Decoding the blocks with
  [GBATEK's texture rules](https://mgba-emu.github.io/gbatek/#ds-3d-texture-attributes) gave the same colour and alpha as both renderers at all 4,096 positions.
- **2D and capture.** Checked `sprites.comp`, `compose.comp`, `capture.comp` and `ppu_common.glsl` against the CPU reference,
  [GBATEK](https://mgba-emu.github.io/gbatek/) and [melonDS 1.1](https://github.com/melonDS-emu/melonDS/blob/1.1/src/GPU2D_Soft.cpp#L33-L475).
  A semi-transparent OBJ over a second target blends even when the window disables regular effects. Otherwise brightness can apply. Display mode zero and a powered-down engine B stay white.
  Capture reads the bank selected on each line. VRAM display ignores the read offset. A 128-pixel destination packs rows while VRAM reads use 256 pixels per row. The blend adds 8 before shifting by four.
  Source B alone needs no 3D image. The workgroup orders each line's storage accesses before synchronising. `references.json` tracks the rules that still need a physical DS check.
- **3D.** Checked `r3d_common.glsl` and the clear, lines and final passes against the reference. Clear initialises both layers, clipping keeps edge walks inside the scanline,
  and edge marking changes coverage locally while neighbours read polygon IDs. All 9 known answers and 400 differential scenes passed, including 75,912 polygons and 19,660,800 pixels.
- **Submission and memory.** Reviewed `ppu_gpu.*`, `vk_device.*`, `vk_vma.cpp` and `present_ring.*`. Readbacks and normal shutdown collect every pending frame in order.
  The asynchronous first-set run timed all 9,200 frames. All 427 captures remained on the GPU until needed. VRAM hashes matched the checked run at frames 170, 500, 1200, 2000, 5000 and 9200 and at exit.
- **Presentation.** Reviewed `presenter.*`, both present shaders, `overlay_layer.*` and `png.*`. Each window binds a pipeline for its own
  [attachment format](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDraw.html). Rebuilding follows the [swapchain retirement rules](https://docs.vulkan.org/refpages/latest/refpages/source/VkSwapchainCreateInfoKHR.html).
  SDL's [window](https://wiki.libsdl.org/SDL3/SDL_GetWindowDisplayScale), [cursor](https://wiki.libsdl.org/SDL3/SDL_CreateSystemCursor) and [clipboard](https://wiki.libsdl.org/SDL3/SDL_GetClipboardText) calls run on the main thread.
  A hidden two-window check exercised screen swaps, overlay drawing, PNG round trips, a paused screenshot and 15 frame callbacks including a frame with both views at zero width.
  Both surfaces offered BGRA and RGBA. A separate check restricted each window to one of those supported formats and changed the primary format twice with the overlay open.
  All 393,216 pixels across the four rotations and two windows matched the screen coordinates. An invalid large bitmap on an earlier or final frame retained its error through readback and shutdown.

`selftest`, `gx --geometry`, all 114 2D cases in `gx --check --vk-validation` and Vulkan 1.3 SPIR-V validation of all eight stages passed. With `tests/scripts/first_set.txt`,
`run --frames 9200 --check-video --vk-validation` had zero mismatches or unsupported frames. All 43 reference scenes matched. Synchronisation validation reported zero errors.
The loader warned about the installed Galaxy overlay layer's name. Physical DS behaviour outside the recorded scenes remains unverified.

## Findings from step 5, phase 1: play on Windows (2026-12-15)

**What exists.** `nintendogs.exe` (`src/play.cpp`, `src/ui/`) plays the game in an SDL3 window; `Play.cmd` starts it. Settings are `data/user/settings.json` (`src/ui/settings.*`: the layout, window sizes, VSync, key presets and overrides,
gamepad layout, cursor, confinement, the controller pointer, the clock offset), the save is `data/user/save/nintendogs.sav`, screenshots are `data/user/screenshots/`. There is no sound (phase 2) and no overlay (phase 3). Dear ImGui 1.93.0 is
pinned and built into `nintendogs` (`third_party/imgui`) but draws nothing yet. `Install.cmd` now also runs `recompile --stage all` and builds again, so that `Play.cmd` works after it.

**Threads, and why.** The main thread owns SDL (windows, events, gamepads, hotkeys, settings), the emulation thread runs the machine (boot, fibers, both CPUs, the events) and nothing else, the presenter thread owns the swap chains, and the
save writer owns the disk. The emulation thread never waits for a window, a monitor or a disk:
- *Frames.* The composer's command buffer copies the two screens (2 x 256x192 RGBA8 words, engine A then engine B) into one of four slots of the present ring (`src/graphics/present_ring.*`) and signals a timeline semaphore; the presenter's
  submit waits for that value **on the GPU** and draws from the slot's buffer with a fragment shader (`present.frag`: nearest, sharp bilinear or bilinear, the stylus cursor). Nothing is copied to the CPU for display. A frame the monitor
  never showed is replaced by the next (counted as `dropped`), so a slow monitor costs frames on screen, never guest time; in a scripted run the ring is lossless instead (the composer waits for the presenter to take each frame).
- *One queue.* The device has one queue (the composer and the presenter both use it), so `vkQueueSubmit2`, `vkQueuePresentKHR` and the idle waits hold one mutex (`vk_queue_mutex`). The validation layer found the one thing that did not (the presenter's
  `vkDeviceWaitIdle` at its first swap chain, while the composer submitted: "VkQueue simultaneously used in two threads"); those waits are now queue waits under the mutex, only at a swap chain's creation. `--vk-validation` on the window build
  (`nintendogs --vk-validation`, counted in `data/local/reports/nintendogs.json`) gives 0 errors and 0 warnings over 1,500 scripted frames and over a run that cycles all five layouts, creating and destroying the second window, rotating and changing the filter.
- *Pacing* (`src/system/pacer.*`). The virtual clock follows the host clock (`origin + cycles / 33,513,982 Hz`). The machine calls the pacer when it advances to the next event. **A VBlank is waited for to the microsecond** (sleep to a millisecond short with a
  high-resolution waitable timer, spin the rest; the timer's wake-up is late by up to 0.6 ms) and **everything else is batched**: after a wait the machine runs on through the events of the next millisecond without waiting again (`horizon`), so a wait is about
  once a millisecond of virtual time, and an event is never behind its host time by the pacer's doing. (The first version waited for each event to a millisecond before its time, which is a lockstep with the host one event behind: 10.8 million waits in a
  154 s run and the emulation thread 92 % busy spinning, 142 s of CPU. With the batch: 135,527 waits, 34.6 s of CPU, 22 %.) The host's refresh rate, VSync and the presenter never enter this: a run of 2,400 frames takes 40.11 s of host time with VSync on (FIFO)
  and off (mailbox) on a 144 Hz monitor, for 40.112 s of virtual time, VBlank lateness mean 13 us, p99 167 / 122 us, max 7.6 ms (the first seconds' loading). A host stall of more than 250 ms moves the origin (counted as a resync) instead of fast-forwarding. The
  overlay will call `Pacer::pause()` / `resume()` (F2 does now); the RTC (`rtc_base`, `src/system/arm7.cpp`) reads the host clock plus the setting's offset and does not stop. A hang watchdog beat counts a pacing wait as progress.
- *Input.* The host stamps every event with the steady clock (SDL's own event timestamp, which is when the OS delivered it, mapped to the steady clock once per loop); `src/system/live_input.*` is a single-producer ring to the emulation
  thread, which applies buttons at the next scanline (`live_input_line`, as `input_script_line` does) and puts stylus events on the virtual clock (`src/ui/pen_track.*`). The touch controller's conversion (`touch_transfer`) asks the track
  for the stylus at the virtual time of **that conversion**, interpolated between the events around it (a drag keeps its speed whatever the game's sampling rate); the X, Y and pressure conversions of one sample (within 0.5 ms) share one answer, and
  the pen line (EXTKEYIN bit 6) is the same track at the scanline's time. **Minimum pen-down and pen-up durations** keep short taps and lifts from vanishing between the game's samples: a touch lasts at least 2 frames from its start (a lift that
  comes sooner is delayed to that time, the stylus staying where it was) and a lift lasts at least 2 frames (a touch that begins sooner starts when they are over). An event stamped earlier than a sample the game already took counts from that sample on
  (causality), and events stay in time order. The track is a fixed ring of 512 events: the emulation thread allocates nothing when input arrives.
- *Saves.* `SaveWriter::poll` runs at every VBlank on the emulation thread: when the card's chip is idle (between commands) and its image has changed since the last handover, the 256 KiB image is copied into a buffer reserved up front and
  handed to the writer thread, which writes `<save>.tmp`, flushes it and moves it over the save (`MoveFileEx` with replace and write-through): a crash or a power cut leaves the old or the new image whole. The chip's page program and erase
  take effect when the chip is deselected (`flash_deselect`), so a sequence is complete at that point; a game's multi-page save can span VBlanks and each intermediate image is a state the hardware would have shown (32 writes for the one purchase).
- *CPU time* (`threads_cpu_seconds` in the report): over the 154 s live run of the reference script the emulation thread used 34.6 s (22 %), the presenter 3.7 s, the main thread 3.5 s; unpaced the same script runs at 5.5 ms a frame. Allocation: the pen track,
  the save handover, the pacer's series and the presenter's view lists are all reserved before the run starts.

**The stylus mapping, proved through the game's own code.** `nintendogs-tool touch --sweep` boots to frame 100, where the game has set its touch calibration (the SDK's `TP_GetUserInfo` at ARM9 0x02001830 reads the user data at
0x027FFC80+0x58 and `TP_SetCalibrateParam` at 0x020016e8 derives the reciprocals into the library's globals at 0x0214CCC4; the addresses are rows of `knowledge/hints/sdk_functions.tsv`, kinds `tp_*`, with their disassembly evidence), then for each of the
49,152 pixels at four positions inside it puts the stylus there (`touch_set_position`: 16 readings a pixel, floor), reads X and Y through the ARM7's SPI byte protocol (`touch_convert_channel`), and converts the readings with the translated
**`TP_GetCalibratedPoint` (ARM9 0x0200116c)**: 196,608 positions, 0 mismatches, and 15 controls (a reading one pixel further gives the next pixel) prove the check can fail. The function computes `((raw * 4 - x0) * reciprocal) >> 22` and clamps
to 255 and 191; the game's derived words are x0 = 0, 0x1000 and 0x10000 for both axes, as the synthesised calibration (adc 512,512 -> 32,32 and 3584,2560 -> 224,160) gives. A whole-chain check through the library's latest-point record was tried and
dropped: the game uses auto sampling into its own buffer, not the record at 0x0214CCC8, which stays at validity 3 (invalid) through the kennel; the reference set's taps (frame 1700 on) are that chain, through the game's own consumers.

**What the game's touch sampling needs** (`--touch-trace file --touch-trace-frames A-B` on `nintendogs-tool run` and on `nintendogs`: every touch controller conversion and every EXTKEYIN read, with the virtual time and the ARM7 address). From the scripted run
of `first_set.txt` around the tap at frame 1700 (`nintendogs-tool run --script tests/scripts/first_set.txt --frames 1720 --touch-trace t.tsv --touch-trace-frames 1695-1712`):
- The ARM7's TP code samples **once a frame, at scanline 192** (the instants are exactly 560,190 cycles apart, 409,368 cycles after the frame's start in that run). A sample reads EXTKEYIN (ARM7 0x03804f00, later samples 0x03804f18); **only when bit 6 is
  low** it does 6 conversions of channel 5 (X) and 6 of channel 1 (Y), 272 cycles apart (0x03804cac the first, 0x03804cf8 the rest), then reads EXTKEYIN again 5,440 cycles after the first read. Channel 6 (the microphone) is converted about 135 times a
  frame by another loop. While bit 6 is high there are no touch conversions at all, only the reads.
- So the game sees the stylus only at those instants: a scripted touch from scanline 20 to scanline 60 of frame 1700 (no scanline 192 inside it) changes nothing (0 pixels differ from the run with no tap); taps of 1, 2, 3 and 4 frames give the same screen
  (0 pixels apart): one valid sample (pen line low at both reads, conversions reading the stylus down) is what the arrow button needs.
- **Why the first live version dropped taps.** It kept a "pending down" and a "pending up" apart from the stylus's state and answered the pen line `!pending_up` while the stylus was down. Put back and run with taps at 1700, 1900 and 2100 (traced 1690-2110):
  the first tap passed (pen line low, 0x003f, at all four sampling instants, 1699.7-1702.7), **the second and third failed**: the line read **0x007f (high) at the first three sampling instants of the touch** and went low once, at the last, 1903.7 and 2103.7, and the
  confirming second read after that sample was high again, so the sample was invalid. Cause: a lift sets `pending_up`, which only a sample that reads the stylus down clears; the ARM7 takes no conversions while the line is high, so nothing ever cleared it, and
  the line stayed high through the next touch; the touch's single deferred sample came late and its confirming read saw the line already high. The reshaped track has no pending flags: the line and every sample are one function of the events
  (`state_at`), and a touch or lift shorter than 2 frames is stretched to 2 frames when it is pushed, more than the once-a-frame sampling plus the 5,440-cycle re-read needs. The selftests run that sampling protocol against the track at 64 phases of the frame
  (a one-frame tap, a quick double tap, a touch soon after a lift, a drag). **Not proven:** in the earliest live runs the *first* tap also did not advance the game (three screenshot series), and once in a later run of the old version (its first tap
  untraced); six traced runs of the old version put the first tap through with all four sampling instants low, so the old pending logic does not explain those, and their cause is unknown. The reshaped version passed every run since (the edge cases twice, the
  reference script three times).

**The window build equals the headless run.** `nintendogs --script tests/scripts/first_set.txt --frames 9200 --frame-hashes f.tsv` (the real window, Vulkan swap chain, present ring and presenter thread; every frame presented; the hash is taken from
the ring slot the presenter read, top screen first by POWCNT1 bit 15) produces a TSV **byte-identical** to `nintendogs-tool run --script ... --frame-hashes` (9,201 lines each; the window build runs with the lazy display-capture path, the headless
one with the eager path: a second proof that the two agree). The window's own pixels are checked too: `--window-shots` reads back the swap chain image (`window_frame_NNNNNN_windowK.png`), and the screens as the presenter received them are `--screens`.
**The live path passes the same script as a person would** (`tests\inject.cmd`: `nintendogs --inject`, the script's keys and stylus turned into SDL keyboard and mouse events at their frame times in a real-time run): all 12 marks of the reference script, top and bottom
screens, are identical to the scripted run's frames, the dog is bought, and the save is byte-identical to the scripted run's (not required to be: the stamping of live events jitters (stamped minus scripted virtual time, in `inject_stamping_jitter` of the report: over four live runs the mean was +1.0 to +2.0 ms, the minimum +10 us, the maximum +3.0, +10.2 and +13.6 ms,
never more than a frame late, never early), and the puppies are seeded from timing; here the inputs landed in the same frames every time: the marks run three times, the edge cases twice). Edge cases at human speed through the same path (`tests/scripts/live_edges.txt`): a one-frame tap, a quick double tap (2 down, 2 up, 2 down: the game takes the pair as one tap, as in the scripted
run) and a drag of the breed list's scrollbar; all screens identical to the scripted run.

**Layouts** (`src/ui/layout.*`, forward and inverse transforms from one definition): vertical (default), horizontal (top left or right), focus (the large screen at native size and the other at half size; swap = F5), single (swap = F5), separate windows
(the top screen in one window and the touch screen in the other; each window has its own swap chain and the presenter draws both from the same frame; F3 creates and closes the second window at run time); rotation in quarter turns, a gap in native pixels,
fit or whole-number scaling, nearest, sharp bilinear (a whole-number prescale, a thin linear seam: `present.frag`) or bilinear. A press must land on the physical bottom screen's rectangle (the gap, the top screen and the margins never touch); while held the
stylus is clamped to it. The selftests cover the transforms: every layout, rotation, gap, scaling and window size round-trips, the known corners of each layout, no point on both screens, the content size equals the scale-1 window. Settings persist in
`data/user/settings.json` (a run that cycled every layout, rotated and changed the filter wrote them and the next start read them).

**Open and honest limits.** Gamepad support was exercised with one PS4 controller present (enumerated; no button script); the controller pointer, touch-screen and pen paths are covered by selftests of the pointer and the stylus track but were not
driven by a real device here. The monitor here is 144 Hz; on a 60 Hz one VSync repeats a frame about every 7 s (59.83 vs 60 Hz): that is the monitor-matched pacing enhancement's job (step 5, phase 3 / enhancements). The cursor is drawn by `present.frag` as
signed distance shapes (stylus, crosshair, arrow); the overlay will not draw into the game's images. The presenter does not read back the screens unless F12 or a test asks (the readback waits for the GPU on the presenter's thread, never the emulation thread's).
One VBlank in 9,200 of the live reference run was 92 ms late (p99 343 us); see the phase 2 findings: the queue lock is not the cause and later clean runs stay under 9 ms.

## Audio correctness audit (Windows x64)

The review covered `src/audio/spu.h`, `spu.cpp` and `spu_selftest.cpp`, including
the ARM7 register handlers, clock and replay checks that drive them.
The local AD5E cartridge's file allocation table agreed with NitroFS entry 127
for the 6,535,328-byte sound archive. Fourteen indexed sample headers across
five wave banks were checked using the [DS sound file layouts](https://mgba-emu.github.io/gbatek/#ds-files---sound-sdat-etc).
An independent decoder used 4,532 bytes from bank/sample pairs 167/2, 1/23,
84/3 and 167/5. All 9,032 decoded samples and 29,104 mixer steps agreed,
including six loop transitions and a one-shot ending.

- Byte and halfword writes preserve other register bits, including the private
  values of write-only registers. A capture length of zero means one word.
  [GBATEK's channel description](https://mgba-emu.github.io/gbatek/#ds-sound-channels-015)
  assigns 22 bits to the length. [Its ADPCM table](https://mgba-emu.github.io/gbatek/#ds-sound-notes)
  gives zero for reserved initial indices. The replay options also cover
  [melonDS 1.1's length mask](https://github.com/melonDS-emu/melonDS/blob/1.1/src/SPU.h#L119)
  and [initial index clamp](https://github.com/melonDS-emu/melonDS/blob/1.1/src/SPU.cpp#L518-L520).
- Hold survives volume and pan changes after the automatic busy clear.
  [Channel addition](https://mgba-emu.github.io/gbatek/#ds-sound-capture) now affects
  both mixers before panning. Only channel-source capture wraps on overflow.
  The FIFOs handle width changes across the wrap point and short final writes.
  Manual playback follows [Cydrak's observations](https://gbadev.net/forum-archive/thread/18/15426.html)
  and continues until stopped. Manual playback, live format changes and the
  differences from melonDS still need physical DS confirmation.
- The first output is at master cycle 1,024. Idle time includes the last
  completed step. An idle mixer event used to wake polling code when a log
  or live sink requested every step. With the first-set script, logging
  changed the audio from frame 2,764 and produced 569 channel starts through
  frame 3,600. Both runs now produce 514 starts and identical WAVs.
- The Windows build passed 577 self-tests. The 3,600-frame replay agreed with
  melonDS on all 1,969,270 stereo pairs. Six 150,000-step scenarios in each
  rule set gave zero unexplained output differences. The melonDS settings
  also matched all 103,870 recorded capture words. Separate checks covered
  both capture sources, the eight duty cycles, both full noise periods and
  100,000 live register changes with undefined-behavior checks enabled.
  Replay rejected omitted memory operations, misordered steps and extra
  or partial reference samples.
- The full 9,200-frame first-set script produced identical WAVs and frame
  hashes with and without sound logging. All 43 reference scenes matched.
  Both runs started 1,940 channels and neither used hardware capture.
  Replaying the logged writes through melonDS 1.1 matched all 5,032,809
  stereo pairs. The local replay also reproduced every sample memory read.

These comparisons drive both mixers with the same writes. The separate
sequencer timing question in the phase 2 notes remains open.

## Findings from step 5, phase 2: sound and the microphone (2026-12-16; stopped early, see the open items)

**Review fixes.** A failed save write is shown in the title bar ("THE SAVE IS NOT WRITTEN: ... (trying again)"), logged from the writer thread, retried with a doubling backoff (500 ms to 10 s) and cleared by the next good write; a message box
appears at exit if it still fails (selftests and `tests\saves.cmd` step 5). The presenter's hold of `vk_queue_mutex` was measured (`nintendogs.json` `queue_lock`): over the 9,200-frame live reference run the emulation thread's composer took the lock 9,202
times, 12 contended, longest wait 407 us (3 ms in total), and the presenter held it at most 557 us per present: no second queue is needed. The 61 ms and 92 ms late VBlanks of earlier runs coincided with other load on the host
(a clean rerun: worst lateness 8.3 ms, in the loading frames 4 and 79-83); not reproduced.

**The mixer** (`src/audio/spu.*`, GBATEK "DS Sound"; the machine side is `sound.cpp`). The 16 channels, the mixer and both capture units are real; capture RAM gets real samples. Every step (1,024 master cycles, 32,728.5 Hz) is exact;
steps are skipped only while nothing is playing and nothing is listening (a real-time sink or a log asks for every step). Cost on the emulation thread: 0.072 ms a frame (rdtsc around `Spu::step`, 3,000 frames). Where GBATEK and melonDS 1.1 disagree we follow GBATEK
(`SpuQuirks`): capture rounding, the busy bit of a one-shot clearing at the beginning of its last sample, Hold, and the capture addition and channel-source bits; each is a `hardware_confirmation` entry in `references.json`. The game uses none of
the four in its first 9,200 frames (no capture unit is started; 1,940 channel starts; 177 one-shot ends in 2,400 frames, none with Hold). Frame hashes did not change (9,200 frames, identical to the run before the mixer); the state hashes did, from the first
frame, because the hash now covers the SPU's registers and FIFOs; `tests\first-set.cmd` is 43/43 with the mixer.

**`sound --check`** (`tests\sound-check.cmd`, about 20 s): `run --sound-log` records every register write, every word the mixer read and every output; the log is replayed through our mixer (0 differences from the recording, memory requests and
capture words as recorded) and through melonDS's SPU driven directly by the writes (`tools/melonds-frames --spu-replay`, no CPU, no game): 1,969,270 steps of the first reference set (frames 1-3,600) are identical to the sample (10-bit left and right). Six randomised
scenarios (every channel format, loops, one-shots, PSG, noise, holds, restarts, both capture units in every mode) recorded with melonDS's rules are identical in outputs and in the words melonDS's capture units write; recorded with GBATEK's rules the
outputs differ only where a rule differs: the one scenario whose outputs differ (seed 1: 2,030 of 150,000 steps) differs entirely by Hold (setting only that rule to melonDS's leaves 0 differing steps; setting all four gives 0), and the report says how many steps each rule explains. A control (our outputs against themselves one step
late) differs in 32,131 to 61,146 of 120,000 steps, so the comparison can fail.

**The sequencer across emulators** (`sound --check --their-writes`, `run`'s log against `melonds-frames --spu-writes`; the stretch is the first 1,000 frames). The same game code writes the registers; melonDS runs its load phases about 3.1 s later than we do (a constant offset after
the second note; 102,753 mixer steps), and melonDS spreads the register writes of one sequencer tick over up to 6 mixer steps (p99 2) where the translated code, which counts no cycles, writes them all at one instant. Of 100 channel starts in our first
1,000 frames 61 have a counterpart (same SOUNDxCNT but for the channel, timer, loop start and length) within 4 steps of that offset in melonDS (57 at exactly the offset); 47 are on the same channel. The first two notes differ in sample, pitch and
length because the game picks them from the real-time clock: with `--rtc 2000-01-01T00:00:01` our run plays exactly the two melonDS plays at 00:00:00 (melonDS presumably reads the clock a second later, after its slower loads). With that clock all 78 channel starts of
our first 486,000 steps have one in melonDS with the same SOUNDxCNT, source address, timer, loop start and length, and all 70 of melonDS's before its first scripted input have one of ours. Apart from the first two they lie at two constant offsets (96,614 and 102,753
steps, within 2), one for each of two sequences, so the single median offset of `--their-writes` misses one of them. The SDK gives a note whatever channel is free, so simultaneous notes swap channels.

**Output.** `src/ui/audio_output.*`: an SDL3 stream on its own thread pulling from a lock-free ring the emulation thread fills (no lock, allocation, SDL call or log on the emulation thread; a full ring drops and counts), the stream's ratio steered by +-0.5 %
to hold about 60 ms in the ring. Measured over a 2,600-frame live run: 0 underruns, ring 61.9 ms mean and 72 ms at most, 34 rate adjustments (ratio 0.995 to 1.0016), device buffer 10 ms. A 10-minute run was started and stopped (not finished). F2 mutes with the pause and
refills from the target on resume. `run --audio-wav f.wav` writes the mixer's output (16-bit stereo, 32,728 Hz) and its analysis; `nintendogs-tool audio --make-clip|--analyse|--script ... [--mic]`.

**The ARM7 microphone timer reload (closed).** The game asks for the microphone from frame 1,137 on (the kennel's first scene) and keeps sampling: ARM7 TM3CNT_L = 0xEFA3, TM3CNT_H = 0x00C0, which is 0x10000 - 0x105D (RATE 4,189), 8,000.9 samples a second; 168,660 AUX conversions in
frames 1,137-2,400 (133.5 a frame). The game sets the power-management amplifier to register 2 = 1, register 3 = 3 (gain 160). The sample buffer is 0x021C39E0, 0x2000 bytes (the init code at 0x02096ee0 allocates it and keeps its pointer at 0x0215464C; its
parameter block is at 0x02154A34, type 3, loop on): it holds 0 for silence, so the ARM7 stores the conversion minus 800h.

**Microphone path** (`src/system/mic.*`, `src/ui/mic_capture.*`, `mic_sdl.*`): the signal is the sum of the live device (placed on the virtual clock 20 ms behind the newest sample, resampled by linear interpolation to the conversion's own time), scripted
clips and blows, and the keys' clips and blow; the converter reads 800h + signal x gain / 160 x 2048 clipped to 000h-FFFh (full scale at gain 160, as melonDS maps its host input). The device opens only while the conversions go on (and, with push-to-talk,
only while the key is held), closes half a second after they stop, and a red disc in the window's corner shows capture. Selftests prove, at the hardware boundary and without a device: a clip's samples reach the AUX conversions at the virtual times they are
due, with the amplifier's gain steps and the converter's clipping, silence with the amplifier off, the script's `clip` and `blow` events at their scanline, the key's clip and held blow, the device policy (opens, stays, closes after 0.5 s, push-to-talk,
disabled, a failing device retried every 5 s), the signal placement, the gate and the meter. A real run with the machine's headset microphone opened it at 19.14 s (the frame the game started sampling), delivered 389,120 samples, 0 dry reads.

**What the game does with the voice (C3; from messages and one scripted look, not measured thresholds).** `Message/main.bmg` holds the flow: after the whistle tutorial and a few minutes of play "She seems to have calmed down quite a bit", "Surely you must have an idea of what you want to call this
puppy", "... name your puppy by saying its new name out loud", a "Begin Audio Input" button, "Audio Input...", "She heard you!" or "didn't seem to understand you...", three successful rounds, "She learned her name!", then the software keyboard ("Choose a name", "Is rex correct?"
Yes/No) and "This dog's name is now ...". A synthetic voice clip (formant synthesis, 0.9 s, peak 0.5 of full scale, `audio --make-clip --kind a`) played into the microphone after Begin Audio Input was heard ("She heard you!") on the first round, and three rounds gave "She learned her
name!" (from the home save, whistle at frame 2,800 of `home_from_save.txt`, the prompt came by frame 7,400, Begin Audio Input at about 9,800). The speech-start threshold remains unknown. The voice module's globals sit at 0x02154600-0x021546C4 (the module's init is
0x02096ee0) and its code was not read. The scene also found a write-only read: the SDK reads POLYGON_ATTR back after writing it (0x020839bc): the geometry command ports now read 0 (`platform-bindings.tsv`).

**Bubble Blower (AD5E).** ARM9 0x020c67a4 calls 0x02097278, which passes signed microphone samples to 0x02097004. The detector counts a sample only when it exceeds 24,000 and the next sample is lower and nonnegative
(0x02097080–0x020970b4). At the game's top amplifier step this requires more than 1,500 AUX counts above centre, or 73.24% of full scale. The microphone meter marks that minimum.
The detector groups distances between qualifying samples in pairs, with distances of 30 samples or more in the last of 16 bins. At 0x02097158–0x02097194 it rejects 60 or more hits in the first two bins combined.
It requires at least six occupied bins, at least 25 hits in the first two bins combined, or a hit in bin 13 or 14. The counter at 0x02154a0e allows one missed window and sets the sustained flag at 0x02154a08
from a count of five. The game reads that flag at 0x020ddbe0 through 0x02096ffc. The separate flag at 0x02154a04 can fire after release.

On a copy of a save with the toy, the game loaded `Item/Bubble.narc` on frame 1,493. A hold on frames 1,650–1,799 at the old 0.5 strength produced exactly the same two screen hashes as silence
for all 1,890 frames. Even full strength gave just one frame of sustained detection with the old noise. Interpolating 3,000 random values per second and applying soft saturation
(`x / sqrt(1 + x²)` with `x = noise × 8 × strength`) gives frequent high peaks without clipping them flat. At 0.5, the flag stayed on from frame 1,657 through 1,802. The first bubble appeared
on frame 1,659 and up to six were drawn at once. The control had none. Separate holds at 0.25, 0.5 and 1.0, scripted blows and a generated blow WAV also triggered the detector.

**The Bubble Blower hang (2026-12-18).** The player reported an occasional hang on the white screen after choosing the toy, with one core busy and no way to quit. From a copy of
the player's save (Home, Supplies List at 24,50, Toys at 125,45, Bubble Blower at 80,47), moving the last tap over frames 1,250-1,262 and three scanlines hung 22 of 39 headless runs
(`run --watchdog-ms 5000`). The watchdog's host stack put the ARM9 in 0x020c593c, the sound library's wait for the ARM7's command reply (SND_RecvCommandReply's blocking path):
OS_RestoreInterrupts, OS_SpinWait(100) (0x02080c98: subs r0,r0,#4; bhs), OS_DisableInterrupts, then a compare of the reply counter with the word at 0x02156fbc. Translated code
counts no cycles, so the spin took no virtual time; with both CPUs on one host thread the ARM7 never ran to send the reply. It happens only when every command buffer is in flight,
hence the timing. OS_SpinWait is now bound (`bindings.tsv` spin_wait) to wait its loop's time on the virtual clock (r0 / 4 + 1 iterations of 4 ARM9 cycles). Two of its six callers
are other sound-library waits (0x020c53a8, 0x020c5698). After the fix all 180 variants (frames 1,250-1,309, three scanlines) finished with the toy on screen at frame 1,440, and the
first set's 9,200 frame hashes are unchanged. Play's hang watchdog now fires after 5 s (50 looks of 100 ms without progress, so a machine waking from sleep is not a hang, rather
than 60 s of wall time) and tells the player where the report is.

## Findings from step 5, phase 3: the settings overlay, captures and one save in both emulators (2026-12-17; the installer window is deferred)

**The live-tap failure of the phase 2 review.** `tests\inject.cmd` failed once (both scripts missed a tap at the first kennel dialog) while the machine's owner was using it, and passed twice the
next day with and without sound (the same build). The injected events went through the window's own event loop together with the host's real input: a focus change released the injected
stylus and keys (`SDL_EVENT_WINDOW_FOCUS_LOST`), and the real mouse moving over the window moved it. An injected run now ignores the host's own mouse, keyboard, touch, pen and gamepad input
and focus changes (the injected events carry their own device id) and counts what it ignored (`nintendogs.json` `inject_ignored`); the first run after the change counted one focus loss, and the review's full run (the machine in use) 343 host input events and 2 focus losses, and
both passed. Not proven to be the only cause of the earlier failure, but the one that fits. The marks run's live save now differs from the scripted one (it matched in phase 1; the test expects but does not require it): the puppies are seeded from timing.

**The overlay.** `src/ui/overlay.*` (pure Dear ImGui, in the core) runs on the presenter's thread inside its pass (`PresenterOverlay`, `src/graphics/overlay_layer.*` in the game executable:
the main thread drives the SDL3 platform backend and the presenter draws after the screens with Vulkan). ImGui's texture uploads take the queue lock. Opening it releases held input
and mutes the microphone to the game, which keeps running and sounding (it paused the pacer and the sound until 2026-12-18, when the player asked for a game that runs on). Settings changes are applied by the main thread:
a new audio device reopens the output with the sink paused (the sink looks at its pause flag before its stream, so the emulation thread never touches a closing stream), the clip bank is swapped
under a lock taken only when a clip plays, the clock offset is an atomic the RTC reads at each access. The owner profile goes into the synthesised firmware at boot (play only: test runs
keep the defaults), so a change offers a restart (the process starts itself again with its own command line). A save import is checked, applied after the writer has finished, and keeps
the old save as `.bak` (`save_import`, selftested). `selftest` draws all nine pages headless and drives the rebinding path (9 checks).

**The RTC is local time.** Play's RTC was the host's UTC; a DS's clock is set to where its owner is, so it is now the host's local time (`common/local_time.h`) plus the offset. A save
made before this change sees the clock move by the time zone once.

**F9 and F10.** F9 arms the observer at the next VBlank and writes a snapshot-format capture three VBlanks later to `data/local/debug/frame_<n>_f9` (with `pixel.tsv`, the screen pixel
under the mouse); `nintendogs-tool frame` reads it (frame 204 of a live run: 9 polygons, both engines). F10 samples the emulation thread's instruction pointer for 5 s (23,013 samples) and
writes VBlank lateness, hitches, thread load and the top guest functions to `data/local/debug/perf_<time>.json`. The presenter's CPU time read 0 s over 5 s: GetThreadTimes charges at the
clock tick and that thread runs in short bursts.

**One save in both emulators** (`tests\shared-save.cmd`; `tools/melonds-frames --save`). The save `first_set.txt` makes (a Dachshund) loads in both: the dog, its coat and its portrait are
the same, and the four shared-save scenes match on the touch screen (4 of 4). The top screen's 3D dog does not: melonDS shows the title 188 frames later (our frames 184-185 equal its
372-373, the only identical top screens), and from then on the dog walks differently. Starting melonDS's RTC 3 s earlier changes nothing; the movements come from the same random number
generator as the kennel's puppies, seeded with a time-dependent byte (0x021A28D8). The 3D dog is masked with that reason until the two runs' game states agree (card and CPU timing: step 6).

## Common and UI correctness audit (Windows x64)

The review covered all 18 files in `src/common` and all 22 in `src/ui`. A pair
in the table includes both the header and the implementation.

| Files | Checks and findings |
| --- | --- |
| Common pairs `bytes`, `cpu`, `crc`, `sha256`, plus `selftest.h` | Checked byte order, bounds, UTF-8, CPU feature selection, partial blocks and repeated digest reads. The cartridge header and logo CRCs matched. Software and hardware-enabled SHA-256 agreed when given the header whole and one byte at a time. |
| Common pairs `file`, `json`, `json_read` | Checked positional reads and write failures. Whole-file reads now check size before allocation. JSON reading follows [RFC 8259](https://www.rfc-editor.org/rfc/rfc8259#section-6) for numeric syntax, escapes and Unicode. The reader rejects duplicate names, unmatched surrogates, excessive nesting and numbers outside the supported range. |
| `frame_list.h`, `input_script.h` | Checked range arithmetic, stable event ordering, scanline changes and button state. Reject empty list items, partial numbers and excessive expansions. Leading zeroes on script coordinates are decimal. Hexadecimal remains available with `0x`. |
| `local_time.h` and the UI `settings` pair | Checked dates, settings round trips, numeric conversions and error paths. The offset must keep the [DS clock](https://mgba-emu.github.io/gbatek/#ds-real-time-clock-rtc) within 2000 through 2099. A failed replacement keeps the old settings. Temporary display overrides stay out of the file. |
| UI pairs `layout`, `pen_track`, `pointer`, `input_devices`, plus `buttons.h` | Checked [DS keypad bits](https://mgba-emu.github.io/gbatek/#4000136h---nds7---extkeyin---key-xy-input-r), rotated layouts, interpolation, lifts and overlapping controls. The player now handles [key events in order](https://wiki.libsdl.org/SDL3/SDL_GetKeyboardState), tracks the pointer that owns the touch, releases held actions on focus or device loss and applies [mouse confinement](https://wiki.libsdl.org/SDL3/SDL_SetWindowMouseRect) to the bottom screen. The recorder retains scanline timing and minimum touch and lift lengths. |
| UI pairs `audio_output`, `mic_capture`, `mic_sdl` | Checked callback ownership, refill and device changes against [SDL stream locking](https://wiki.libsdl.org/SDL3/SDL_LockAudioStream) and [subsystem lifetime](https://wiki.libsdl.org/SDL3/SDL_Init). Playback no longer reads a changing stream pointer from the emulation thread. Each microphone session waits for fresh samples, including after a dry buffer. Injection keeps the recording device closed. |
| UI pairs `overlay`, `play_app`, plus `ui_selftest.cpp` | Checked settings handoff, window state, capture, save operations, thread shutdown and diagnostic failures. [Asynchronous file dialogs](https://wiki.libsdl.org/SDL3/SDL_ShowOpenFileDialog) now return results independently of the window's lifetime. Save self-checks create a private temporary directory. |

The ROM check used the AD5E header and the ARM9 touch routines mapped in
`hints/sdk_functions.tsv` at 0x0200116c, 0x0200129c and 0x02001830. The
calibration sweep through translated game code covered 196,608 positions
across 49,152 pixels with zero mismatches. All 577 self-checks passed.
Additional local checks covered invalid settings, Unicode, numeric limits,
atomic replacement failure and synthetic microphone input.

The player and headless tool agreed on every frame hash for `live_edges.txt`
(3,030 frames) and `first_set.txt` (9,200 frames). Paced SDL injection matched
all 34 individual screens at the 17 checkpoints from `tests/inject.cmd`
without masking. Both player paths produced the same save as the headless
run after buying the puppy. All nine settings pages paused and resumed in
hidden windows with Vulkan validation. Playback used SDL's dummy driver.
Physical input devices, audible output, monitor placement and native file
pickers still need manual verification.

## Performance round and the internal resolution enhancement (2026-12-18)

Measured on the reference machine (Ryzen 5 5600X, RTX 5060 Ti) with `nintendogs-tool run` and no `--profile` unless named. Before the round, the home scene from a save (`tests/scripts/home_from_save.txt`,
2,600 frames, `--profile`) took 5.70 ms a frame, and the profile showed why: the GPU's three 3D passes took a median 5.51 ms a frame and the emulation thread waited for them (44 % of the samples in
`ntdll.dll`); after them came the scheduler (7,200 geometry events a frame, 45.5 million scheduler rounds in the run) and the I/O lookup.

**The 3D polygon pass, one workgroup a scanline.** `r3d_lines.comp` ran one invocation per scanline (192 in all), each walking the polygon list and drawing its spans serially (the tiling proposal of
step 4 phase 3 above). It now runs one workgroup of 256 invocations per scanline: every invocation walks the list and sets each polygon's edges up at its line (the same values across the workgroup:
the GPU runs them once per warp) and then draws only its own pixels, x = invocation + 256 k. Both layers of colour, depth and attributes and the shadow stencil of those pixels stay in registers from
the clear value to the final store, so the pass reads the polygon list and VRAM and writes each pixel once. A pixel's result depends only on the polygons drawn over it in order, with one exception
the reference makes: an anti-aliased x-major edge's coverage (`xcov`) advances only over the edge pixels that are drawn opaque (melonDS RenderPolygonScanline), which depends on other pixels' depth
tests. For those polygons (anti-aliasing on, the edge's coverage negative) the workgroup first evaluates each edge pixel without writing, records "drawn opaque" as a bit in shared memory, and then
each pixel counts the bits before it in its span: the coverage is the reference's, bit for bit. The clear pass now writes only the one-pixel border the edge marking reads.
`gx --check`: the 9 known answers and the 400 random scenes (192 anti-aliased, 203 edge-marked, 1,971 shadow masks) equal the CPU reference, 0 pixels different. The 3D passes: the home scene
median 5.51 ms to 0.60 ms; the first set (`first_set.txt`, 9,200 frames, up to 1,393 polygons) median 3.85 ms to 0.40 ms (p99 5.3 ms: a few heavy frames and the GPU's clock ramp).

**Geometry commands run lazily.** Every geometry command used to be an event at its start time (geometry_event), each waking both CPUs' pollers. The engine is now brought up to date
(`advance`, unchanged: every command whose start time has passed, at that start time) when something reads or changes its state: GXSTAT, RAM_COUNT, the test results, the clip and vector
matrices, GXSTAT writes, DISP_1DOT_DEPTH, the VBlank (the swap, the latched registers and the observers) and `geometry_catch_up`. Events are scheduled only for the moments the guest can see
without a read (`next_visible`): the command that takes the FIFO below half full (the GXFIFO IRQ and DMA; while a GXFIFO DMA waits or the IRQ is in mode 1, every command below half full), the
one that empties it, matrix stack, test and swap commands (GXSTAT bits 0, 1, 14 and the swap's hold), the end of a stack or test command's busy time and the moment the engine falls idle (bit 27).
Checked: the frame hashes of `home_from_save.txt` (2,600 frames) and `first_set.txt` (9,200 frames) are identical with a build that schedules every command. Geometry events fell from 18.7 to
1.3 million in the home run and scheduler rounds from 45.5 to 11.0 million; the home run took 5.67 s with every command scheduled and 4.17 s lazily (both with the I/O table below).
`find_command` is a table instead of a search over the 40 commands.

**The I/O lookup.** `Machine::find_reg` binary-searched the register table on every access (26,700 a frame here, mostly GXFIFO words from DMA). Registers at 0x04000000-0x04001FFF now come from
a table per CPU filled from the search itself when the devices register, so the answers are the same.

Altogether the same profiled home run went from 14.8 s (a median 5.68 ms a frame) to 6.0 s (1.98 ms); without the profiler it now takes 4.2 s (1.57 ms). The first set takes 17.7 s with rendering (median 1.65 ms a frame).

**The internal resolution enhancement (step 7, the first enhancement).** Settings `enhancements.render_scale` (1-4, the overlay's Enhancements page; 1 while `enhancements.original` is on, the
default) renders the 3D image at 256s x 192s. The geometry engine keeps each vertex's screen position with four fraction bits (`PolyVertex::hx`, `hy`: the integer part is always the hardware's
`x`, `y`, even where the viewport transform's 32-bit product wraps; `sizeof(Polygon)` grew, so older snapshots are refused with "take the snapshot again"). `pack_polygon` places the vertices at
`(h * s) >> 4` and finds the top and bottom vertex and the Y bounds again with the geometry engine's rules; the 3D passes take SCALE as a specialisation constant (one pipeline per scale), and
above 1 the interpolator's numerator is 64-bit (a 1,024-pixel span overflows the hardware's 32 bits). The final pass writes the finer image and its top-left sample of each native pixel, so
composition, display capture and every native readback stay 256x192. The composer records, for each of engine A's pixels where the 3D layer would be the top layer were it opaque, the colour
without the 3D layer, the layer beneath it and the blend registers (`upscaleInfo`, three words); `upscale.comp` then writes both screens at 256s x 192s: every finer pixel repeats its native
pixel except those, where the finer 3D pixel goes through the composer's rules (the 3D alpha blend with the layer beneath, the blend and brightness effects, the master brightness). The present
ring carries the finer screens after the native ones and each frame's scale; the presenter samples them (F12 and `--screens` stay native). Off in every accuracy run: the tool renders natively
unless `run --scale n` asks (a benchmark: the screens read back stay native), and the game's script mode is native unless `--scale n`. The 3D passes on the home scene: 0.60 ms at 1x, 1.19 ms
at 2x, 1.71 ms at 3x, 3.14 ms at 4x (median); the first set at 4x 2.56 ms (p99 7.8 ms). The perspective factor of the interpolator has 12 bits above 1x (9 and 8 at 1x, the hardware's), or wide polygons would be sampled in blocks of up to four finer pixels.
While the game captures the 3D layer for its other screen (the intro and the kennel door), and for 8 frames after, 3D is native: captures are, and a finer live image alternated with them at 30 Hz. Known limits: a screen that goes on showing a captured picture afterwards shows it native; edge marking is one finer pixel wide.


## Kennel Setup: the game module built on the player's PC (2026-12-18)

Modelled on the fes-recompilation's New Moon Setup. The setup build (`windows-setup` preset, `NDOGS_PACKAGE`) of `nintendogs.exe` holds no translated code: it exports
the runtime the translated code calls (`NDOGS_API`, `src/cpu/context.h`: the helpers of `runtime.h`, `guest_stop`, `dispatch_call`, `dispatch_jump`, `overlay_select`,
`dispatch_lookup`, the data `g_resident_overlay` and the twelve `bind_*` functions of `threads.cpp`), links the whole core so that every export is present, and writes
`nintendogs.lib`. The headers the translated code includes now use the C headers and fence off their host-only parts, so the translation compiles with Clang's
freestanding headers alone: `/X --no-default-config /clang:-ffreestanding /Zl /GS- /Zc:threadSafeInit- /DNDOGS_MODULE=1`, linked `/dll /noentry /nodefaultlib`
against `nintendogs.lib`. Guest memory sits at constant addresses (`layout.h`), so nothing but calls and one variable cross the boundary; no unresolved symbol remained.
The 119 generated files and the module entry (`src/setup/module_entry.cpp`) compile in 65 s three at a time and link in under a second (22.8 MB). With the module,
the first set's 9,200 frame hashes equal the developer build's, at the same speed (15.2 s both). The translation itself does not need LLVM (only its report text does),
so the setup build never loads it; the installer checks the generated SHA-256 against `recompile_summary.json`. A full install through `KennelSetup.exe --rom --to`
(75.8 MB, MSZIP) took 68 s on the reference machine and leaves a 96 MB folder: the ROM, `data/local`, `knowledge/`, the game, its module, SDL3.dll and the licenses.
The C++ runtime is linked in and the Universal C runtime is the system's, so the player needs only Windows' DLLs and SDL3.dll.

## Second correctness audit: every source file (2026-12-21, Windows x64)

Thirteen auditors read every file under `src` once more, each area against the ROM, GBATEK and the vendors' documentation, melonDS 1.1's source and small programs of their own, without trusting the earlier audits above. They reported
90 distinct problems (4 critical, all of them Bark Mode; 25 major; the rest minor or not reached by the game). Each report gives its evidence and says whether that was an experiment or a reading of the code; the fixes were reviewed, and have a self-test where one is practical. The code that had
never been audited (`src/install`, `src/setup`, `src/play.cpp`, `src/tool.cpp`) and the paths the scripts do not play held most of them; the translated code, the geometry engine, the rasteriser and the 2D engines held almost none.

**What independent comparisons say about the parts that were right.**

- A separate ARM interpreter that shares no code with the project ran against all 9,685 translated functions: 4.2 million cases with I/O, SWI, CP15 and safe points, no real difference, 68 % of the reached instructions executed.
- melonDS's own `GPU3D.cpp` and `GPU3D_Soft.cpp` against our geometry engine and CPU rasteriser: 4,500 random scenes, 221,184,000 pixels, 0 different.
- melonDS's own 2D renderer against ours: 4,184 random frames; 3 differ, all from an undefined bitmap size the game never uses.
- The CPU reference, scaled, against the GPU at 2x to 4x: equal.

**What was wrong and changed play.**

- **Bark Mode stopped the game**, in layers. The ARM7's wireless thread goes through a null pointer into its BIOS, which reads FFh and ignores stores for code outside it (now a view of its own in `memory_map.cpp`; any other null access still stops).
  Polling loops that leave through a conditional `bx lr` were not recognised, so every baseband and RF transfer timed out (`emit_function.cpp`; four loops in `polling_loops.tsv`). `wifi.cpp` lacked the transceiver's power states, the beacon times
  and the transmitter; it now has them as events, with nobody in range (partly derived from melonDS). VCOUNT can be written on lines 202 to 212, which moves the frame's origin. `tests\bark-mode.cmd` plays two searches, the lid closed
  during one, and "Power off now?".
- **Waits that let no time pass.** PM_SetLCDPower's callers in the closed-lid loop hung the ARM9 when the lid opened within eight VBlanks of the LCD going off (binding `lcd_power`); the clock-read retry loop had the same shape (`clock_read`). `recompile`
  now looks for such loops (`src/recompiler/spins.*`, `waits_for_a_clock` in `recompile_summary.json`) and fails on one nothing serves.
- **Saving was slow.** The backup library's wait loop turned 139,732 times a frame, because an ARM7 WaitByLoop with r0 = 0 cost 4 cycles, and play fell 60 to 67 ms behind at every save. The call now also costs the 46 cycles of the BIOS's
  SWI entry and exit (counted in `bios.cpp`).
- **Saves could be lost:** a second import overwrote the only backup; two running games overwrote each other (now `<save>.lock`); a file held open at exit cost the last save (now 3 s of retries, then `<name>.unsaved.sav`).
- **The player:** no message when the game could not start or had to close; Alt+F4 on the touch window closed the lid; touches made in a pause were all played after it; Escape in a list closed the overlay; the microphone's
  meter never moved; clicks landed a DS pixel off in rotated or fractional layouts; a device chosen by name stayed silent after it was unplugged; the lid played pops (the sink now hears the signal without the SOUNDBIAS level); sound
  stayed late for up to 90 s after a stall. `Play.cmd` did not start from a folder with `&`.
- **The console:** "Power off now?" did not turn the console off (power register 0 bit 6); a trimmed ROM stopped the game at the training book (reads past its end give FFh); the LCDs are black while POWCNT1 bit 0 is clear.
- **Internal resolution:** 3D captured for the other screen alternated with finer 3D at 30 Hz, and wide polygons were sampled in blocks of up to four pixels.
- **Kennel Setup:** a ROM without the `.nds` ending installed a game that could never start; relative paths installed into the temporary folder; one file lock in the last step threw the installation away.
- **The checks themselves:** the CPU checks never entered a safe point or an I/O access, skipped a jump table recovered too short and could test an older emitter than the game's. All three now fail as they should.

**Three changes move events** and with them the frames: the 46 cycles above, GBATEK's extra cycles for matrix mode 2 and lights (`CommandTimes`), and the wireless busy waits. With every other fix, the 9,200 frames, the audio of
`first_set.txt` and the 2,600 frames of `home_from_save.txt` were identical to the build before the audit. With the three, the start-up ends one frame later; the top screen (the dog, whose movements are timing-seeded) differs in 6,689 frames, and the touch
screen in 2,522, the last of them 4,878. The melonDS comparison is the same before and after: 36 of 43 scenes, the same seven differing (see the system audit above).

**On the final build:** `selftest`, `gx --check`, `gx --geometry`, `touch --sweep`, `cpu --smoke --unicorn --unicorn-functions` (0 mismatches) and `run --check-video` over 9,200 frames pass, and so do `saves.cmd`, `sound-check.cmd`,
`shared-save.cmd` (4 of 4), `bark-mode.cmd` and `inject.cmd` (34 of 34 screens unmasked, the save equal byte for byte; no sound underrun; the worst VBlanks of the longer live run are 14.7 ms late, at frame 168, and 13.1 ms at frame 4,906, just after the save). `inject.cmd` now uses the default settings:
it had taken the player's, and a finer internal resolution changes every 3D pixel. `saves.cmd` expected exit code 0 of a game whose last save was not written; that has been 3 since 2026-12-18. KennelSetup.exe installed from a ROM named `renamed.bin`, by relative paths,
into a folder named `Kennel & Test (1)` in 67 s, and the installed game's 9,200 frame hashes equal the developer build's.

**Left as it is, on purpose.** The mixed colours of 4x4 compressed textures follow melonDS 1.1, though an unmerged melonDS change says the DS keeps a sixth bit (`references.json`). Virtual time goes on while the console sleeps.
**Not checked:** real DS hardware, a second monitor, a USB sound device, controllers plugged in during play,
Kennel Setup's window, and Linux, where a store to the ARM7's BIOS still ends the process.

## The clock offset, as on a DS (2026-12-22)

A DS keeps the seconds by which its owner has moved the clock in the firmware's user settings (68h; GBATEK, DS Firmware User Settings), all changes together. The game reads 8 bytes there (0x02080d64, from the copy at 0x027FFCE8) and keeps them, the
MAC address and the date with every time it stores. Its elapsed-time function (0x020cd01c) takes the difference of the dates, subtracts what the number has grown by since (a negative change counts as none) and never goes below zero. So a clock moved
forward does not age the dogs, and one moved back stops their time until it has caught up. The offset of the settings used to move the RTC alone, and the dogs aged by all of it.

`OwnerProfile::rtc_offset_seconds` now goes into both copies of the user settings (`firmware.cpp`): FFFFFFFF00000000h plus the signed offset. The upper half was FFh before too, so with no offset not a byte differs and existing saves
compare equal. A save made with an offset by an earlier build holds no record of it: the first start afterwards takes the offset out once. The offset applies at the next start only (the overlay offers it, like the owner profile). On a DS the clock
cannot change under a running game either, and here the two halves could not change together: the game reads the date into a copy once a frame, and seven other functions store the number and that date in one record (0x020cd624, 0x020cedd4, 0x020cfa30,
0x020cfb98, 0x020d1bd4, 0x020d1db0, 0x020d8514), which would keep a mixed pair and age the dogs after all.

## Open items

- Step 5 phase 2, not done (stopped early at the coordinator's request): the 10-minute paced run (`nintendogs --inject tests/scripts/first_set.txt --frames 36000 --exit --no-save-settings --save-file data/local/playtest/run10.sav --mic-diagnostic data/local/playtest/mic-diagnostic10.json --pacing-trace data/local/playtest/pacing10.tsv`, then read `data/local/reports/nintendogs.json` `audio`, `microphone` and `worst_vblanks`), the game's speech-start threshold (voice module around 0x02096ee0), and the name-teaching scenario as a test and in the melonDS comparison (dropped from phase 2).
- Display capture runs (427 captures in the first 9,150 frames);  `run --no-render` keeps the old stop at the first one.
- Step 5 phase 1 left: the controller pointer, touch screen and pen are untested on real devices here; the first-tap failures of the earliest live runs have no proven cause (see the findings above). The review items (save failures shown and retried; the queue lock measured) are closed in phase 2.
- Step 5's audio comparison against hardware captures can also overturn the GetVolumeTable fitted step (`bios_tables.tsv`).
- The run-time dispatches have no proven target set; `run` lists the ones taken (`dispatch_targets_taken`).
- The first resume of a new thread is not checked against the thread's entry.
- Wireless with a partner in range: a frame to one station, a multiplay command that names clients and everything received still stop the run (`wifi.cpp`). The 2,048 us wake-up, the serial transfer times and the other assumed timings are in `platform-bindings.tsv`.
- The CPU function checks leave out functions with a SWI, CP15, an indirect call or an overlay stub, and their callers (3,262 of 9,683).
- Unicorn is QEMU: it cannot say what the real cores do where its model differs (the exception file lists those cases and GBATEK decides), and it has no ARM7TDMI.
