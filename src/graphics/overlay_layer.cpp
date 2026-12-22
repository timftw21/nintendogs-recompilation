// Dear ImGui's SDL backend runs on the main thread and its pages and Vulkan renderer run on the presenter.

#include "graphics/overlay_layer.h"

#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <format>

#include "common/file.h"
#include "graphics/vk_device.h"
#include "ui/overlay.h"

namespace ndogs {

namespace {

void imgui_check(VkResult result) {
    if (result < 0) fail("Dear ImGui's Vulkan backend got VkResult {}", static_cast<int>(result));
}

// A system font that reads well at any size, when the host has one; ImGui's own otherwise.
std::filesystem::path system_font() {
#ifdef _WIN32
    if (const char* windir = std::getenv("WINDIR")) {
        for (const char* name : {"segoeui.ttf", "arial.ttf"}) {
            const std::filesystem::path p = std::filesystem::path(windir) / "Fonts" / name;
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) return p;
        }
    }
#else
    for (const char* p : {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf"}) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) return p;
    }
#endif
    return {};
}

}  // namespace

OverlayLayer::OverlayLayer(SDL_Window* window, std::function<void(float)> build, std::function<bool()> visible)
    : window_(window), build_(std::move(build)), visible_(std::move(visible)) {}

void OverlayLayer::process_event(const SDL_Event& e) {
    std::lock_guard guard(lock_);
    if (!platform_ && (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED)) return;   // the backend lists the gamepads when it starts
    if (!platform_) init_platform();
    // SDL clipboard calls must also stay on the main thread. Only fetch text on a paste gesture.
    if (e.type == SDL_EVENT_KEY_DOWN && ((e.key.key == SDLK_V && (e.key.mod & SDL_KMOD_CTRL)) ||
                                         (e.key.key == SDLK_INSERT && (e.key.mod & SDL_KMOD_SHIFT)))) {
        flush_copy();
        char* text = SDL_GetClipboardText();
        paste_ = text ? text : "";
        SDL_free(text);
    }
    // ImGui repeats a held key itself. The system's repeats of a key it was not given (the answer to a rebinding, one held while the overlay opened) would be a press to it.
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.repeat) return;
    ImGui_ImplSDL3_ProcessEvent(&e);
}

void OverlayLayer::flush_copy() {
    if (!copy_) return;
    SDL_SetClipboardText(copy_->c_str());
    copy_.reset();
}

void OverlayLayer::clear_input() {
    std::lock_guard guard(lock_);
    if (!platform_) return;
    ImGuiIO& io = ImGui::GetIO();
    flush_copy();
    paste_.clear();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    prepared_ = false;
}

// The look at the display's content scale, from ImGui's own defaults each time: scaling the sizes again would add up.
void OverlayLayer::apply_scale(float scale) {
    scale_ = std::max(scale, 1.0f);
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    apply_overlay_style(scale_);
    style.FontScaleDpi = scale_;
    style.FontSizeBase = 17.0f;
}

void OverlayLayer::init_platform() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the settings are data/user/settings.json; the window layout is fixed
    io.LogFilename = nullptr;
    // NoMouseCursorChange: the cursor is the main thread's (on Windows a cursor change takes effect only on the window's own thread).
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    apply_scale(SDL_GetWindowDisplayScale(window_));
    if (const std::filesystem::path font = system_font(); !font.empty()) io.Fonts->AddFontFromFileTTF(font.string().c_str(), 17.0f);
    else io.Fonts->AddFontDefault();
    if (!ImGui_ImplSDL3_InitForVulkan(window_)) {
        ImGui::DestroyContext();
        fail("Dear ImGui's SDL3 backend did not start");
    }
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);   // any gamepad opens the overlay, so any of them works it
    ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;   // play_app controls text input
    auto& platform = ImGui::GetPlatformIO();
    platform.Platform_ClipboardUserData = this;
    platform.Platform_GetClipboardTextFn = [](ImGuiContext*) {
        return static_cast<OverlayLayer*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->paste_.c_str();
    };
    platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
        static_cast<OverlayLayer*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->copy_ = text;
    };
    platform_ = true;
}

void OverlayLayer::init_renderer(VkFormat format, u32 image_count) {
    VkContext& v = vk();
    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_3;
    init.Instance = v.instance;
    init.PhysicalDevice = v.physical;
    init.Device = v.device;
    init.QueueFamily = v.queue_family;
    init.Queue = v.queue;
    init.DescriptorPoolSize = 16;
    init.MinImageCount = 2;
    init.ImageCount = std::max<u32>(image_count, 2);
    init.UseDynamicRendering = true;
    init.PipelineInfoMain.PipelineRenderingCreateInfo = VkPipelineRenderingCreateInfo{};
    init.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    init.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    init.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &format;
    init.CheckVkResultFn = imgui_check;
    if (!ImGui_ImplVulkan_Init(&init)) fail("Dear ImGui's Vulkan backend did not start");
    format_ = format;
    ready_ = true;
}

void OverlayLayer::prepare() {
    std::lock_guard guard(lock_);
    flush_copy();
    if (!visible_() || prepared_) return;
    if (!platform_) init_platform();
    if (const float scale = SDL_GetWindowDisplayScale(window_); scale > 0 && std::max(scale, 1.0f) != scale_) apply_scale(scale);   // the window moved to a display with another scale
    ImGui_ImplSDL3_NewFrame();
    prepared_ = true;
}

bool OverlayLayer::frame(VkFormat format, u32 image_count) {
    std::lock_guard guard(lock_);
    if (!visible_() || !platform_) return false;
    // A format change follows a swap chain rebuild, which waits for the old draws to finish.
    if (ready_ && format_ != format) {
        ImGui_ImplVulkan_Shutdown();
        ready_ = false;
    }
    if (!prepared_) return ready_ && ImGui::GetDrawData() && ImGui::GetDrawData()->CmdListsCount > 0;
    prepared_ = false;
    if (!ready_) init_renderer(format, image_count);
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    build_(ImGui::GetStyle().FontScaleDpi);
    ImGui::Render();
    ImDrawData* data = ImGui::GetDrawData();
    if (!data || !data->CmdListsCount) return false;
    // Texture uploads (the font atlas, new glyphs) submit to the shared queue and wait for it: under the queue lock, before the presenter's own submit.
    if (data->Textures)
        for (ImTextureData* tex : *data->Textures)
            if (tex->Status != ImTextureStatus_OK) {
                QueueGuard queue(QueueUser::presenter);
                ImGui_ImplVulkan_UpdateTexture(tex);
            }
    return true;
}

void OverlayLayer::record(VkCommandBuffer cmd) {
    std::lock_guard guard(lock_);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void OverlayLayer::shutdown() {
    if (!platform_) return;
    flush_copy();
    if (ready_) ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    platform_ = ready_ = prepared_ = false;
}

}  // namespace ndogs
