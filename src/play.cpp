// nintendogs: the game (DESIGN.txt sections 1, 8 and 9). Play.cmd starts it. The window, the input and the threads are src/ui/play_app.cpp; the machine, the translated game and the
// graphics are the same core nintendogs-tool uses.

#include <cstdio>
#include <cstdlib>
#include <format>
#include <print>
#include <string>
#include <vector>

#include "common/file.h"
#include "install/install.h"
#include "install/supported.h"
#include "ui/play_app.h"
#ifdef NDOGS_PLAYER
#include "setup/install.h"
#include "setup/module.h"
#endif

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#endif

using namespace ndogs;

namespace {

constexpr const char* kUsage = R"(usage: nintendogs [options]

Starts the game in its window. Keys, mouse and gamepad: README.md. The first start needs Install.cmd to have unpacked the game.

options for players:
  --layout vertical|horizontal|focus|single|separate   the screens' arrangement for this run (F3 cycles it while playing)
  --rotation 0-3      quarter turns clockwise     --gap n   native pixels between the screens
  --filter nearest|sharp|bilinear                 --integer-scale / --fit
  --size WxH          the window's size           --vsync / --no-vsync
  --save-file file    use this .sav (read and written) instead of data/user/save/nintendogs.sav
  --settings file     use another settings file than data/user/settings.json
  --scale 1-4         the internal resolution of the 3D image for this run (not saved; script mode is 1 otherwise)

options for tests (they run the game without a player):
  --script file       drive the game from an input script, unpaced and deterministic, presenting every frame (tests/README-input-script.txt)
  --frames n          stop after n VBlanks         --exit   end the process when the run is done
  --frame-hashes file write a TSV of a hash of both screens of every frame the presenter received (script mode)
  --inject file       paced run; the script's events are fed to the window as keyboard and mouse events
  --window-shots list frames whose window pixels are saved as PNGs (script mode)   --shot-dir dir
  --screenshot-at list   press F12 when the paced run reaches each of these VBlanks        --screenshot-singles   F12 also writes each screen alone
  --press-keys list   FRAME:KEY,.. hotkeys pressed when the paced run reaches those VBlanks (F3 layout, F5 swap, F6 rotate, F7 filter, F8 whole-number scaling, F12 screenshot)
  --screens list      frames whose two screens are saved as 256x192 PNGs, as the presenter received them (script mode; `nintendogs-tool compare` reads them)
  --cursor-at X,Y     draw the stylus at that screen pixel   --swap   the top screen is the large, shown or left one
  --rtc YYYY-MM-DDTHH:MM:SS   the RTC at power on (script mode)   --hidden   do not show the window   --no-save-settings   --no-audio   --no-mic   --mic-diagnostic [file]   --vk-validation
  --overlay-page N   open the settings overlay (F1) on page N at the start: 0 Display, 1 Touch, 2 Microphone, 3 Audio, 4 Controls, 5 Profile, 6 Saves, 7 Enhancements, 8 Advanced
  --overlay-hold MS   close that overlay again after MS milliseconds (the report's "overlay" says which VBlanks it was open between: the game keeps running)
  --touch-trace file   a TSV of the touch controller's conversions and EXTKEYIN reads (with --touch-trace-frames A-B)
)";

#ifdef _WIN32
// A crash of the host program itself (a bug here, not a stop of the guest) is reported with the faulting address and the call chain as offsets into nintendogs.exe, which the link map
// beside it (nintendogs.map) turns into function names; the guest's own faults are handled before this sees them (system/run.cpp).
LONG CALLBACK crash_reporter(PEXCEPTION_POINTERS info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    static bool reported = false;
    if (reported) return EXCEPTION_CONTINUE_SEARCH;
    reported = true;
    const auto base = reinterpret_cast<unsigned long long>(GetModuleHandleW(nullptr));
    std::string text = std::format("the game crashed: access violation at nintendogs.exe+0x{:x}, {} address 0x{:x}, thread {}; call chain:", reinterpret_cast<unsigned long long>(info->ExceptionRecord->ExceptionAddress) - base,
                                   info->ExceptionRecord->ExceptionInformation[0] == 1 ? "writing" : "reading", static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]), GetCurrentThreadId());
    void* frames[48];
    const USHORT n = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) text += std::format(" +0x{:x}", reinterpret_cast<unsigned long long>(frames[i]) - base);
    std::println(stderr, "{}", text);
    std::fflush(stderr);
    try {
        write_text("data/local/reports/crash.txt", text + "\n");
    } catch (...) {
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

#ifdef _WIN32
bool is_console(HANDLE handle) {
    DWORD mode = 0;
    return handle && handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode);
}

