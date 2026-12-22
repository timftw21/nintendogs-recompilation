// The installer's window (setup/install.h) in the settings overlay's look (ui/style.h): an SDL3 window that the presenter draws with no screens (frameless)
// and the overlay layer filled with the installer's one page. Choose the ROM, choose where, Install; then Play.

#include "setup/install.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <imgui.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <optional>

#include "graphics/overlay_layer.h"
#include "graphics/png.h"
#include "graphics/present_ring.h"
#include "graphics/presenter.h"
#include "graphics/vk_device.h"
#include "install/supported.h"
#include "ui/style.h"

namespace ndogs::setup {

namespace {

using namespace style;

VkSurfaceKHR make_surface(VkInstance instance, void* user) {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(user), instance, nullptr, &surface)) fail("SDL could not create the window's Vulkan surface: {}", SDL_GetError());
    return surface;
}

// A path on one line: the whole of it when it fits, else its last parts; the whole of it in a tooltip.
void path_box(const char* id, const fs::path& path, const char* empty, float width) {
    std::string text = path.empty() ? empty : display(path);
    const float limit = width - ImGui::GetStyle().FramePadding.x * 2;
    if (!path.empty() && ImGui::CalcTextSize(text.c_str()).x > limit) {
        std::string tail = display(path.filename());
        for (fs::path p = path.parent_path(); !p.empty() && p.has_relative_path(); p = p.parent_path()) {
            const std::string longer = display(p.filename()) + "\\" + tail;
            if (ImGui::CalcTextSize(("...\\" + longer).c_str()).x > limit) break;
            tail = longer;
        }
        text = "...\\" + tail;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(path.empty() ? ImGuiCol_TextDisabled : ImGuiCol_Text));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0, 0.5f));
    ImGui::Button((text + "###" + id).c_str(), ImVec2(width, 0));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    if (!path.empty() && ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s", display(path).c_str());
}

// A step's mark: a paw when done, an orange ring while running, a red cross when it failed, a beige dot while it waits.
void step_mark(StepState state, float size, float time) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 centre(at.x + size * 0.5f, at.y + ImGui::GetTextLineHeight() * 0.5f);
    switch (state) {
        case StepState::done: draw_paw(dl, ImVec2(at.x, centre.y - size * 0.5f), size); break;
        case StepState::running: {
            const float a = time * 5.0f;
            dl->PathArcTo(centre, size * 0.4f, a, a + 4.4f, 24);
            dl->PathStroke(ImGui::GetColorU32(kOrange), 0, size * 0.16f);
            break;
        }
        case StepState::failed: {
            const float r = size * 0.32f;
            dl->AddLine(ImVec2(centre.x - r, centre.y - r), ImVec2(centre.x + r, centre.y + r), ImGui::GetColorU32(kError), size * 0.16f);
            dl->AddLine(ImVec2(centre.x - r, centre.y + r), ImVec2(centre.x + r, centre.y - r), ImGui::GetColorU32(kError), size * 0.16f);
            break;
        }
        case StepState::pending: dl->AddCircleFilled(centre, size * 0.14f, ImGui::GetColorU32(kBeige)); break;
    }
    ImGui::Dummy(ImVec2(size, ImGui::GetTextLineHeight()));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x * 1.5f);
}

struct Ui {
    enum class Pretend { none, idle, working, done, failed };

    explicit Ui(const fs::path& bundle) : installer(bundle) {}

    Installer installer;
    SDL_Window* window = nullptr;
    fs::path rom, parent = default_install_parent();
    std::string notice;
    bool close = false, closing = false, play = false, cleared = false;   // closing: the window was closed while installing
    Pretend pretend = Pretend::none;
    // The file dialogs answer on another thread.
    std::mutex dialog_lock;
    std::optional<fs::path> picked_rom, picked_parent;
    bool dialog_open = false;
    std::string dialog_start;   // the folder a dialog opens in: SDL reads it while the dialog opens

    fs::path destination() const { return parent.empty() ? fs::path() : parent / kInstallFolder; }

