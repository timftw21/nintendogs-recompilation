#include "system/host.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#else
#include <cerrno>
#include <cstdio>
#include <unistd.h>
#include <sys/resource.h>
#endif

namespace ndogs {

namespace fs = std::filesystem;

#ifdef _WIN32

u64 host_private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof c;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c)) return 0;
    return c.PrivateUsage;
}

u64 host_peak_bytes() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof c;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c)) return 0;
    return c.PeakPagefileUsage;  // the peak of the commit charge, which is private bytes
}

fs::path program_path() {
    std::wstring name(32768, L'\0');
    name.resize(GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size())));
    return name;
}

u32 start_program_again(const fs::path& folder, bool without_console) {
    // The program by its path, not by the command line's first word: that can be a name relative to a folder this process has left.
    const fs::path program = program_path();
    std::wstring command = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, without_console ? DETACHED_PROCESS : 0, nullptr, folder.empty() ? nullptr : folder.c_str(), &si, &pi)) return GetLastError();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

#else

u64 host_private_bytes() {
    long pages = 0, resident = 0;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return static_cast<u64>(resident) * static_cast<u64>(sysconf(_SC_PAGESIZE));
}

u64 host_peak_bytes() {
    rusage usage{};
    return getrusage(RUSAGE_SELF, &usage) == 0 ? static_cast<u64>(usage.ru_maxrss) * 1024 : host_private_bytes();
}

fs::path program_path() { return fs::read_symlink("/proc/self/exe"); }

u32 start_program_again(const fs::path&, bool) { return ENOSYS; }   // a restart is for the player to do there

#endif

fs::path install_root(const fs::path& program_folder, const fs::path& started_in) {
    std::error_code ec;
    fs::path at = program_folder;
    for (int i = 0; i < 6 && !at.empty(); ++i, at = at.parent_path())
        if (fs::is_directory(at / "knowledge", ec)) return at;
    return started_in;
}

}  // namespace ndogs
