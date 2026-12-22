<p align="center">
  <img src="resources/nintendogs.png" alt="Project icon, an orange paw print" width="128">
</p>

<h1 align="center">Nintendogs: Best Friends Recompilation</h1>

<p align="center">
  <strong>An unofficial native PC version of the Nintendo DS game</strong>
</p>

<p align="center">
  <em>From the creator of the <a href="https://github.com/timftw21/switchTTYD-recompilation">Paper Mario: The Thousand-Year Door</a>, <a href="https://github.com/timftw21/burnout2-recompilation">Burnout 2</a>, <a href="https://github.com/timftw21/scoobymm-recompilation">Scooby-Doo! Mystery Mayhem</a> and <a href="https://github.com/timftw21/smbd-recompilation">Super Monkey Ball Deluxe</a> recompilations.</em>
</p>

This project is an unofficial native version of the Nintendo DS game *Nintendogs* (the "Best Friends" USA cartridge) for Windows x64, with Linux x86-64 to follow. It aims for the original gameplay, timing, sound and look on both screens. Your mouse is the stylus and your PC's microphone is the DS microphone. Optional enhancements are available. This fan project is independent of Nintendo.

**There are no game downloads.** Kennel Setup builds the game on your PC from your own dump of the cartridge. It contains the project's own program and a compiler, and no game code. Game files and compiled game code are never distributed here. See [Legal](#legal).

**Early development.** The game boots, lets you choose your first puppy, plays and saves. Only the start of the game has been checked in detail, so expect bugs and stops further in.

