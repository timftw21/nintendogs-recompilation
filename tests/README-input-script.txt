ndogs-input-script, format version 1
====================================

A text file that drives the buttons, the stylus and the lid of a headless run (`nintendogs-tool run --script <file>`) and of the melonDS frame harness
(tools/melonds-frames). The first non-comment line must be `ndogs-input-script 1`. `#` starts a comment. Commands are case-insensitive, one a line.

Time
    Counted in video frames from 1. Frame F is the one whose 192 visible scanlines end at VBlank number F (the VBlank follows it: scanlines 192-262). An event is applied
    at the START of scanline 0 of its frame (unless `line` says otherwise), before the frame's scanlines run: a press at frame F is visible to the game from the start of frame F,
    so a game that reads the keys in its VBlank handler sees it at VBlank F. The cursor starts at frame 1.

    wait N           the cursor moves N frames on
    at F             the cursor jumps to frame F (not backwards)
    line L           the following events apply at scanline L (0-262) of their frame; the melonDS harness runs whole frames and accepts only line 0

Buttons (a b select start right left up down r l x y)
    key down K       the button is held from the cursor on
    key up K         released
    press K [N]      held at the cursor, released N frames later (default 3); the cursor does not move

Stylus (the bottom screen, 256x192, origin top left)
    touch down X Y   the stylus touches at pixel X, Y from the cursor on
    touch move X Y   it moves there
    touch up         lifts
    tap X Y [N]      down at the cursor, up N frames later (default 3)
    drag X0 Y0 X1 Y1 N   down at X0,Y0; one step to X1,Y1 each frame over N frames; up one frame after the last

Other
    lid open | lid close
    mark NAME        records the frame the cursor is at under NAME (reported by `run`, used by `compare` to name scenes)

Microphone (the AUX channel of the touch controller; DESIGN.txt section 15)
    clip FILE [G]    plays a WAV (16-bit PCM, mono or stereo, any rate; stereo is averaged) into the microphone from the cursor on, its samples scaled by G (default 1, above 0 and up to 8)
    blow N [L]       shaped noise (low-pass, breath on a microphone) for N frames at level L (a fraction of full scale, default 1, above 0 and up to 1), 25 ms attack and 40 ms decay
    The file name keeps its case and is read when the event is applied, relative to where the tool runs. Synthetic clips are made by `nintendogs-tool audio --make-clip FILE --kind a|b|c|tone|noise|blow`
    (deterministic; written under data/local, never committed). The game's conversions read the clip at their own virtual times, scaled by the amplifier's gain (power-management register 3: 20,
    40, 80, 160; full scale at 160) and clipped to 000h-FFFh; silence is 800h. `nintendogs-tool run --mic-wav FILE` writes what the game read as a WAV (8 kHz timeline).
    The melonDS harness ignores these events (it has no microphone input).

Edits are applied in time order (stably: those at the same time in the order written), so the file may list a stylus stroke or a release out of time order, as `press` and `tap` do themselves.
The state after each time is the whole input state: buttons, stylus, lid. Events at the same frame and line merge. `touch move` before any `touch down` is a `touch down`.
The parser is src/common/input_script.h (the standard library only); nintendogs-tool and the melonDS harness both include it.

What the machine does with it: KEYINPUT and EXTKEYIN change at that time, the key interrupt (KEYCNT bits 14-15) is raised when its condition becomes true, the touch controller reads
16 ADC counts a pixel (the synthesised calibration is exact: a pixel's reading is 16 x the pixel), the pen bit of EXTKEYIN follows the stylus, and the lid opening raises the ARM7's lid interrupt.