    void choose_rom() {
        static const SDL_DialogFileFilter filter{"A Nintendo DS ROM (.nds)", "nds"};
        dialog_open = true;
        SDL_ShowOpenFileDialog(
            [](void* user, const char* const* files, int) {
                Ui& ui = *static_cast<Ui*>(user);
                std::lock_guard guard(ui.dialog_lock);
                if (files && files[0]) ui.picked_rom = utf8_path(files[0]);
                ui.dialog_open = false;
            },
            this, window, &filter, 1, (dialog_start = rom.empty() ? std::string() : display(rom.parent_path())).empty() ? nullptr : dialog_start.c_str(), false);
    }
    void choose_parent() {
        dialog_open = true;
        SDL_ShowOpenFolderDialog(
            [](void* user, const char* const* files, int) {
                Ui& ui = *static_cast<Ui*>(user);
                std::lock_guard guard(ui.dialog_lock);
                if (files && files[0]) ui.picked_parent = utf8_path(files[0]);
                ui.dialog_open = false;
            },
            this, window, (dialog_start = display(parent)).empty() ? nullptr : dialog_start.c_str(), false);
    }
    void take_dialogs() {
        std::lock_guard guard(dialog_lock);
        if (picked_rom) rom = *picked_rom, picked_rom.reset(), notice.clear();
        if (picked_parent) parent = *picked_parent, picked_parent.reset(), notice.clear();
    }

    StepState shown_step(int i) const {
        switch (pretend) {
            case Pretend::working: return i < 4 ? StepState::done : i == 4 ? StepState::running : StepState::pending;
            case Pretend::done: return StepState::done;
            case Pretend::failed: return i == 0 ? StepState::failed : StepState::pending;
            default: return installer.step(i);
        }
    }

