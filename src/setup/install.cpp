// The installer's work (setup/install.h): check, copy, unpack, translate, compile, finish.

#include "setup/install.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <print>
#include <vector>

#include "common/json.h"
#include "common/json_read.h"
#include "install/install.h"
#include "install/supported.h"
#include "recompiler/recompile.h"
#include "setup/module.h"
#include "setup/work_folder.h"

namespace ndogs::setup {

const char* const kStepTitles[kSteps] = {"Checking your game", "Copying your game", "Unpacking it", "Translating the game", "Compiling the game", "Finishing"};

fs::path default_install_parent() {
    const fs::path local = environment_path("LOCALAPPDATA");
    return local.empty() ? fs::path() : local / "Programs";
}

namespace {

// A folder the installation is assembled in, beside the destination (so that the last step is one rename on the same drive). Removed unless published.
struct Staging {
    fs::path path;
    explicit Staging(const fs::path& parent) : path(make_work_folder(parent, kStagingPrefix)) {
        if (path.empty()) fail("Setup cannot write to {}. Choose another place to install.", display(parent));
    }
    ~Staging() {
        std::error_code ignored;
        if (!path.empty()) fs::remove_all(path, ignored);
    }
};

std::wstring quoted(const fs::path& p) { return L"\"" + p.native() + L"\""; }

// One compiler or linker process: no window, its output in a log file of its own (a pipe could stall it while another job is waited on). Killed if the
// installation stops first.
struct Job {
    HANDLE process = nullptr;
    fs::path log;

    Job() = default;
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    ~Job() {
        if (!process) return;
        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process, ERROR_CANCELLED);
            WaitForSingleObject(process, INFINITE);
        }
        CloseHandle(process);
    }

    void start(const fs::path& exe, const fs::path& directory, const std::wstring& arguments, const fs::path& output) {
        log = output;
        std::wstring command = quoted(exe) + L" " + arguments;
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        HANDLE file = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail("Setup cannot write its working files in {}.", display(directory));
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = nullptr;
        si.hStdOutput = si.hStdError = file;
        PROCESS_INFORMATION pi{};
        const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, directory.c_str(), &si, &pi);
        const DWORD error = GetLastError();
        CloseHandle(file);
        if (!started) fail("Windows could not start {} (error {}).", display(exe.filename()), error);
        CloseHandle(pi.hThread);
        process = pi.hProcess;
    }

    // True once it has ended; fails with the first error line of its log when it did not succeed.
    bool done() {
        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) return false;
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        if (code != 0) {
            std::string detail;
            const std::vector<u8> bytes = read_file(log, 1 << 20);
            const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            for (size_t at = 0; at < text.size();) {
                size_t end = text.find('\n', at);
                if (end == std::string_view::npos) end = text.size();
                const std::string_view line = text.substr(at, end - at);
                if (line.find("error") != std::string_view::npos) {
                    detail = std::string(line.substr(0, 320));
                    break;
                }
                at = end + 1;
            }
            fail("The compiler stopped (code {}). {}", code, detail);
        }
        return true;
    }
};

// The SHA-256 of the translated code that knowledge/recompile_summary.json records: the translation of the supported ROM is the same on every PC.
std::string generated_sha(const fs::path& summary) {
    const std::vector<u8> bytes = read_file(summary, 16 << 20);
    const JsonValue j = parse_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    const JsonValue* generated = j.find("generated");
    return generated ? generated->str("sha256") : std::string();
}

