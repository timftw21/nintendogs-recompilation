// KennelSetup.exe (DESIGN.txt section 9, setup/install.h): the one file players download. It holds the installer's files as a cabinet (src/setup/package.cmake):
// it unpacks them to a fresh temporary folder, runs `nintendogs.exe --install` there with its own arguments, waits, and removes the folder. No game code, no
// SDL and no C++ runtime DLL are needed before the cabinet is unpacked. A folder that a killed Setup left there is removed first.
#include <windows.h>
#include <setupapi.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "setup/work_folder.h"

namespace fs = std::filesystem;

namespace {

constexpr const wchar_t* kTitle = L"Kennel Setup";

struct Workspace {
    fs::path path;
    Workspace() {
        const fs::path temporary = fs::temp_directory_path();
        ndogs::setup::remove_abandoned_folders(temporary, ndogs::setup::kUnpackPrefix);
        path = ndogs::setup::make_work_folder(temporary, ndogs::setup::kUnpackPrefix);
        if (path.empty()) throw std::runtime_error("Setup could not create its temporary folder.");
    }
    ~Workspace() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// A small window that says Setup is getting ready while the cabinet unpacks (a few seconds).
struct Splash {
    HWND window = nullptr;
    explicit Splash(HINSTANCE instance) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND w, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
            if (m == WM_PAINT) {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(w, &ps);
                RECT r;
                GetClientRect(w, &r);
                HBRUSH cream = CreateSolidBrush(RGB(0xfb, 0xf8, 0xf0));
                FillRect(dc, &r, cream);
                DeleteObject(cream);
                const UINT dpi = GetDpiForWindow(w);
                HFONT font = CreateFontW(-MulDiv(12, static_cast<int>(dpi), 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
                HGDIOBJ old = SelectObject(dc, font);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(0x49, 0x38, 0x20));
                DrawTextW(dc, L"Kennel Setup is getting ready\x2026", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(dc, old);
                DeleteObject(font);
                EndPaint(w, &ps);
                return 0;
            }
            return DefWindowProcW(w, m, wp, lp);
        };
        wc.hInstance = instance;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursorW(nullptr, IDC_WAIT);
        wc.lpszClassName = L"KennelSetupSplash";
        RegisterClassW(&wc);
        const UINT dpi = GetDpiForSystem();
        const int w = MulDiv(360, static_cast<int>(dpi), 96), h = MulDiv(96, static_cast<int>(dpi), 96);
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, kTitle, WS_POPUP | WS_BORDER, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                 (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr, instance, nullptr);
        if (window) {
            ShowWindow(window, SW_SHOWNORMAL);
            UpdateWindow(window);
        }
    }
    ~Splash() {
        if (window) DestroyWindow(window);
    }
    static void pump() {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
};

UINT CALLBACK extract(void* context, UINT notification, UINT_PTR param, UINT_PTR) noexcept {
    Splash::pump();
    if (notification == SPFILENOTIFY_FILEEXTRACTED) return reinterpret_cast<FILEPATHS_W*>(param)->Win32Error;
    if (notification == SPFILENOTIFY_NEEDNEWCABINET) return ERROR_INVALID_DATA;
    if (notification != SPFILENOTIFY_FILEINCABINET) return NO_ERROR;
    auto& file = *reinterpret_cast<FILE_IN_CABINET_INFO_W*>(param);
    try {
        // Only plain relative names, inside the workspace.
        const fs::path member(file.NameInCabinet);
        if (member.has_root_path() || member.native().find(L':') != std::wstring::npos) return FILEOP_ABORT;
        for (const auto& part : member)
            if (part == L".." || part == L".") return FILEOP_ABORT;
        const fs::path destination = *static_cast<fs::path*>(context) / member;
        if (destination.native().size() >= MAX_PATH || fs::exists(destination)) return FILEOP_ABORT;
        fs::create_directories(destination.parent_path());
        wcscpy_s(file.FullTargetName, destination.c_str());
        return FILEOP_DOIT;
    } catch (...) {
        return FILEOP_ABORT;
    }
}

int run(HINSTANCE instance, const wchar_t* arguments) {
    // The game is compiled for x86-64-v3 (AVX2, BMI2, FMA): processors from about 2015 on.
#ifndef PF_AVX2_INSTRUCTIONS_AVAILABLE
#define PF_AVX2_INSTRUCTIONS_AVAILABLE 40
#endif
    if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE))
        throw std::runtime_error("This PC's processor cannot run the game: it needs AVX2, which most processors made since 2015 have.");
    Workspace work;
    {
        Splash splash(instance);
        const fs::path cabinet = work.path / "payload.cab";
        HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));   // RT_RCDATA
        const DWORD size = resource ? SizeofResource(instance, resource) : 0;
        const void* data = resource ? LockResource(LoadResource(instance, resource)) : nullptr;
        if (!data || !size) throw std::runtime_error("This copy of KennelSetup.exe is incomplete. Download it again.");
        {
            std::ofstream out(cabinet, std::ios::binary);
            out.write(static_cast<const char*>(data), size);
            if (!out) throw std::runtime_error("Setup could not write its files. Check the free space on your Windows drive (it needs about 1 GB).");
        }
        if (!SetupIterateCabinetW(cabinet.c_str(), 0, extract, &work.path))
            throw std::runtime_error("Setup could not unpack its files. Check the free space on your Windows drive (it needs about 1 GB).");
        std::error_code ignored;
        fs::remove(cabinet, ignored);   // for its space only: it goes with the workspace, and a scanner may still be reading it
    }
    // The compiler must not take a developer's options from the environment.
    for (const wchar_t* name : {L"CL", L"_CL_", L"LINK", L"_LINK_", L"CCC_OVERRIDE_OPTIONS", L"CLANG_CONFIG_FILE_SYSTEM_DIR", L"CLANG_CONFIG_FILE_USER_DIR", L"INCLUDE", L"LIB",
                                L"LIBPATH"})
        SetEnvironmentVariableW(name, nullptr);
    // The installer runs in the workspace, so it is told which folder the relative paths among the arguments start from.
    std::error_code no_folder;
    SetEnvironmentVariableW(L"KENNEL_SETUP_FROM", fs::current_path(no_folder).c_str());
    const fs::path exe = work.path / L"nintendogs.exe";
    std::wstring command = L"\"" + exe.native() + L"\" --install " + arguments;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, work.path.c_str(), &si, &child))
        throw std::runtime_error("Windows could not start Kennel Setup.");
    CloseHandle(child.hThread);
    WaitForSingleObject(child.hProcess, INFINITE);
    DWORD result = 1;
    GetExitCodeProcess(child.hProcess, &result);
    CloseHandle(child.hProcess);
    return static_cast<int>(result);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    try {
        return run(instance, arguments);
    } catch (const std::exception& error) {
        MessageBoxA(nullptr, error.what(), "Kennel Setup", MB_ICONERROR);
        return 3;
    }
}
