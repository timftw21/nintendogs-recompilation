// The installer's steps against a scratch folder (setup/install.h, setup/work_folder.h): what a player's file names, a virus scanner and a killed Setup do to them.

#include "common/selftest.h"

#ifdef _WIN32

#include <windows.h>

#include "setup/install.h"
#include "setup/work_folder.h"

namespace ndogs {

using namespace setup;

namespace {

// Holds a file or folder open as a scanner does: every kind of sharing allowed.
struct Held {
    HANDLE handle;
    explicit Held(const fs::path& path)
        : handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)) {}
    ~Held() { release(); }
    void release() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
};

}  // namespace

void setup_selftests(const CheckFn& check) {
    check("setup: the installed ROM's name ends in .nds, as the game looks for it", installed_rom_name(L"D:\\a\\game.bin") == L"game.nds" && installed_rom_name(L"game") == L"game.nds" &&
                                                                                      installed_rom_name(L"a.b.srl") == L"a.b.nds" && installed_rom_name(L"Game.NDS") == L"Game.NDS" && installed_rom_name(L".nds") == L".nds.nds");
    check("setup: a relative path is the caller's, a full one stays", resolve_argument(L"C:\\caller", L"Game") == L"C:\\caller\\Game" && resolve_argument(L"C:\\caller", L"..\\Game") == L"C:\\Game" &&
                                                                        resolve_argument(L"C:\\caller", L"D:\\Games\\Game") == L"D:\\Games\\Game");
    check("setup: a backslash at the end of a folder does not make it its own parent", resolve_argument(L"C:\\caller", L"D:\\Games\\Game\\") == L"D:\\Games\\Game" && resolve_argument(L"C:\\caller", L"Game/") == L"C:\\caller\\Game");
    {
        auto parse = [](std::vector<std::string> words) {
            std::vector<char*> arguments;
            for (std::string& w : words) arguments.push_back(w.data());
            return parse_install_arguments(arguments);
        };
        auto refused = [&](std::vector<std::string> words) {
            try {
                parse(std::move(words));
            } catch (const UsageError&) {
                return true;
            }
            return false;
        };
        const InstallArguments dropped = parse({"C:\\a b\\game.nds"}), both = parse({"--rom", "a.nds", "--to", "b"});
        check("setup: a file dropped on the program is the ROM", dropped.rom == L"C:\\a b\\game.nds" && dropped.destination.empty() && both.rom == L"a.nds" && both.destination == L"b");
        check("setup: other arguments are usage errors", refused({"--rom"}) && refused({"--quiet"}) && refused({"a.nds", "b.nds"}) && refused({"--rom", "a.nds", "b.nds"}));
    }

    const fs::path scratch = make_work_folder(fs::temp_directory_path(), L"ndogs-selftest-");
    if (scratch.empty()) return check("setup: a scratch folder", false);
    try {
        // The last rename.
        std::atomic<bool> cancel{false};
        const fs::path made = scratch / "made", game = scratch / "Game";
        fs::create_directory(made);
        write_text(made / "a.exe", "x");
        {
            Held scanner(made / "a.exe");
            const u32 refused = publish_folder(made, game, 0, cancel);
            check("setup: a folder with an open file cannot be renamed, and stays whole", refused == ERROR_ACCESS_DENIED && fs::exists(made / "a.exe") && !fs::exists(game));
            std::thread later([&] {
                Sleep(300);
                scanner.release();
            });
            const u32 published = publish_folder(made, game, 10'000, cancel);
            later.join();
            check("setup: the rename waits for a scanner to let go", published == 0 && fs::exists(game / "a.exe") && !fs::exists(made));
        }
        fs::create_directory(made);
        const u64 start = GetTickCount64();
        check("setup: a folder that exists is refused at once", publish_folder(made, game, 10'000, cancel) == ERROR_ALREADY_EXISTS && GetTickCount64() - start < 5'000 && fs::exists(game / "a.exe"));
        cancel.store(true);
        check("setup: a cancel stops the rename", publish_folder(made, scratch / "Other", 10'000, cancel) == ERROR_CANCELLED && !fs::exists(scratch / "Other"));

        // Folders of a Setup that was killed. No process has the number 4294967292.
        const std::wstring prefix = kStagingPrefix, dead = prefix + L"4294967292-";
        const fs::path stale = scratch / (dead + L"1"), used = scratch / (dead + L"2"), other = scratch / (dead + L"3x"), link = scratch / (dead + L"4");
        for (const fs::path& folder : {stale, used, other}) fs::create_directories(folder / "generated");
        write_text(stale / "generated" / "a.cpp", "x");
        write_text(scratch / (dead + L"5"), "a file");
        std::error_code no_links;
        fs::create_directory_symlink(game, link, no_links);   // allowed only to administrators and in developer mode
        const fs::path own = make_work_folder(scratch, prefix), second = make_work_folder(scratch, prefix);
        {
            Held installer(used / "generated");
            remove_abandoned_folders(scratch, prefix);
        }
        check("setup: two work folders of one process differ", !own.empty() && !second.empty() && own != second && work_folder_owner(own.filename().native(), prefix) == GetCurrentProcessId());
        check("setup: a killed Setup's folder is removed", !fs::exists(stale));
        check("setup: folders in use, of a running process or of another name are left alone", fs::exists(used) && fs::exists(own) && fs::exists(second) && fs::exists(other) && fs::exists(scratch / (dead + L"5")));
        if (!no_links) check("setup: a link is not followed or removed", fs::is_symlink(link) && fs::exists(game / "a.exe"));
        size_t left = 0;
        for (const auto& entry : fs::directory_iterator(scratch)) left += work_folder_owner(entry.path().filename().native(), prefix) != 0;
        check("setup: removing them leaves no folder of its own behind", left == 4 + (no_links ? 0u : 1u));

        // An error with a path outside the old code page.
        std::string text;
        try {
            fs::copy_file(scratch / L"Pok\u00e9mon \u72ac.nds", scratch / "x.nds");
        } catch (const fs::filesystem_error& e) {
            text = file_error_text(e);
        }
        bool valid = !text.empty();
        for (size_t at = 0; at < text.size() && valid;) {
            const size_t n = utf8_scalar_size(std::string_view(text).substr(at));
            valid = n != 0;
            at += n;
        }
        check("setup: a file error names its path in UTF-8", valid && text.contains("Pok\xC3\xA9mon \xE7\x8A\xAC.nds"));
    } catch (const std::exception& e) {
        check(std::format("setup: the scratch folder works ({})", e.what()), false);
    }
    std::error_code ignored;
    fs::remove_all(scratch, ignored);
}

}  // namespace ndogs

#else

namespace ndogs {
void setup_selftests(const CheckFn&) {}
}  // namespace ndogs

#endif