**[Download Kennel Setup 0.2.0 for Windows x64](https://github.com/timftw21/nintendogs-recompilation/releases/download/v0.2.0/KennelSetup.exe)** · [Release notes](https://github.com/timftw21/nintendogs-recompilation/releases/tag/v0.2.0) · [Installation](#installing-with-kennel-setup-windows-x64) · [Building from source](#building-the-game-windows-x64) · [Controls](#controls)

## What's new in 0.2.0

Every source file was checked against the cartridge, the DS's hardware documentation and melonDS. Most of these fixes come from that. To update, see [Installing with Kennel Setup](#installing-with-kennel-setup-windows-x64).

- **Bark Mode** no longer stops the game. It searches for other players, keeps going with the lid closed and takes you back to the Home menu. Meeting another player is not possible yet.
- **Your save is safer.** Importing a save never overwrites an earlier backup, two running copies of the game can no longer overwrite each other's progress, and a save that cannot be written when you close the game is kept in a file beside it.
- **Smoother saving.** The game no longer falls behind, with a gap in the sound, each time it saves.
- **Fewer stops.** Opening the lid could freeze the game, and a trimmed `.nds` file stopped it at the training book.
- **Like a DS.** Answering Yes to "Power off now?" closes the game. Moving the clock forward no longer makes your dogs hungry and dirty; clock changes now apply after a restart.
- **Settings.** Escape closes a list instead of the whole window, the microphone's level meter works, controllers connected later can use the settings, and separate windows and full screen follow the right monitor.
- **Input and sound.** Clicks land on the exact pixel in rotated and full-screen layouts, taps made while the game is paused are ignored, a sound device or microphone you unplug works again when it returns, and closing the lid no longer pops.
- **Internal resolution.** The intro and the kennel door no longer flicker, and textures are sharper at 2× to 4×.
- **Clear messages.** If the game cannot start or has to close, it says why.
- **Kennel Setup** accepts your dump whatever its file extension, and a virus scanner checking the new files no longer spoils the installation.

Version 0.1.0 is described in [its release notes](https://github.com/timftw21/nintendogs-recompilation/releases/tag/v0.1.0).

## AI disclosure

OpenAI Codex and Anthropic Claude have assisted with development and research. Changes are checked using CPU checks against the Unicorn reference emulator, comparisons between the graphics card's renderer and a CPU reference renderer, scripted gameplay compared frame by frame with melonDS, and frame and performance captures. Those checks establish specific results, rather than complete game compatibility.

## Legal

This section describes the project's policy. It is not legal advice, and you are responsible for following the laws where you live.

- **Not affiliated with Nintendo.** This is an unofficial fan project, not affiliated with, endorsed or sponsored by Nintendo Co., Ltd. *Nintendo*, *Nintendo DS* and *Nintendogs* are trademarks of Nintendo. Their names appear here only to identify the game this project works with. The project icon is original artwork.
- **No game content in this repository.** It holds original source code, third-party libraries under their own licenses, and factual records about the supported cartridge, used to verify your dump and work with it. These records are file names, sizes, hashes, addresses and instruction statistics. Apart from the screenshots in this README, the repository contains no game code, graphics, sound, text or firmware.
- **You need your own copy.** You must own the game cartridge and dump it yourself. Everything made from your copy, including the unpacked files in the `data\local` folder and the compiled game in the `build` folder, stays on your machine.
- **Nothing made from the game is shared.** A build contains code translated from the game, so this project never distributes builds, and you should not share yours. Kennel Setup contains no game code: it builds the game from your copy on your PC. Do not share the folder it installs into, your `data\local` or `build` folders, or your ROM.
- **No piracy.** Issues and pull requests that ask for, include or link to game files, ROMs, firmware or builds will be closed. This project does not help anyone obtain the game in any way other than buying it.
- **Rights holders:** if you have a concern about this repository, please open an issue or contact the owner through GitHub, and it will be addressed promptly.

## Screenshots

Captured at 4× internal resolution.

| The Kennel | Choosing a Puppy |
| :---: | :---: |
| [<img src="resources/screenshots/kennel-door.jpg" alt="The kennel's front door with the Please knock! bubble on the touch screen" width="400">](resources/screenshots/kennel-door.jpg) | [<img src="resources/screenshots/choosing-a-puppy.jpg" alt="Three Miniature Dachshund puppies on the kennel lawn, with the breed's description on the touch screen" width="400">](resources/screenshots/choosing-a-puppy.jpg) |
| **Meeting Your Puppy** | **Home** |
| [<img src="resources/screenshots/puppy-close-up.jpg" alt="A close-up of a Miniature Dachshund puppy, with its price and personality on the touch screen" width="400">](resources/screenshots/puppy-close-up.jpg) | [<img src="resources/screenshots/home.jpg" alt="The puppy sitting in the living room, with the Home menu on the touch screen" width="400">](resources/screenshots/home.jpg) |

## Current status

### Known issues

- Only the start of the game has been checked in detail. Walks, shopping and contests have barely been played.
- Bark Mode cannot meet another player yet.
- Voice commands depend on your microphone and its gain. The thresholds the game uses to recognise speech and blowing have not been identified yet.
- Sound is close to the DS but not yet proven identical to it.

### What works

- Startup, the logos, the kennel, choosing and buying your first puppy, and the first scenes at home. Of 43 reference scenes, 36 match melonDS exactly at native resolution. The other seven differ only in text about the puppy on the touch screen: which puppy the game offers depends on timing.
- Both screens on Vulkan with vertical, horizontal, focus, single-screen and separate-window layouts, rotation and three filters.
- The stylus by mouse, touch screen, pen or controller, and buttons by keyboard or controller, all rebindable.
- Saving and loading. Saves are plain `.sav` files that flash carts and emulators also use, and an interrupted save never leaves a half-written file.
- Bark Mode's search, with nobody in range.
- The real-time clock, the game's sound and the microphone, with push-to-talk, a blow key and recorded voice clips.
- Enhancements: 1× to 4× internal resolution for 3D.
- Frame captures and performance captures for bug reports.

### What still needs work

- Testing the rest of the game.
- A setup program that installs the build tools.
- More enhancements: widescreen 3D, pacing matched to your monitor, instant loading, LCD colour and network Bark Mode.
- Linux x86-64. Windows comes first; macOS is undecided.

## Installing with Kennel Setup (Windows x64)

You need Windows 10 or 11 x64, a processor with AVX2 (most made since 2015), a graphics card and driver with Vulkan 1.3 and 64-bit shader integers, about 1 GB of free space, and your own dump of *Nintendogs: Best Friends* (USA), game code AD5E, as a `.nds` file.

1. Download `KennelSetup.exe` from the [Releases page](https://github.com/timftw21/nintendogs-recompilation/releases/latest), open it and choose your `.nds` file, or drop it on the window. The game goes into `%LOCALAPPDATA%\Programs\Nintendogs Recompilation` unless you choose another place with **Change**. Setup makes a new folder and leaves existing files alone.
2. Select **Install**. Setup checks your copy against the supported cartridge's hashes, then translates and compiles the game on your PC, which takes a minute or a few depending on your PC. If something is wrong, it says what in plain words.
3. Select **Play**. Later, open `nintendogs.exe` in the installed folder.

Setup is not code-signed, so Windows may warn about an unknown publisher. The installed folder holds everything the game needs, and nothing is written elsewhere. To remove it, close the game and delete the folder, after backing up `data\user` if you want to keep your save and settings. To update, back up `data\user`, delete the old folder, install the new version and copy `data\user` back.

## Building the game (Windows x64)

### What you need

- **Your own dump of *Nintendogs: Best Friends* (USA)**, game code AD5E: a `.nds` file, either the full 256 Mbit dump or a trimmed copy. Other games and revisions are refused.
- Windows x64.
- Visual Studio 2022 or newer with the C++ build tools and the Windows SDK.
- Clang/LLVM 23 or newer, installed in its default folder or on `PATH`.
- CMake and Ninja. Visual Studio's CMake tools include both.
- The Vulkan SDK 1.4.357 or newer, with `VULKAN_SDK` set. Its installer sets it.
- Git.
- A graphics card and driver with Vulkan 1.3 and 64-bit shader integers, for example a recent NVIDIA GeForce or AMD Radeon.

### Steps

Install the tools, then clone the repository and run these from its folder in PowerShell:

```powershell
git clone https://github.com/timftw21/nintendogs-recompilation.git
cd nintendogs-recompilation
```

1. Put your `.nds` file in the `Nintendogs - Best Friends` folder.
2. Run `.\Install.cmd`.
3. Run `.\Play.cmd` to start the game.

Install.cmd does the following:

1. Builds the tools and checks them.
2. Checks your ROM against the supported cartridge's hashes.
3. Unpacks the game into the `data\local` folder.
4. Translates both of the DS's processors' code to C++ and compiles it.

The compile is the longest step. Your ROM is never modified. If something is wrong, Install.cmd stops and says what in plain words, for example another game, another revision, an incomplete dump or one with an encrypted secure area.

### Updating an existing installation

1. Close the game and back up `data\user`, which holds your save and settings.
2. Run `git pull --ff-only` in the source folder.
3. Run `.\Install.cmd` again to rebuild the game, then start it with `.\Play.cmd`. The rebuild keeps your save and settings.

## Game settings

Press **F1**, or **Back** and **Start** together (or the **Guide** button) on a controller, to open the settings. The game keeps running behind them but takes no input. Changes save automatically to `data\user\settings.json` and apply at once, except the owner profile and the clock, which need a restart.

- **Display:** full screen, the display to use, vertical sync, the screen layout, rotation, the gap between the screens, integer scaling and filtering.
- **Touch:** the cursor's look, when it hides, whether the mouse stays on the touch screen, and the controller pointer's speed.
- **Microphone:** the device, a live level meter, gain, noise gate, push-to-talk, the blow key and voice clips.
- **Audio:** sound on or off, volume, the output device and latency.
- **Controls:** keyboard and controller presets, and every DS button, the lid, blow and push-to-talk on both.
- **Profile:** your DS owner name, birthday, favourite colour and language, and the game's clock (all applied after a restart). As on a DS, moving the clock forward does not make your dogs hungry or dirty.
- **Saves:** import or export a `.sav`. Importing keeps your current save as `nintendogs.sav.bak` (with the date in the name when there is one already) and restarts the game. To go back, import that file.
- **Enhancements:** off by default, and all of them stay off while **Original** is on.
  - **Internal resolution:** 1× (256×192, the original), 2×, 3× or 4× (1024×768) for 3D scenes. Text, menus and other 2D graphics stay at the DS's resolution, and so does 3D while the game shows it on both screens (the intro and the kennel door).
- **Advanced:** live diagnostics, input recording, debug captures and restoring every default.

Use the mouse, or the arrow keys and Enter (a controller's D-pad and A). Page Up and Page Down (or the shoulder buttons) change the page, and Escape (B) or F1 closes the settings. The buttons at the bottom restart or quit the game.

## Controls

The mouse is the stylus: press the left button over the bottom screen and drag. Past the edge, the stylus stays on the edge while you hold the button. A touch screen or pen works the same way. On a controller, the right stick moves a pointer over the bottom screen, either trigger presses it and clicking the stick recentres it.

Controllers use the DS's button positions: the right face button is **A** and the bottom one is **B**. The keyboard has two presets, **Letters** (the default) and **Positional**.

| DS | Keyboard (Letters) | Keyboard (Positional) |
| --- | --- | --- |
| D-pad | Arrow keys | W / A / S / D |
| A / B / X / Y | X / Z / S / A | L / K / I / J |
| L / R | Q / W | U / O |
| Start / Select | Enter / Backspace | Enter / Backspace |
| Lid | F4 | F4 |
| Blow into the microphone | Hold B | Hold B |
| Push-to-talk | Hold V | Hold V |

| Key | What it does |
| --- | --- |
| F1 | Open the settings |
| F2 | Pause the game (the real-time clock keeps going) |
| F3 | Next layout: vertical, horizontal, focus, single, separate windows |
| F5 | Swap which screen is large, shown or on the left |
| F6 | Rotate the picture a quarter turn |
| F7 | Next filter: nearest, sharp bilinear, bilinear |
| F8 | Integer scaling on or off (Ctrl+F8: vertical sync) |
| F9 | Capture a frame for a bug report |
| F10 | Record 5 seconds of performance |
| F11 | Full screen |
| F12 | Screenshot of both screens in `data\user\screenshots` |
| [ and ] | Change the gap between the screens |

Change bindings in **Controls**.

### The microphone

Nintendogs listens for your puppy's name, the commands you teach it and, for the Bubble Blower, your breath. The game opens your microphone **only while it is listening and you hold V** (push-to-talk, on by default). A red disc in the window's top right corner shows whenever your microphone is being captured, and a grey one shows that the game is waiting for push-to-talk. Nothing is ever written to disk except the voice clips you record yourself.

Teach and use a command at the same gain, because the game learns the sound as it arrives. Hold **B** to blow without speaking into the microphone. `.\Play.cmd --no-mic` never opens the microphone.

## Saves and bug reports

The game's save is a plain 256 KiB `.sav` in `data\user\save\nintendogs.sav`, written as soon as the game finishes saving. Settings are in `data\user\settings.json`. **Back up the whole `data\user` folder.** If the save cannot be written when the game closes, it is kept beside it as `nintendogs.unsaved.sav`: import that file in **F1 → Saves**. Only one running game can use a save: a second start says that the first is still running. The game's clock follows your PC's local time, as a DS shows the time where you are. **F1 → Profile** can shift it.

If the game cannot start or has to close, it says why. If it stops on something it cannot do yet, or stops responding for 5 seconds, it also writes `data\local\reports\run.json`: attach that file to an issue. Started without a terminal (from Explorer or by double-clicking `Play.cmd`), it writes what it would print to `data\local\reports\nintendogs-stderr.txt`. Started from a terminal, it prints there as before.

F9 and F10 write into `data\local\debug`. To report a rendering bug, point the mouse at the wrong pixel and press F9: it writes a frame capture folder that `nintendogs-tool frame <folder>` reads. To report a slowdown, press F10 while it happens: it writes a `perf_*.json` report of frame times and hot spots, which you can attach to an issue. A frame capture holds pieces of the game's graphics, so never attach it; describe what you see instead.

## Development and credits

The game's code is translated ahead of time into native C++23 and compiled with Clang: the ARM9 program with all 30 overlays and the ARM7 program, in ARM and Thumb. There is no CPU emulator or interpreter at run time. The DS's hardware, its BIOS calls and the link between its two processors are implemented natively. The 2D engines, display capture and the 3D renderer run as Vulkan compute shaders that equal a CPU reference renderer bit for bit at native resolution, and the 16 sound channels are mixed natively at the DS's own 32,728.5 Hz.

- SDL3: the window, input, controllers, audio output and the microphone.
- Dear ImGui: the settings.
- Vulkan, volk, the Vulkan Memory Allocator and the SPIR-V headers: rendering.
- stb_image and stb_image_write: screenshots.
- LLVM: disassembly for offline analysis, and the `clang-cl` and LLD that Kennel Setup compiles the game with.
- Unicorn: the reference that the translated CPU code is checked against.
- GBATEK: public documentation of the DS's hardware.
- melonDS: a reference implementation of that hardware, used for research and for frame-by-frame comparisons. Part of the wireless model ([src/system/wifi.cpp](src/system/wifi.cpp)) is derived from it, under the GPL.

`build\release\nintendogs-tool.exe <command>` runs one step at a time. Every command prints a JSON report (also saved in `data\local\reports`) and exits with 0 on success, 1 when a check fails, 2 on a usage error and 3 on an internal error.

| Command | What it does |
| --- | --- |
| `selftest` | checks hashing, CRCs, decompression, the ARM/Thumb decoder, the settings and the overlay against known answers |
| `verify`, `extract`, `census` | checks the ROM, unpacks it into `data\local` and records what the game contains in `knowledge/` |
| `inspect arm9 <address>` | shows which image holds an address, its memory region or register, and its disassembly |
| `recompile --stage all` | translates every reached instruction of both CPUs into C++ and writes the CPU test functions; the next build compiles them (`--stage generate` writes the game alone) |
| `cpu --smoke`, `--unicorn` | checks the translated CPU against the host and against Unicorn |
| `run --frames n` | runs the game headless (`--script`, `--save file.sav`, `--screenshots`, `--check-video`, `--scale 1-4`, `--profile` and more) |
| `gx --check` | checks the GPU renderer against the CPU reference renderer |
| `compare`, `replay`, `frame` | compares screenshots, re-renders snapshots and takes captured frames apart |
| `touch --sweep`, `sound --check`, `audio` | checks the touch calibration on every pixel, the sound mixer against melonDS's, and the microphone path |

The tests in `tests\` play the game against melonDS 1.1 (`first-set.cmd`, `shared-save.cmd`) and check saving (`saves.cmd`), live input (`inject.cmd`), sound (`sound-check.cmd`) and Bark Mode with nobody in range (`bark-mode.cmd <file.sav>`, which needs a save with a puppy that knows its name).

### Building Kennel Setup

Run `.\Build.cmd windows-setup` (no ROM needed). It writes `build\setup\KennelSetup.exe`, the only file a release contains. Setup holds the game program without translated code, its import library, `SDL3.dll`, the `clang-cl` and `lld-link` of your LLVM installation with Clang's own headers, the few project headers the translated code includes, `knowledge\` and the licenses ([the list](src/setup/package.cmake)). It runs `nintendogs.exe --install`, which checks the player's ROM, translates it and compiles `nintendogs-guest.dll` with those tools ([src/setup/install.cpp](src/setup/install.cpp)). Running `KennelSetup.exe --rom <file> --to <folder>` installs without the window.

See [DESIGN.txt](DESIGN.txt), the [research notes](knowledge/README.md) and [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) for the requirements, evidence and dependency notices. ROMs, extracted game files, generated game sources, saves and local diagnostics are intentionally excluded from this repository.

## License

This project's source code is licensed under the [GNU General Public License](LICENSE), version 3 or (at your option) any later version (GPL-3.0-or-later). Third-party components keep their own licenses, listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt). The license does not cover Nintendogs itself or any of its game files, which remain the property of Nintendo and are not distributed here.
