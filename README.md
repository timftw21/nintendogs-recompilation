# Nintendogs: Best Friends recompilation

An unofficial, native, ahead-of-time recompilation of the Nintendo DS game
*Nintendogs* (the "Best Friends" USA cartridge) for Windows x64, and later
Linux x86-64. It aims for the original gameplay, timing, sound and look on
both screens, with the touch screen driven by the mouse and the microphone by
your PC's microphone. This fan project is independent of Nintendo.

**There are no game downloads.** You build the game yourself from your own
dump of the cartridge. Game files and compiled game code are never distributed
here.

**Early development.** Steps 1 to 4 are done and step 5 has begun: the game boots and plays in a window with both screens, buttons, the stylus (mouse, touch screen, pen or
gamepad), saves and the clock. **There is no sound yet** (step 5, phase 2) and no settings screen (phase 3: the layout, keys and cursor are keys and a settings file for now). What the
game contains is in [knowledge/](knowledge/README.md). [DESIGN.txt](DESIGN.txt) holds the design and the implementation order.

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

## Playing

After `Install.cmd` has built everything and unpacked your game, `Play.cmd` opens it in a window (`Play.cmd --help` lists the options). The first start takes a few seconds while the game
is prepared. The window shows the two screens one above the other; close it to quit.

**Buttons.** Keyboard, the preset "labels": arrows = D-pad, X = A, Z = B, S = X, A = Y, Q = L, W = R, Return = Start, Backspace = Select. The preset "positional" (`buttons.keyboard_layout` in
`data\user\settings.json`) puts the D-pad on WASD and the face buttons on I J K L as the DS's diamond (L = A, K = B, I = X, J = Y), U and O are the shoulders. A gamepad: D-pad or left stick, the face
buttons by position (east is A, as on the DS) or, with `buttons.gamepad_layout` "labels", by their printed letters; shoulders = L and R, Start and Back = Start and Select.

**The stylus.** Press the left mouse button over the bottom screen; drag to move it; past the edge it stays on the edge while you hold. A touch screen or a pen works the same. With a gamepad
the right stick moves a pointer over the bottom screen (faster the further you push), either trigger presses, a click of the right stick recentres it. The stylus is drawn over the screen and
hides after three idle seconds.

**The settings (F1).** F1, or a gamepad's Back and Start together (or its Guide button), opens the settings over the game and pauses it: display and screen layout, touch and the cursor,
the microphone (device, gain with a live meter, noise gate, push-to-talk, recording voice clips), sound, the controls (every DS button, the lid, blow and push-to-talk on the keyboard
and on a gamepad), your DS profile (name, birthday, favourite colour, language: used at the next start, with a Restart button) and the game's clock, importing and exporting the save,
enhancements, and an advanced view. Use the mouse, or the arrow keys and Enter (a gamepad's D-pad and A); Page Up and Page Down (or the shoulder buttons) change the page; Escape (B)
or F1 closes it. Changes apply at once and are saved.

**Keys while playing.**

| Key | What it does |
|---|---|
| F1 | the settings (above) |
| F2 | pause the game's clock (the real-time clock keeps going) |
| F3 | next layout: vertical, horizontal, focus, single, separate windows |
| F4 | close or open the lid (rebind it in the settings) |
| F5 | swap which screen is the large one (focus), the shown one (single) or the left one (horizontal) |
| F6 | rotate the picture a quarter turn |
| F7 | next filter: nearest, sharp bilinear, bilinear |
| F8 | whole-number scaling on or off (Ctrl+F8: VSync on or off) |
| F9 | debug: capture the next frame in `data\local\debug` (every line, layer and polygon; `nintendogs-tool frame <folder>` reads it) |
| F10 | debug: capture 5 seconds of performance in `data\local\debug` |
| F11 | full screen |
| F12 | screenshot of both screens, 256x384, in `data\user\screenshots` |
| [ and ] | gap between the screens, 2 pixels at a time |
| V | push-to-talk: hold it while you speak (on by default; `microphone.push_to_talk`) |
| B | hold to blow. A blue wind icon appears in the top right while you hold the key or bound controller button. |

Everything above is kept in `data\user\settings.json`, which you may edit while the game is closed (a wrong value is an error that names it; delete the file to start again).

**Saves.** The game's save is a plain 256 KiB `.sav` in `data\user\save\nintendogs.sav`, the same format flash carts and emulators use, written as soon as the game finishes saving. The
Saves page imports one (the current save is kept as `nintendogs.sav.bak` and the game restarts) or exports a copy. **The clock.** The game sees your PC's local time, as a DS shows the
time where you are; the Profile and clock page (or `clock.offset_seconds` in the settings) shifts it, at once.

**Sound.** The game's sound plays on your default output device; F2 mutes it with the pause. `audio.volume` (0 to 1), `audio.enabled` and `audio.latency_ms` (how much sound is kept ready, 60 by
default; raise it if you hear gaps) are in the settings. `Play.cmd --no-audio` starts without a device.

