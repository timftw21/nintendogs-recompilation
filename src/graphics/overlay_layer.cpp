// The overlay's Dear ImGui context on the presenter's thread (overlay_layer.h).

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

namespace ndogs {

struct OverlayLayer::Queued {
    SDL_Event event;
    std::string text;   // a text event's characters (SDL frees its own copy once the event is handled)
};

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
    : window_(window), build_(std::move(build)), visible_(std::move(visible)), events_(new std::vector<Queued>()) {
    events_->reserve(256);
}

OverlayLayer::~OverlayLayer() { delete events_; }

void OverlayLayer::queue_event(const SDL_Event& e) {
    std::lock_guard lock(lock_);
    if (events_->size() >= 4096) return;   // a stalled presenter: input is dropped rather than kept without bound
    Queued q{e, {}};
    if (e.type == SDL_EVENT_TEXT_INPUT && e.text.text) q.text = e.text.text;
    events_->push_back(std::move(q));
}

void OverlayLayer::init(VkFormat format, u32 image_count) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the settings are data/user/settings.json; the window layout is fixed
    io.LogFilename = nullptr;
    // NoMouseCursorChange: the cursor is the main thread's (on Windows a cursor change takes effect only on the window's own thread).
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    const float scale = std::max(SDL_GetWindowDisplayScale(window_), 1.0f);
    style.WindowRounding = 6.0f, style.FrameRounding = 4.0f, style.GrabRounding = 4.0f, style.TabRounding = 4.0f;
    style.WindowPadding = ImVec2(14, 12), style.FramePadding = ImVec2(8, 5), style.ItemSpacing = ImVec2(10, 7);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    style.FontSizeBase = 17.0f;
    if (const std::filesystem::path font = system_font(); !font.empty()) io.Fonts->AddFontFromFileTTF(font.string().c_str(), 17.0f);
    else io.Fonts->AddFontDefault();
    // The platform backend's own IME hook would call SDL from this thread: text input is started and stopped by the main thread instead.
    ImGui_ImplSDL3_InitForVulkan(window_);
    ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;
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

bool OverlayLayer::frame(VkFormat format, u32 image_count) {
    drawn_ = false;
    std::vector<Queued> events;
    {
        std::lock_guard lock(lock_);
        events.swap(*events_);
        events_->reserve(256);
    }
    if (!visible_()) return false;   // what was queued for a closed overlay is dropped
    if (!ready_) init(format, image_count);
    if (format != format_) return false;   // the pipeline is made for one format; a swap chain of another (never seen) draws without the overlay
    for (Queued& q : events) {
        if (q.event.type == SDL_EVENT_TEXT_INPUT) q.event.text.text = q.text.c_str();
        ImGui_ImplSDL3_ProcessEvent(&q.event);
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    build_(ImGui::GetStyle().FontScaleDpi);
    ImGui::Render();
    ImDrawData* data = ImGui::GetDrawData();
    // Texture uploads (the font atlas, new glyphs) submit to the shared queue and wait for it: under the queue lock, before the presenter's own submit.
    if (data->Textures)
        for (ImTextureData* tex : *data->Textures)
            if (tex->Status != ImTextureStatus_OK) {
                QueueGuard guard(QueueUser::presenter);
                ImGui_ImplVulkan_UpdateTexture(tex);
            }
    drawn_ = data->CmdListsCount > 0;
    return drawn_;
}

void OverlayLayer::record(VkCommandBuffer cmd) {
    if (drawn_) ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void OverlayLayer::shutdown() {
    if (!ready_) return;
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    ready_ = false;
}

}  // namespace ndogs
