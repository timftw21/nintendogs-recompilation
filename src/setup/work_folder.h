#pragma once
// Kennel Setup's temporary folders: the launcher's (the unpacked setup, in the temporary folder) and the installer's (beside the place chosen for the game). Each is named after the process
// that made it, so that a later run can tell the folder of a Setup that was killed from one in use, and remove it. Windows and the C++ library only: the launcher has no other project code.

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace ndogs::setup {

inline constexpr const wchar_t* kUnpackPrefix = L"KennelSetup-";     // launcher.cpp, in the temporary folder
inline constexpr const wchar_t* kStagingPrefix = L".kennel-setup-";  // install.cpp, in the folder the player chose

// Makes "<prefix><process id>-<tick count>" in `parent`; an empty path when Windows refuses.
inline std::filesystem::path make_work_folder(const std::filesystem::path& parent, const std::wstring& prefix) {
    const std::wstring name = prefix + std::to_wstring(GetCurrentProcessId()) + L"-";
    ULONGLONG tick = GetTickCount64();
    for (const ULONGLONG last = tick + 1000; tick < last; ++tick) {   // the next number when this process has just made one
        std::filesystem::path folder = parent / (name + std::to_wstring(tick));
        if (CreateDirectoryW(folder.c_str(), nullptr)) return folder;
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    return {};
}

// The process id in a name that is exactly "<prefix><process id>-<tick count>"; 0 for every other name.
inline DWORD work_folder_owner(const std::wstring& name, const std::wstring& prefix) {
    if (name.compare(0, prefix.size(), prefix) != 0) return 0;
    const size_t dash = name.find(L'-', prefix.size());
    if (dash == std::wstring::npos || dash == prefix.size() || dash - prefix.size() > 10 || dash + 1 == name.size() || name.size() - dash - 1 > 20) return 0;
    unsigned long long process = 0;
    for (size_t i = prefix.size(); i < name.size(); ++i) {
        if (i == dash) continue;
        if (name[i] < L'0' || name[i] > L'9') return 0;
        if (i < dash) process = process * 10 + static_cast<unsigned>(name[i] - L'0');
    }
    return process <= 0xFFFFFFFFull ? static_cast<DWORD>(process) : 0;
}

inline bool process_is_running(DWORD process) {
    const HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, process);
    if (!handle) return GetLastError() != ERROR_INVALID_PARAMETER;   // no such process; any other refusal means that there is one
    const bool running = WaitForSingleObject(handle, 0) != WAIT_OBJECT_0;
    CloseHandle(handle);
    return running;
}

// Removes the folders of that pattern in `parent` whose process has ended. A link or junction of such a name is left alone (and remove_all removes those inside a folder without following them).
// The rename comes first because Windows refuses it while anything in the folder is open: the installer keeps working in the unpacked setup when only the launcher was killed.
inline void remove_abandoned_folders(const std::filesystem::path& parent, const std::wstring& prefix) noexcept {
    try {
        std::vector<std::filesystem::path> abandoned;
        WIN32_FIND_DATAW entry;
        const HANDLE find = FindFirstFileW((parent / (prefix + L"*")).c_str(), &entry);
        if (find == INVALID_HANDLE_VALUE) return;
        do {
            const DWORD owner = work_folder_owner(entry.cFileName, prefix);
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && owner && !process_is_running(owner))
                abandoned.push_back(parent / entry.cFileName);
        } while (FindNextFileW(find, &entry));
        FindClose(find);
        for (const std::filesystem::path& folder : abandoned) {
            const std::filesystem::path claimed = make_work_folder(parent, prefix);   // a free name of this process: the next run finishes a removal that is interrupted
            if (claimed.empty() || !RemoveDirectoryW(claimed.c_str()) || !MoveFileW(folder.c_str(), claimed.c_str())) continue;
            std::error_code ignored;
            std::filesystem::remove_all(claimed, ignored);
        }
    } catch (...) {   // tidying up is not worth a failed installation
    }
}

}  // namespace ndogs::setup
