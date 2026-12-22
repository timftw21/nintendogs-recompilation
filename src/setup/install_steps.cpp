// The installer's steps that touch only paths, names and folders (setup/install.h). They are in the core so that `selftest` runs them (setup/setup_selftest.cpp): the rest of the installer is only
// in the setup build.

#ifdef _WIN32

#include "setup/install.h"

#include <windows.h>

namespace ndogs::setup {

InstallArguments parse_install_arguments(std::span<char* const> arguments) {
    InstallArguments out;
    for (size_t i = 0; i < arguments.size(); ++i) {
        const std::string_view arg = arguments[i];
        if ((arg == "--rom" || arg == "--to") && i + 1 < arguments.size()) (arg == "--rom" ? out.rom : out.destination) = utf8_path(arguments[++i]);
        else if (!arg.empty() && !arg.starts_with("-") && out.rom.empty()) out.rom = utf8_path(arg);   // a ROM dropped on KennelSetup.exe's icon
        else fail_usage("Kennel Setup takes one ROM (a .nds file), or --rom FILE and --to FOLDER, not {}", arg);
    }
    return out;
}

fs::path resolve_argument(const fs::path& from, const fs::path& path) {
    const fs::path whole = fs::absolute(from / path).lexically_normal();
    return whole.has_filename() ? whole : whole.parent_path();   // "Game\" is Game: its parent is the folder around it, not itself
}

fs::path installed_rom_name(const fs::path& rom) {
    if (lower(display(rom.extension())) == ".nds") return rom.filename();
    return fs::path(rom.stem()).concat(".nds");
}

u32 publish_folder(const fs::path& folder, const fs::path& destination, u32 patience_ms, const std::atomic<bool>& cancel) {
    for (const u64 end = GetTickCount64() + patience_ms;; Sleep(100)) {
        if (cancel.load()) return ERROR_CANCELLED;
        if (MoveFileW(folder.c_str(), destination.c_str())) return 0;
        const DWORD error = GetLastError();
        if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) || GetTickCount64() >= end) return error;
    }
}

std::string file_error_text(const fs::filesystem_error& error) {
    // Not what(): it holds the paths in the system's old code page, and everything here shows UTF-8.
    wchar_t buffer[512];
    DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(error.code().value()), 0, buffer, 512, nullptr);
    while (length && (buffer[length - 1] == L'\n' || buffer[length - 1] == L'\r' || buffer[length - 1] == L' ')) --length;
    std::string text = std::format("Windows could not finish a file operation: {} (error {})", length ? display(fs::path(std::wstring(buffer, length))) : std::string("unknown"), error.code().value());
    if (!error.path1().empty()) text += "\n" + display(error.path1());
    if (!error.path2().empty()) text += "\n" + display(error.path2());
    return text;
}

}  // namespace ndogs::setup

#endif
