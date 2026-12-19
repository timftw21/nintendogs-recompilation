#pragma once
// The installer (DESIGN.txt section 9): KennelSetup.exe unpacks its files to a temporary folder (the bundle: this nintendogs.exe, its import library,
// SDL3.dll, clang-cl and lld-link with Clang's freestanding headers, the headers the translated code includes, knowledge/ and the licenses) and runs
// `nintendogs.exe --install` there. The installer checks the player's ROM, unpacks it, translates it, compiles the translation into the game module
// (nintendogs-guest.dll, setup/module.h) with the bundled compiler, and moves the finished folder into place in one rename. Nothing is downloaded and no
// developer tools are needed. The ROM is the player's own and is never modified.

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "common/file.h"

namespace ndogs::setup {

// The folder the game is installed into (inside the parent the player chooses) and the default parent, %LOCALAPPDATA%\Programs.
inline constexpr const char* kInstallFolder = "Nintendogs Recompilation";
fs::path default_install_parent();

inline constexpr int kSteps = 6;
extern const char* const kStepTitles[kSteps];
enum class StepState : u8 { pending, running, done, failed };

class Installer {
public:
    explicit Installer(fs::path bundle);
    ~Installer();
    Installer(const Installer&) = delete;
    Installer& operator=(const Installer&) = delete;

    // Installs `rom` into `destination`, a folder that must not exist yet, on a thread of its own. Only after the last one finished.
    void start(const fs::path& rom, const fs::path& destination);
    // Stops at the next step, or at once while compiling; the half-made folder is removed.
    void cancel() { cancel_.store(true); }

    bool working() const { return working_.load(); }
    bool finished() const { return finished_.load(); }
    bool succeeded() const { return succeeded_.load(); }
    StepState step(int i) const { return steps_[i].load(); }
    double progress() const { return progress_.load(); }   // of the running step, 0..1; negative when unknown
    std::string problem() const;                          // why it failed, in plain words
    fs::path destination() const { return destination_; }

private:
    void run(fs::path rom);
    void set_step(int i, StepState state) { steps_[i].store(state); }

    fs::path bundle_, destination_;
    std::thread thread_;
    std::atomic<StepState> steps_[kSteps];
    std::atomic<double> progress_{0};
    std::atomic<bool> working_{false}, finished_{false}, succeeded_{false}, cancel_{false};
    mutable std::mutex lock_;
    std::string problem_;
};

// nintendogs.exe --install [--rom FILE] [--to FOLDER]: the window (installer_window.cpp), or, given both, a headless install that prints its steps and
// exits 0 when the game is installed (for tests). `bundle` is the folder of the running nintendogs.exe.
int install_main(const fs::path& bundle, int argc, char** argv, int first);
int run_installer_window(const fs::path& bundle, const fs::path& rom);

}  // namespace ndogs::setup