    void draw(float scale) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale, 20 * scale));
        ImGui::Begin("Kennel Setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::PopStyleVar(3);
        const ImGuiStyle& style = ImGui::GetStyle();
        const float time = static_cast<float>(ImGui::GetTime());

        // The header: the paw and the game's name.
        {
            const float icon = ImGui::GetFontSize() * 2.6f;
            draw_paw(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), icon);
            ImGui::Dummy(ImVec2(icon, icon));
            ImGui::SameLine(0, style.ItemSpacing.x * 1.6f);
            ImGui::BeginGroup();
            ImGui::PushFont(nullptr, style.FontSizeBase * 1.55f);
            ImGui::TextUnformatted("Nintendogs: Best Friends");
            ImGui::PopFont();
            ImGui::TextDisabled("Kennel Setup builds the game on this PC from your own copy.");
            ImGui::EndGroup();
            ImGui::Spacing();
        }

        const bool working = pretend == Pretend::working || (pretend == Pretend::none && installer.working());
        const bool done = pretend == Pretend::done || (pretend == Pretend::none && installer.finished() && installer.succeeded() && !cleared);
        const bool failed = pretend == Pretend::failed || (pretend == Pretend::none && installer.finished() && !installer.succeeded() && !cleared);
        const float footer = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2;
        ImGui::BeginChild("page", ImVec2(0, -footer));
        if (!working && !done && !failed) {
            title_band("Install", scale);
            ImGui::TextWrapped("Choose your copy of Nintendogs: Best Friends (USA) and where to put the game. Setup translates and compiles it here, "
                               "which takes a few minutes. Nothing is downloaded.");
            const float button = ImGui::CalcTextSize("Browse...").x + style.FramePadding.x * 2 + ImGui::GetFontSize() * 1.5f;
            const float field = ImGui::GetContentRegionAvail().x - button - style.ItemSpacing.x;
            section("Your game");
            path_box("rom", rom, "Choose your ROM (.nds), or drop it on this window", field);
            ImGui::SameLine();
            ImGui::BeginDisabled(dialog_open);
            if (ImGui::Button("Browse...", ImVec2(button, 0))) choose_rom();
            ImGui::EndDisabled();
            section("Install to");
            path_box("to", destination(), "Choose a folder", field);
            ImGui::SameLine();
            ImGui::BeginDisabled(dialog_open);
            if (ImGui::Button("Change...", ImVec2(button, 0))) choose_parent();
            ImGui::EndDisabled();
            ImGui::TextDisabled("Setup makes a new %s folder there and leaves everything else alone.", kInstallFolder);
            if (!notice.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, kError);
                ImGui::TextWrapped("%s", notice.c_str());
                ImGui::PopStyleColor();
            }
        } else {
            title_band(working ? "Installing" : done ? "Ready to play" : "Setup stopped", scale);
            for (int i = 0; i < kSteps; ++i) {
                const StepState state = shown_step(i);
                step_mark(state, ImGui::GetFontSize() * 1.1f, time);
                if (state == StepState::pending) ImGui::TextDisabled("%s", kStepTitles[i]);
                else ImGui::TextUnformatted(kStepTitles[i]);
            }
            ImGui::Spacing();
            if (working) {
                const double progress = pretend == Pretend::working ? 0.42 : installer.progress();
                ImGui::ProgressBar(progress >= 0 ? static_cast<float>(progress) : -time, ImVec2(-1, 0), progress >= 0 ? nullptr : "");
                ImGui::TextDisabled("This takes a few minutes. You can keep using your PC.");
            } else if (done) {
                const fs::path where = pretend == Pretend::done ? destination() : installer.destination();
                ImGui::TextWrapped("The game is installed in %s.", display(where).c_str());
                ImGui::TextWrapped("To play later, open nintendogs.exe in that folder. Press F1 in the game for Settings.");
            } else {
                const std::string problem = pretend == Pretend::failed ? "This file is not a copy of Nintendogs: Best Friends (USA) that Setup can use." : installer.problem();
                ImGui::PushStyleColor(ImGuiCol_Text, kError);
                ImGui::TextWrapped("%s", problem.c_str());
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();

        // The footer: the page's action in orange on the right.
        ImGui::Separator();
        auto width = [&](const char* text) { return ImGui::CalcTextSize(text).x + style.FramePadding.x * 2 + ImGui::GetFontSize(); };
        auto right = [&](std::initializer_list<const char*> labels) {
            float total = 0;
            for (const char* l : labels) total += width(l);
            ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - total - style.ItemSpacing.x * static_cast<float>(labels.size() - 1));
        };
        if (working) {
            right({"Cancel"});
            if (ImGui::Button("Cancel", ImVec2(width("Cancel"), 0))) installer.cancel();
        } else if (done) {
            right({"Open folder", "Close", "Play"});
            if (ImGui::Button("Open folder", ImVec2(width("Open folder"), 0))) ShellExecuteW(nullptr, L"open", installer.destination().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(width("Close"), 0))) close = true;
            ImGui::SameLine();
            if (primary_button("Play", ImVec2(width("Play"), 0))) play = close = true;
        } else if (failed) {
            right({"Close", "Back"});
            if (ImGui::Button("Close", ImVec2(width("Close"), 0))) close = true;
            ImGui::SameLine();
            if (primary_button("Back", ImVec2(width("Back"), 0))) cleared = true, pretend = Pretend::none;
        } else {
            right({"Close", "Install"});
            if (ImGui::Button("Close", ImVec2(width("Close"), 0))) close = true;
            ImGui::SameLine();
            ImGui::BeginDisabled(rom.empty() || parent.empty() || dialog_open);
            if (primary_button("Install", ImVec2(width("Install"), 0))) {
                cleared = false;
                installer.start(rom, destination());
            }
            ImGui::EndDisabled();
        }
        ImGui::End();
    }
};

// Starts the installed game in its own folder, as a player would.
void start_game(const fs::path& folder) {
    const fs::path exe = folder / "nintendogs.exe";
    std::wstring command = L"\"" + exe.native() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, folder.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

}  // namespace