// A handle that leads somewhere: a console, a file or a pipe (a process started without a console may hold none, or a stale one).
bool usable(HANDLE handle) { return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN; }

// Started by a double-clicked Play.cmd (it sets NINTENDOGS_PLAY_CMD when %cmdcmdline% names it, which an interactive cmd's does not), the console holds only that script's
// cmd and this process: no terminal is watching. The game then starts again without a console and this one returns at once, so that Play.cmd ends and its window closes.
// Started by Play.cmd from a terminal (PowerShell, Windows Terminal, an interactive cmd, a script), the terminal shares the console and nothing changes.
bool hand_over_from_play_cmd() {
    wchar_t marker[8];
    if (!GetEnvironmentVariableW(L"NINTENDOGS_PLAY_CMD", marker, 8)) return false;
    SetEnvironmentVariableW(L"NINTENDOGS_PLAY_CMD", nullptr);
    DWORD processes[3] = {};
    if (!GetConsoleWindow() || GetConsoleProcessList(processes, 3) != 2) return false;
    std::wstring exe(4096, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    std::wstring command = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) return false;   // then it plays here, as before
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Points a standard stream at a file and the process's standard handle at the same file, so a direct write to the handle (GetStdHandle) lands there too.
void reopen_standard(FILE* stream, DWORD which, const fs::path& path, const wchar_t* mode) {
    if (!_wfreopen(path.c_str(), mode, stream)) return;
    if (stream != stdin) setvbuf(stream, nullptr, _IONBF, 0);
    SetStdHandle(which, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream))));
}

// No console window unless a terminal started the game (as ttyd does, D:\switchTTYD-recompilation): a terminal, or a parent that redirects the output, gets it as before. A
// console made for this process alone (started from Explorer or a shortcut on Windows before 11 24H2, whose manifest policy is ignored there) is let go at once, after a brief
// flash. Output that then has nowhere to go is kept: the standard error (the nintendogs: lines, errors, a crash) in data/local/reports/nintendogs-stderr.txt, the standard
// output in NUL, so that neither writes through a stale console handle that a file opened later could reuse.
void leave_own_console() {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE), in = GetStdHandle(STD_INPUT_HANDLE);
    const bool out_console = is_console(out), err_console = is_console(err), in_console = is_console(in);
    DWORD processes[2] = {};
    const bool own = GetConsoleWindow() != nullptr && GetConsoleProcessList(processes, 2) == 1;
    if (own) FreeConsole();
    auto nowhere = [&](HANDLE handle, bool was_console) { return !usable(handle) || (own && was_console); };
    if (nowhere(err, err_console)) {
        std::error_code ignored;
        fs::create_directories("data/local/reports", ignored);
        reopen_standard(stderr, STD_ERROR_HANDLE, "data/local/reports/nintendogs-stderr.txt", L"w");
    }
    if (nowhere(out, out_console)) reopen_standard(stdout, STD_OUTPUT_HANDLE, L"NUL", L"w");
    if (nowhere(in, in_console)) reopen_standard(stdin, STD_INPUT_HANDLE, L"NUL", L"r");
}
#endif