// The translated code and the module's entry, compiled with the bundled clang-cl and Clang's freestanding headers alone (no SDK, no C++ library, no
// default libraries: setup/module.h), three at a time, then linked against nintendogs.exe's import library.
void compile(const fs::path& bundle, const fs::path& dir, const std::atomic<bool>& cancel, std::atomic<double>& progress) {
    const std::wstring flags =
        L"/nologo /c /std:c++latest /X /I" + quoted(bundle / "include") + L" /I" + quoted(bundle / "src") +
        L" /DNDOGS_MODULE=1 /Zl /GS- /GR- /EHs-c- /O2 /Zc:threadSafeInit- --no-default-config /clang:-ffreestanding /clang:-march=x86-64-v3 /clang:-fwrapv"
        L" /clang:-fno-strict-aliasing /clang:-fno-math-errno /clang:-ffp-contract=off /clang:-funwind-tables /clang:-fno-caret-diagnostics"
        L" -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label ";
    std::vector<fs::path> sources;
    for (const auto& entry : fs::directory_iterator(dir))
        if (entry.is_regular_file() && entry.path().extension() == ".cpp") sources.push_back(entry.path());
    std::sort(sources.begin(), sources.end());
    if (sources.size() < 2) fail("The translation produced no game code.");
    sources.push_back(bundle / "src" / "setup" / "module_entry.cpp");
    std::wstring objects;
    Job jobs[3];   // AGENTS.md: three compile workers at most
    size_t next = 0, completed = 0;
    while (completed < sources.size()) {
        if (cancel.load()) fail("Installation cancelled.");
        for (Job& job : jobs) {
            if (job.process && job.done()) {
                ++completed;
                progress.store(static_cast<double>(completed) / static_cast<double>(sources.size() + 1));
            }
            if (job.process || next == sources.size()) continue;
            const fs::path& source = sources[next++];
            const fs::path object = source.stem().native() + L".obj";
            job.start(bundle / "clang-cl.exe", dir, flags + L"/Fo" + quoted(object) + L" " + quoted(source), dir / (source.stem().native() + L".log"));
            objects += quoted(object) + L"\n";
        }
        Sleep(20);
    }
    // The objects go in a response file: the command line has a length limit.
    const std::string list = display(fs::path(objects));
    write_text(dir / "objects.rsp", list);
    jobs[0].start(bundle / "lld-link.exe", dir,
                  L"/nologo /dll /noentry /nodefaultlib /machine:x64 /opt:ref /opt:noicf /threads:3 /out:" + fs::path(kModuleFileName).native() + L" @objects.rsp " +
                      quoted(bundle / "nintendogs.lib"),
                  dir / "link.log");
    while (!jobs[0].done()) {
        if (cancel.load()) fail("Installation cancelled.");
        Sleep(20);
    }
    progress.store(1.0);
}

// Loads the finished module once, as the game will (setup/module.h), and lets it go again so that its folder can be renamed.
void check_module(const fs::path& directory) {
    HMODULE dll = LoadLibraryExW((directory / kModuleFileName).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) fail("The compiled game does not load (Windows error {}).", GetLastError());
    const auto entry = reinterpret_cast<ModuleEntry>(GetProcAddress(dll, kModuleEntryName));
    Module module{};
    if (entry) entry(&module);
    const bool ok = module.tables && module.abi == kModuleAbi && module.shape == kModuleShape && module.tables->arm9.count && module.tables->arm7.count;
    FreeLibrary(dll);
    if (!ok) fail("The compiled game is incomplete.");
}

// Setup never touches a folder that exists: an earlier installation there holds the player's save.
[[noreturn]] void fail_existing(const fs::path& destination) {
    fail("{} already exists, and Setup leaves existing folders alone. Choose another place. To update or reinstall the game there, first copy its data\\user folder (your save and settings) "
         "somewhere safe and remove the old folder; then install, and copy data\\user back.", display(destination));
}

constexpr u32 kPublishPatienceMs = 10'000;   // a virus scanner has looked at the new files by then

}  // namespace

Installer::Installer(fs::path bundle) : bundle_(std::move(bundle)) {
    for (auto& s : steps_) s.store(StepState::pending);
}

Installer::~Installer() {
    cancel_.store(true);
    if (thread_.joinable()) thread_.join();
}

std::string Installer::problem() const {
    std::lock_guard guard(lock_);
    return problem_;
}