**The microphone.** Nintendogs listens for your puppy's name, the commands you teach it and (for the bubble blower) blowing. The game starts listening as soon as you reach the kennel, and the
window opens your recording device **only while the game is listening and you hold V** (push-to-talk); a red microphone disc in the top right corner of the window shows whenever your microphone is being captured, and
nothing is written to disk (no audio, ever, except the clips you put in `data\user\mic` yourself). Settings (`"microphone"` in `data\user\settings.json`):

| Setting | Meaning |
|---|---|
| `enabled` | `false` never opens the microphone (the game hears silence; the keys below still work) |
| `device` | part of a recording device's name (empty: the default device) |
| `gain` | input gain, a factor on what your microphone delivers (1 by default, up to 16): raise it if the dog does not hear you, lower it if the diagnostic reports clipping |
| `gate` | noise gate, 0 to 1 (0, off, by default): 10 ms blocks quieter than this fraction of full scale read as silence; try 0.02 in a noisy room |
| `push_to_talk` | `true` (the default): the microphone is open (and the game hears you) only while the push-to-talk key is held; a grey disc shows the game is waiting. `false` opens it whenever the game listens, which is most of a session |
| `push_to_talk_key` | `"V"` by default (SDL key names) |
| `blow_key` | Hold **B** (default) to use the Bubble Blower. This works with the microphone off and **V** released. |
| `blow_level` | Strength of the simulated breath. The default of `0.5` produces sustained bubbles. The slider covers `0.25` to `1.0`. Lower values in older settings files may be too quiet for the game. |
| `clips` | e.g. `{"1": "name.wav"}`: pressing the key plays that 16-bit WAV from `data\user\mic` into the microphone, so the game hears the same samples each time |
| `diagnostic` | `true` (or start with `Play.cmd --mic-diagnostic`): writes `data\user\mic-diagnostic.json` when you quit: when the device opened and closed, samples delivered, peak and RMS level for every second, clipped samples, gate activity and what the game read. Levels and counts only, no audio |

Train a command and use it with the same gain (the game learns the sound as it arrives). To try it: play to the kennel (the game starts sampling about 19 seconds after start; the grey disc appears), hold V, speak, and watch
the red disc; with the diagnostic on, the report's per-second peaks should follow your voice. `Play.cmd --no-mic` never touches the microphone.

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
| `run --frames n` | runs the game headless on the native DS machine, rendering both screens offscreen (`--screenshots`, `--script`, `--save file.sav`, `--touch-trace`, `--check-video` and more: see AGENTS.md) |
| `gx --check`, `gx --geometry` | checks the GPU renderer against the CPU reference renderer, and the geometry engine's arithmetic |
| `compare`, `replay`, `frame` | compares screenshots with references, re-renders snapshots, and takes captured frames apart |
| `touch --sweep` | puts the stylus on every pixel of the touch screen and checks that the game's own translated touch conversion gives the pixel back |
| `sound --check` | replays the game's sound register writes through our mixer and through melonDS's and checks that the output is the same, sample for sample (`tests\sound-check.cmd`) |
| `audio` | renders and analyses sound offline, makes synthetic test clips for the microphone (`--make-clip`), and writes what the game read from the microphone (`--mic`) |

The tests in `tests\` play the game against melonDS 1.1 (`first-set.cmd`: the first 43 reference scenes; `shared-save.cmd`: both emulators started from one save with a dog), check
saving (`saves.cmd`), the window's live input (`inject.cmd`) and the sound (`sound-check.cmd`).

## Legal

This project contains no Nintendo code or assets. Use it only with a game you
own and dumped yourself. The project's own code is licensed under the GNU GPL,
version 3 or later ([LICENSE](LICENSE)); third-party components keep their
own licences ([THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)).