int run_installer_window(const fs::path& bundle, const fs::path& initial_rom) {
    // Test and documentation options, from the environment so that the player's command line stays --install alone: KENNEL_SETUP_SHOT=file.png writes the
    // window once drawn and closes it; KENNEL_SETUP_PRETEND=idle|working|done|failed shows that page without installing.
    const fs::path shot = environment_path("KENNEL_SETUP_SHOT");
    const fs::path pretend = environment_path("KENNEL_SETUP_PRETEND");
    Ui ui(bundle);
    ui.rom = initial_rom;
    if (!pretend.empty()) {
        const std::string p = display(pretend);
        ui.pretend = p == "working" ? Ui::Pretend::working : p == "done" ? Ui::Pretend::done : p == "failed" ? Ui::Pretend::failed : Ui::Pretend::idle;
        if (ui.rom.empty()) ui.rom = fs::path(L"D:\\Games\\DS") / "Nintendogs - Best Friends (USA).nds";
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) fail("SDL could not start: {}", SDL_GetError());
    ui.window = SDL_CreateWindow("Kennel Setup", 760, 560, SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (!ui.window) fail("SDL could not open the window: {}", SDL_GetError());
    {
        const float scale = std::max(SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(ui.window)), 1.0f);
        SDL_SetWindowSize(ui.window, static_cast<int>(760 * scale), static_cast<int>(560 * scale));
        SDL_SetWindowPosition(ui.window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    Uint32 count = 0;
    const char* const* extensions = SDL_Vulkan_GetInstanceExtensions(&count);
    VkOptions vo;
    for (Uint32 i = 0; extensions && i < count; ++i) vo.instance_extensions.emplace_back(extensions[i]);
    vo.create_surface = make_surface;
    vo.surface_user = ui.window;
    vk_init(vo);
    const VkSurfaceKHR surface = vk().surface;
    int result = 0;
    {
        PresentRing ring(false, 1);
        Presenter presenter(ring);
        presenter.set_frameless(true);
        OverlayLayer layer(ui.window, [&](float scale) { ui.draw(scale); }, [] { return true; });
        presenter.set_overlay(&layer);
        bool shot_taken = false;
        if (!shot.empty())
            presenter.set_window_capture([](u64 pass, int) { return pass == 12; },
                                         [&](u64, int, WindowCapture&& c) {
                                             write_png(shot, static_cast<u32>(c.width), static_cast<u32>(c.height), c.rgba.data());
                                             shot_taken = true;
                                         });
        const int target = presenter.add_target(surface);
        SDL_ShowWindow(ui.window);
        while (!ui.close && !(shot_taken)) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    if (ui.installer.working()) ui.installer.cancel(), ui.closing = true;   // the half-made folder is removed; the window closes once the installer has stopped
                    else ui.close = true;
                } else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && !ui.installer.working()) {
                    ui.rom = utf8_path(e.drop.data);
                    ui.notice.clear();
                }
                layer.process_event(e);
            }
            if (ui.closing && !ui.installer.working()) ui.close = true;
            ui.take_dialogs();
            layer.prepare();
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(ui.window, &pw, &ph);
            Presenter::View view;
            view.target = target;
            view.pixel_width = pw, view.pixel_height = ph;
            view.overlay = true;
            view.scene.layout.window_width = pw, view.scene.layout.window_height = ph;
            const ImVec4 cream = kCream;
            view.scene.background[0] = cream.x, view.scene.background[1] = cream.y, view.scene.background[2] = cream.z;
            presenter.pass({view}, 0, true);
            SDL_Delay(16);
        }
        while (ui.installer.working()) SDL_Delay(50);   // a cancel takes effect at the next step
        {
            QueueGuard queue(QueueUser::presenter);
            vkDeviceWaitIdle(vk().device);
        }
        presenter.remove_target(target);
        layer.shutdown();
        if (ui.play && ui.installer.succeeded()) start_game(ui.installer.destination());
        result = ui.installer.succeeded() || ui.pretend != Ui::Pretend::none ? 0 : 1;
    }
    vk_shutdown();   // it destroys the window's surface too
    SDL_DestroyWindow(ui.window);
    SDL_Quit();
    return result;
}

}  // namespace ndogs::setup