fs::path executable_folder() {
#ifdef _WIN32
    std::wstring buffer(4096, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(n);
    return fs::path(buffer).parent_path();
#else
    return fs::read_symlink("/proc/self/exe").parent_path();
#endif
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** wargv) {
    std::vector<std::string> storage;
    for (int i = 0; i < argc; ++i) storage.push_back(display(fs::path(wargv[i])));
    std::vector<char*> pointers;
    for (auto& s : storage) pointers.push_back(s.data());
    char** argv = pointers.data();
    if (hand_over_from_play_cmd()) return 0;
#else
int main(int argc, char** argv) {
#endif
    // The install root: the folder with knowledge/ and DESIGN.txt, the current folder when it is one, else the nearest above the executable.
    {
        std::error_code ec;
        fs::path root = fs::current_path(ec);
        if (!fs::exists(root / "knowledge", ec)) {
            fs::path from = executable_folder();
            for (int i = 0; i < 6 && !from.empty(); ++i) {
                if (fs::exists(from / "knowledge", ec)) {
                    root = from;
                    break;
                }
                from = from.parent_path();
            }
        }
        fs::current_path(root, ec);
    }
#ifdef _WIN32
    leave_own_console();
    AddVectoredExceptionHandler(0, crash_reporter);
#endif
#ifdef NDOGS_PLAYER
    // The installer (setup/install.h): KennelSetup.exe runs nintendogs.exe --install from its unpacked files.
    if (argc >= 2 && std::string_view(argv[1]) == "--install") {
        try {
            return setup::install_main(executable_folder(), argc, argv, 2);
        } catch (const std::exception& e) {
            std::println(stderr, "error: {}", e.what());
            MessageBoxW(nullptr, utf8_path(std::string("Setup could not continue.\n\n") + e.what()).wstring().c_str(), L"Kennel Setup", MB_OK | MB_ICONERROR);
            return 3;
        }
    }
#endif
    PlayArgs args;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto value = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::print(stderr, "{} needs a value\n{}", what, kUsage);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") {
            std::print("{}", kUsage);
            return 0;
        }
        else if (arg == "--script") args.script = value("--script");
        else if (arg == "--frames") args.frames = std::strtoull(value("--frames").c_str(), nullptr, 10);
        else if (arg == "--frame-hashes") args.frame_hashes = value("--frame-hashes");
        else if (arg == "--exit") args.exit_when_done = true;
        else if (arg == "--inject") args.inject = value("--inject");
        else if (arg == "--layout") args.layout = value("--layout");
        else if (arg == "--filter") args.filter = value("--filter");
        else if (arg == "--rotation") args.rotation = std::atoi(value("--rotation").c_str());
        else if (arg == "--gap") args.gap = std::atoi(value("--gap").c_str());
        else if (arg == "--swap") args.swap = 1;
        else if (arg == "--integer-scale") args.integer_scale = 1;
        else if (arg == "--fit") args.integer_scale = 0;
        else if (arg == "--vsync") args.vsync = 1;
        else if (arg == "--no-vsync") args.vsync = 0;
        else if (arg == "--size") {
            const std::string v = value("--size");
            if (std::sscanf(v.c_str(), "%dx%d", &args.width, &args.height) != 2 || args.width < 64 || args.height < 64) {
                std::print(stderr, "--size wants WIDTHxHEIGHT, not '{}'\n", v);
                return 2;
            }
        }
        else if (arg == "--cursor-at") args.cursor_at = value("--cursor-at");
        else if (arg == "--window-shots") args.window_shots = value("--window-shots");
        else if (arg == "--screens") args.screens = value("--screens");
        else if (arg == "--pacing-trace") args.pacing_trace = value("--pacing-trace");
        else if (arg == "--press-keys") args.press_keys = value("--press-keys");
        else if (arg == "--screenshot-at") args.screenshot_at = value("--screenshot-at");
        else if (arg == "--screenshot-singles") args.screenshot_singles = true;
        else if (arg == "--shot-dir") args.shot_dir = value("--shot-dir");
        else if (arg == "--save-file") args.save_file = value("--save-file");
        else if (arg == "--rtc") args.rtc = value("--rtc");
        else if (arg == "--settings") args.settings_file = value("--settings");
        else if (arg == "--no-save-settings") args.no_save_settings = true;
        else if (arg == "--hidden") args.hidden = true;
        else if (arg == "--overlay-page") args.overlay_page = std::atoi(value("--overlay-page").c_str());
        else if (arg == "--overlay-hold") args.overlay_hold_ms = std::atoi(value("--overlay-hold").c_str());
        else if (arg == "--scale") {
            args.scale = std::atoi(value("--scale").c_str());
            if (args.scale < 1 || args.scale > 4) {
                std::print(stderr, "--scale wants 1 to 4\n");
                return 2;
            }
        }
        else if (arg == "--no-audio") args.no_audio = true;
        else if (arg == "--no-mic") args.no_mic = true;
        else if (arg == "--mic-diagnostic") args.mic_diagnostic = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[++i] : "data/user/mic-diagnostic.json";
        else if (arg == "--vk-validation") args.vk_validation = true;
        else if (arg == "--touch-trace") args.touch_trace = value("--touch-trace");
        else if (arg == "--touch-trace-frames") args.touch_trace_frames = value("--touch-trace-frames");
        else {
            std::print(stderr, "unknown option {}\n{}", arg, kUsage);
            return 2;
        }
    }
    InstallPaths paths{fs::path(std::string(kGameFolder)), {}, "data/local", "knowledge"};
    try {
#ifdef NDOGS_PLAYER
        tables_install(setup::load_module(executable_folder()));   // the setup build: the translated game is the module the installer compiled (setup/module.h)
#endif
        return play_main(paths, args);
    } catch (const Failure& f) {
        std::println(stderr, "error: {}", f.what());
#ifdef _WIN32
        if (!args.hidden && args.script.empty() && args.inject.empty()) MessageBoxW(nullptr, utf8_path(std::string("The game could not start.\n\n") + f.what()).wstring().c_str(), L"Nintendogs", MB_OK | MB_ICONERROR);
#endif
        return 3;
    } catch (const std::exception& e) {
        std::println(stderr, "internal error: {}", e.what());
        return 3;
    }
}
