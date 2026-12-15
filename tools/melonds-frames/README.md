# melonds-frames: the melonDS reference frame harness

A separate small CMake project (never part of the main build, never linked into `nintendogs` or `nintendogs-tool`) that runs the game on **melonDS 1.1's core**, headless, and
writes PNGs of both screens at the frames asked for, a hash of both screens for every frame, and a JSON manifest (DESIGN.txt section 6: melonDS gives native-resolution frames of
fixed scenes, to separate rendering bugs from capture artefacts; where it and hardware footage disagree, hardware wins).

* Licence: melonDS is GPL-3.0; this harness links its core and is distributed under the same licence (THIRD_PARTY_NOTICES.txt). It is built locally and never shipped with the player files.
* Version: melonDS 1.1 (released 2025-11-18), the source tarball `data/local/downloads/melonds-1.1/melonDS-1.1-source.tar.gz` (SHA-256 61e339bcb18a68a17485973637d972ea628c5624d7e6b8adf6870f895d5e26fd, in SOURCE.txt beside it),
  extracted to `data/local/melonds-src/melonDS-1.1`. The core is built from that source with its own CMake files (`add_subdirectory`), as a static library, with the interpreter (no JIT), the software
  2D and 3D renderers, no OpenGL renderer, no GDB stub and no Qt/SDL frontend. Nothing outside the tarball is needed: the core bundles its own dependencies (Teakra, FatFs, xxhash, SHA-1,
  AES, blip-buf) and FreeBIOS (the free replacement ARM7/ARM9 BIOS by Gilead Kutnick, BSD licence, compiled into the core). `dirent.h` is the one thing the MSVC runtime lacks, and the core
  only includes it: `compat/dirent.h` is an empty stand-in.
* Build: `tools\melonds-frames\Build.cmd` (clang-cl, Ninja, three workers; output `data/local/melonds-frames-build/melonds-frames.exe`). About a minute and a half. Built with clang 23.1.6 here.
* No BIOS or firmware dump is used anywhere: FreeBIOS and melonDS's generated firmware, direct boot.

## Settings that match the tool's own runs

| | melonDS side (main.cpp) | nintendogs-tool side |
|---|---|---|
| owner | "Player", colour 0, birthday 1 January, English, no message | `OwnerProfile{}` (src/system/firmware.h) |
| touch calibration | ADC (512,512) = pixel (32,32), ADC (3584,2560) = pixel (224,160): 16 counts a pixel | `kTouchCalibration` |
| user settings bytes | the same 0x100 bytes written into both copies (CRC-16s computed) | `write_user_settings` |
| wireless MAC | 00:16:56:00:00:01 (the game mixes it into its random number seed) | the synthesised firmware's |
| save | blank 2 Mbit flash: 256 KiB of FFh (what melonDS's ROM list gives this game code) | a blank 0x40000 image |
| RTC | 2000-01-01T00:00:00 (`--rtc` to change), 12-hour mode as both power on | `run --rtc`, the same default |
| input | `tests/README-input-script.txt` scripts, applied before each frame | `run --script`, applied at the start of each frame |

## Use

    melonds-frames --rom FILE.nds [--script FILE] --out DIR [--frames LIST|@FILE] [--until N] [--hashes] [--rtc YYYY-MM-DDTHH:MM:SS]
                   [--ram-dump FRAME[,FRAME..]] [--dump-ram HEXADDRESS,LENGTH] [--poke FRAME:HEXADDRESS=HEXVALUE,..] [--verbose]

Frame F is the F-th call of `NDS::RunFrame` (scanlines 0-262 from power on): its VBlank is VBlank number F and the framebuffers afterwards hold the picture of its 192 visible scanlines,
the numbering of `nintendogs-tool run --screenshots`. Output: `frame_<NNNNNN>_top.png` / `_bottom.png` (256x192, 8-bit RGB from melonDS's 6-bit channels widened as `(v << 2) | (v >> 4)`),
`frames.tsv` (`frame`, FNV-1a of each screen's RGB bytes, with `--hashes`), `manifest.json`, and `ram_frame_<N>.bin` (main RAM, 4 MiB, with `--ram-dump`). Exit 0 ok, 1 melonDS stopped, 2 usage, 3 internal error.

`--poke` writes main RAM words after a frame runs: a diagnostic to separate the causes of a difference (never part of a result; the first set's puppies are not made equal by it, see knowledge/README.md).

`tests/first-set.cmd` runs the whole first reference set: this harness, `nintendogs-tool run` on the same script, and `nintendogs-tool compare`.