void Installer::start(const fs::path& rom, const fs::path& destination) {
    if (working_.load()) return;
    if (thread_.joinable()) thread_.join();
    for (auto& s : steps_) s.store(StepState::pending);
    progress_.store(0);
    finished_.store(false), succeeded_.store(false), cancel_.store(false);
    {
        std::lock_guard guard(lock_);
        problem_.clear();
    }
    destination_ = destination;
    working_.store(true);
    thread_ = std::thread([this, rom] { run(rom); });
}

void Installer::run(fs::path rom) {
    int step = 0;
    const auto next = [&](double progress) {
        if (cancel_.load()) fail("Installation cancelled.");
        set_step(step++, StepState::done);
        progress_.store(progress);
        set_step(step, StepState::running);
    };
    try {
        set_step(step, StepState::running);
        progress_.store(-1);
        // 1. Checking: the bundle, the place, the ROM.
        for (const char* name : {"clang-cl.exe", "lld-link.exe", "nintendogs.lib", "SDL3.dll", "include", "src", "knowledge"})
            if (!fs::exists(bundle_ / name)) fail("Setup's own files are missing. Open KennelSetup.exe to install the game.");
        if (destination_.empty() || !destination_.has_parent_path()) fail("Choose a folder to install the game in.");
        std::error_code ec;
        if (fs::exists(destination_, ec)) fail_existing(destination_);
        const fs::path parent = destination_.parent_path();
        fs::create_directories(parent, ec);
        if (ec) fail("Setup cannot create {}. Choose another place to install.", display(parent));
        remove_abandoned_folders(parent, kStagingPrefix);
        constexpr u64 kNeeded = 900ull << 20;   // the unpacked game, the translation and its objects while compiling; about 120 MB stay
        if (fs::space(parent, ec).available < kNeeded) fail("Choose a drive with at least 900 MB free.");
        if (!fs::is_regular_file(rom, ec)) fail("Choose your Nintendogs: Best Friends ROM (.nds).");
        try {
            verify_rom(InstallPaths{{}, rom, {}, {}});
        } catch (const Failure& f) {
            fail("This file is not a copy of {} that Setup can use.\n{}", kGameName, f.what());
        }
        const std::string expected = generated_sha(bundle_ / "knowledge" / "recompile_summary.json");

        // 2. Copying: the ROM where the game looks for it (it checks the ROM at every start), and the facts it runs on. `stage` becomes the installed game; `work` holds the unpacked files and the
        // translation, which are never published themselves, so that a file of them that cannot be removed yet does not stop the installation.
        next(-1);
        Staging stage(parent), work(parent);
        const fs::path game = stage.path / std::string(kGameFolder);
        fs::create_directories(game);
        const fs::path installed_rom = game / installed_rom_name(rom);
        fs::copy_file(rom, installed_rom);
        fs::copy(bundle_ / "knowledge", stage.path / "knowledge", fs::copy_options::recursive);
        const InstallPaths paths{game, installed_rom, work.path, stage.path / "knowledge"};

        // 3. Unpacking.
        next(-1);
        {
            JsonWriter report;
            report.begin_object();
            if (command_extract(paths, report) != 0) fail("Setup could not unpack your game.");
            report.end_object();
        }

        // 4. Translating: the same C++ on every PC, which the summary's hash proves.
        next(-1);
        {
            JsonWriter report;
            report.begin_object();
            RecompileOptions options;
            options.stage = "generate";
            if (command_recompile(paths, options, report) != 0) fail("Setup could not translate your game.");
            report.end_object();
        }
        if (const std::string got = generated_sha(paths.knowledge / "recompile_summary.json"); expected.empty() || got != expected)
            fail("The translation differs from the one this Setup was made for (SHA-256 {}, expected {}). Please report this.", got, expected);

        // 5. Compiling.
        next(0);
        const fs::path generated = paths.local / "generated";
        compile(bundle_, generated, cancel_, progress_);

        // 6. Finishing: the unpacked files where the game reads them, the game beside its module, and the licenses; then one rename.
        next(-1);
        const fs::path local = stage.path / "data" / "local";
        fs::create_directories(local);
        for (const char* name : {"rom", "files"}) fs::copy(work.path / name, local / name, fs::copy_options::recursive);
        fs::copy_file(generated / kModuleFileName, stage.path / kModuleFileName);
        for (const char* name : {"nintendogs.exe", "SDL3.dll"}) fs::copy_file(bundle_ / name, stage.path / name);
        if (fs::exists(bundle_ / "licenses")) fs::copy(bundle_ / "licenses", stage.path / "licenses", fs::copy_options::recursive);
        check_module(stage.path);
        switch (const u32 error = publish_folder(stage.path, destination_, kPublishPatienceMs, cancel_)) {
            case 0: break;
            case ERROR_CANCELLED: fail("Installation cancelled.");
            case ERROR_ACCESS_DENIED:
            case ERROR_SHARING_VIOLATION:
                fail("Another program, perhaps a virus scanner, kept the new files in use, so Setup could not finish {} (error {}). Nothing was installed. Try again in a moment.", display(destination_), error);
            case ERROR_ALREADY_EXISTS: fail_existing(destination_);
            default: fail("Windows could not create {} (error {}). Choose another place to install.", display(destination_), error);
        }
        stage.path.clear();
        set_step(step, StepState::done);
        progress_.store(1);
        succeeded_.store(true);
    } catch (const fs::filesystem_error& e) {
        set_step(step, StepState::failed);
        std::lock_guard guard(lock_);
        problem_ = file_error_text(e);
    } catch (const std::exception& e) {
        set_step(step, StepState::failed);
        std::lock_guard guard(lock_);
        problem_ = e.what();
    }
    finished_.store(true);
    working_.store(false);
}

