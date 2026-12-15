# Nintendogs: Best Friends recompilation

An unofficial, native, ahead-of-time recompilation of the Nintendo DS game
*Nintendogs* (the "Best Friends" USA cartridge) for Windows x64, and later
Linux x86-64. It aims for the original gameplay, timing, sound and look on
both screens, with the touch screen driven by the mouse and the microphone by
your PC's microphone. This fan project is independent of Nintendo.

**There are no game downloads.** You build the game yourself from your own
dump of the cartridge. Game files and compiled game code are never distributed
here.

**Early development.** Step 1 of 7 is done: the tools verify and unpack the
ROM and record what it contains in [knowledge/](knowledge/README.md). The game
does not run yet. [DESIGN.txt](DESIGN.txt) holds the design and the
implementation order.

## Requirements (Windows x64)

- Clang/LLVM 23 or newer (the build checks), installed in its default folder or
  on `PATH`
- Visual Studio 2022 or newer with the C++ build tools (for the MSVC runtime
  and the Windows SDK), and CMake and Ninja (Visual Studio's own are found)
- The Vulkan SDK 1.4.357 or newer (`VULKAN_SDK` set; the build compiles its
  shaders with its glslc) and a Vulkan 1.3 GPU with 64-bit shader integers
- Your dump of *Nintendogs: Best Friends* (USA), game code AD5E: a `.nds` file,
  either the full 256 Mbit dump or a trimmed copy

## Building

1. Put the `.nds` file in the `Nintendogs - Best Friends` folder.
2. Run `Install.cmd`. It builds `nintendogs-tool`, checks its own code
   (`selftest`), verifies and unpacks your ROM into `data\local` (`extract`)
   and records what the game contains (`census`). Each step's report is in
   `data\local\reports`.

`Install.cmd` names the problem in plain words when the ROM is not the
supported one: another game, another revision, an incomplete dump or one with
an encrypted secure area.

## Tools

`build\release\nintendogs-tool.exe <command>` runs one step at a time. Every
command prints a JSON report and exits 0 on success, 1 when a check fails or
the input is unsupported, 2 on a usage error and 3 on an internal error.

| Command | What it does |
|---|---|
| `selftest` | checks hashing, CRCs, decompression, the ARM/Thumb decoder and the register names against known answers |
| `verify` | checks the ROM without writing anything |
| `extract` | verifies, then unpacks the binaries, overlays and NitroFS and records the layout in `knowledge/` |
| `census` | explores both CPUs' code and counts instructions, functions, SWIs, I/O registers, assets, textures and sounds into `knowledge/` |
| `inspect arm9 <address>` | which image holds an address, its memory region or register, and its disassembly |
| `recompile --stage all` | translates every reached instruction of both CPUs into C++ in `data/local/generated/`; the next build compiles it into the tool |
| `recompile --stage tests` | writes the CPU test functions to `data/local/generated_tests/` |
| `cpu --smoke`, `--unicorn`, `--unicorn-functions` | checks the translated CPU against the host and against Unicorn (build it first with `third_party\unicorn\build.cmd`) |
| `boot --plan` | the static boot path on both CPUs and the hardware it reaches |
| `run --frames n` | runs the game headless on the native DS machine, rendering both screens offscreen (`--screenshots`, `--script`, `--check-video` and more: see AGENTS.md) |
| `gx --check`, `gx --geometry` | checks the GPU renderer against the CPU reference renderer, and the geometry engine's arithmetic |
| `compare`, `replay`, `frame` | compares screenshots with references, re-renders snapshots, and takes captured frames apart |

## Legal

This project contains no Nintendo code or assets. Use it only with a game you
own and dumped yourself. The project's own code is licensed under the GNU GPL,
version 3 or later ([LICENSE](LICENSE)); third-party components keep their
own licences ([THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)).
