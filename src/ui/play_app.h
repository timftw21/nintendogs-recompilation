#pragma once
// nintendogs: the game's window, input, settings and the threads (DESIGN.txt sections 1, 3, 9, 10 and 13).
//
// Threads: the main thread owns SDL (windows, events, gamepads, the settings and the hotkeys) and turns the host's input into time-stamped events; the emulation thread runs the machine,
// paced to the guest's own clock (system/pacer.h); the presenter thread owns the swap chains and draws the newest composed frame (graphics/presenter.h); the save writer writes the .sav.
// The emulation thread never waits for a window, a monitor or the disk: it hands frames over through the present ring and the save image through the save writer.

#include <string>

#include "install/install.h"

namespace ndogs {

struct PlayArgs {
    fs::path started_in;                // the folder the player started the program in: relative file names among the arguments start from it (play.cpp makes them whole), and a restart goes back to it
    // Script mode (deterministic, for tests): the input script drives the machine as `nintendogs-tool run --script` does, the run is not paced, every frame is presented and recorded,
    // and the process ends when the frames are done.
    std::string script;                 // --script
    u64 frames = 0;                     // --frames (script mode: stop after this many VBlanks)
    std::string frame_hashes;           // --frame-hashes: a TSV of a hash of both screens of every frame the presenter received
    bool exit_when_done = false;        // --exit (script mode always exits when the frames are done; this also exits a normal run when --frames is given)
    // Live injection (a test of the window's real input path): the script's events are turned into SDL keyboard and mouse events at their frame times, in a paced run.
    std::string inject;                 // --inject
    // Window and layout overrides for this run (not saved).
    std::string layout, filter;         // --layout kind, --filter nearest|sharp|bilinear
    int rotation = -1, gap = -1;        // --rotation 0-3, --gap n
    int swap = -1;                      // --swap: the large/shown/left screen is the top one (focus, single, horizontal)
    int integer_scale = -1;             // --integer-scale / --fit
    int width = 0, height = 0;          // --size WxH: the (first) window's client size
    int vsync = -1;                     // --vsync / --no-vsync
    std::string cursor_at;              // --cursor-at X,Y: draw the stylus at this screen pixel (screenshots)
    std::string screenshot_at;          // --screenshot-at frames: press F12 when the run reaches each of these VBlanks (paced runs)
    bool screenshot_singles = false;    // --screenshot-singles: F12 also writes each screen alone
    std::string press_keys;             // --press-keys FRAME:KEY,..: hotkeys pressed by the run when it reaches those VBlanks (a test of F3, F5, F6, F7, F8, F12: key names as SDL prints them)
    std::string screens;                // --screens frames: PNGs of each screen (256x192) of the frames the presenter received, in --shot-dir (script mode)
    std::string window_shots;           // --window-shots frames: PNGs of the window's own pixels at those frames
    std::string shot_dir;               // --shot-dir
    std::string touch_trace, touch_trace_frames;   // --touch-trace file, --touch-trace-frames A-B: the touch controller's conversions and EXTKEYIN reads (system/run.h)
    std::string pacing_trace;           // --pacing-trace file: a TSV of every VBlank's lateness (paced runs)
    std::string save_file;              // --save-file: the .sav to use (read and written) instead of data/user/save/nintendogs.sav
    std::string rtc;                    // --rtc (script mode): the RTC's time at power on
    std::string settings_file;          // --settings: another settings file than data/user/settings.json
    bool no_save_settings = false;      // --no-save-settings: never write the settings
    bool no_audio = false;              // --no-audio: no sound device (script mode never has one)
    bool no_mic = false;                // --no-mic: no recording device (script and inject modes never have one)
    std::string mic_diagnostic;         // --mic-diagnostic [file]: write the microphone diagnostic (no audio) there at exit; default data/user/mic-diagnostic.json (also settings microphone.diagnostic)
    bool vk_validation = false;         // --vk-validation: the Khronos validation layer on the whole Vulkan device (composer, ring and presenter), counted in data/local/reports/nintendogs.json
    bool hidden = false;                // --hidden: the window is not shown (tests that only record)
    int overlay_page = -1;              // --overlay-page N: open the settings overlay on page N (0-8) at the start (screenshots and tests)
    int overlay_hold_ms = 0;            // --overlay-hold MS: close it again after MS host milliseconds (the report says which VBlanks it was open between: the game keeps running)
    int scale = 0;                      // --scale N: the internal resolution of the 3D image for this run (1-4; not saved; 0: the settings')
};

int play_main(const InstallPaths& paths, const PlayArgs& args);

}  // namespace ndogs