int install_main(const fs::path& bundle, int argc, char** argv, int first) {
    fs::path rom, destination;
    try {
        const InstallArguments arguments = parse_install_arguments(std::span(argv + first, static_cast<size_t>(argc - first)));
        // KennelSetup.exe runs this in its unpacked files, which it deletes afterwards: a relative path means the folder the player started it in, which it names here.
        fs::path from = environment_path("KENNEL_SETUP_FROM");
        if (from.empty()) from = fs::current_path();
        if (!arguments.rom.empty()) rom = resolve_argument(from, arguments.rom);
        if (!arguments.destination.empty()) destination = resolve_argument(from, arguments.destination);
    } catch (const UsageError& e) {
        std::println(stderr, "{}", e.what());
        // Started by KennelSetup.exe there is no console, and the player must see why no window opens (another kind of file dropped on its icon, for example).
        if (!GetConsoleWindow()) MessageBoxW(nullptr, utf8_path(e.what()).c_str(), L"Kennel Setup", MB_OK | MB_ICONERROR);
        return 2;
    } catch (const fs::filesystem_error& e) {
        throw Failure(file_error_text(e));
    }
    // Tools must not take a developer's compiler or linker options from the environment.
    for (const wchar_t* name : {L"CL", L"_CL_", L"LINK", L"_LINK_", L"CCC_OVERRIDE_OPTIONS", L"CLANG_CONFIG_FILE_SYSTEM_DIR", L"CLANG_CONFIG_FILE_USER_DIR", L"INCLUDE", L"LIB",
                                L"LIBPATH"})
        SetEnvironmentVariableW(name, nullptr);
    if (rom.empty() || destination.empty()) return run_installer_window(bundle, rom);

    // Headless.
    Installer installer(bundle);
    const auto start = std::chrono::steady_clock::now();
    installer.start(rom, destination);
    int shown = -1;
    while (!installer.finished()) {
        for (int i = 0; i < kSteps; ++i)
            if (installer.step(i) == StepState::running && i != shown) {
                std::println(stderr, "[{}/{}] {} ({:.0f} s)", i + 1, kSteps, kStepTitles[i], std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                shown = i;
            }
        Sleep(100);
    }
    if (!installer.succeeded()) {
        std::println(stderr, "install failed: {}", installer.problem());
        return 1;
    }
    std::println(stderr, "installed in {} ({:.0f} s)", display(installer.destination()), std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return 0;
}

}  // namespace ndogs::setup
