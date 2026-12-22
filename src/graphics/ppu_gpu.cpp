// The GPU composer (ppu_gpu.h).

#include "graphics/ppu_gpu.h"

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstring>
#include <format>

#include "graphics/present_ring.h"
#include "graphics/vk_device.h"
#include "video/ppu_reference.h"
#include "video/rasterizer.h"

namespace ndogs {

namespace {

// The compiled shaders (CMakeLists.txt: glslc at build time, embedded as arrays of 32-bit words).
const uint32_t kSpritesSpv[] =
#include "sprites.comp.spv.inc"
    ;
const uint32_t kComposeSpv[] =
#include "compose.comp.spv.inc"
    ;
const uint32_t kCaptureSpv[] =
#include "capture.comp.spv.inc"
    ;
const uint32_t kR3dClearSpv[] =
#include "r3d_clear.comp.spv.inc"
    ;
const uint32_t kR3dLinesSpv[] =
#include "r3d_lines.comp.spv.inc"
    ;
const uint32_t kR3dFinalSpv[] =
#include "r3d_final.comp.spv.inc"
    ;
const uint32_t kUpscaleSpv[] =
#include "upscale.comp.spv.inc"
    ;

using Clock = std::chrono::steady_clock;
double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// Sizes of the device buffers: the shaders' layouts (graphics/shaders/ppu_common.glsl).
constexpr u32 kLineBytes = 2 * video::kHeight * video::kLwCount * 4;   // 49152
constexpr u32 kVersions = 256, kVersionBytes = 0x800;
constexpr u32 kPalOamBytes = 2 * kVersions * kVersionBytes;
constexpr u32 kMapBytes = video::kRegionCount * 32 * 4, kPagesBytes = kVersions * kMapBytes;
constexpr u32 kInfoBytes = video::kHeight * 16;
constexpr u32 kMmemBytes = video::kWidth * video::kHeight * 2;
constexpr u32 kScreenWords = video::kWidth * video::kHeight;
constexpr u32 kOutBytes = 3 * kScreenWords * 4;                         // top, bottom, engine A before brightness
constexpr u32 kObjBytes = 2 * video::kHeight * video::kWidth * 4;
constexpr u32 kFlagBytes = 16;
// The 3D engine's buffers (graphics/shaders/r3d_common.glsl): the colour, depth and attribute planes ((256s+2)x(192s+2) at internal resolution s, with a border, two layers), the
// polygon list (112 words a polygon), the registers (82 words) and the image the 2D passes read; at a scale above 1 the finer image and what the upscale pass reads and writes.
constexpr u32 r3d_buf(u32 scale) { return (256 * scale + 2) * (192 * scale + 2); }
constexpr u32 kR3dPolyWords = 112, kR3dPolyBytes = gx::kMaxPolygons * kR3dPolyWords * 4, kR3dRegBytes = 96 * 4, kR3dOutBytes = 256 * 192 * 4, kUpscaleInfoBytes = 256 * 192 * 3 * 4;

// One frame's upload staging (laid out in this order).
constexpr u32 kStLines = 0, kStInfo = kStLines + kLineBytes, kStMmem = kStInfo + kInfoBytes, kStPages = kStMmem + kMmemBytes, kStPal = kStPages + kPagesBytes,
              kStOam = kStPal + kVersions * kVersionBytes, kStVram = kStOam + kVersions * kVersionBytes, kStPolys = kStVram + video::kVramBytes, kStRegs = kStPolys + kR3dPolyBytes, kStagingBytes = kStRegs + kR3dRegBytes;
// One frame's readback: the flags, the pixels, the VRAM.
constexpr u32 kRbFlags = 0, kRbOut = kFlagBytes, kRbVram = kRbOut + kOutBytes, kRb3d = kRbVram + video::kVramBytes, kReadbackBytes = kRb3d + kR3dOutBytes;

constexpr u64 kWaitMs = 10000;   // no GPU wait is longer

// Where the game draws 3D on both screens it draws one screen's a frame and captures it, and the other engine shows the capture in the next frame. Captures are native (the game may read them), so
// finer 3D would alternate with them on both screens 30 times a second. The 3D stays native from the first capture that holds it until this many frames after the last.
constexpr u32 kCaptureHold = 8;

// A polygon as the shaders read it (graphics/shaders/r3d_common.glsl): 112 words. At an internal resolution `scale` above 1 the vertices are placed on the finer grid from their
// sub-pixel positions, and the top and bottom vertex and Y bounds are found again there with the geometry engine's rules (video/geometry.cpp submit_polygon).
void pack_polygon(const gx::Polygon& p, u32* w, u32 scale) {
    std::memset(w, 0, kR3dPolyWords * 4);
    const u32 flags = (p.facing_view ? 1u : 0) | (p.translucent ? 2u : 0) | (p.wbuffer ? 4u : 0) | (p.is_shadow ? 8u : 0) | (p.is_shadow_mask ? 16u : 0) | (p.degenerate ? 32u : 0);
    const u32 n = std::min<u32>(p.nverts, 10);
    s32 xs[10], ys[10];
    u32 vtop = p.vtop, vbot = p.vbot;
    s32 ytop = p.ytop, ybot = p.ybot;
    for (u32 i = 0; i < n; ++i) {
        xs[i] = scale == 1 ? p.v[i].x : (p.v[i].hx * static_cast<s32>(scale)) >> 4;
        ys[i] = scale == 1 ? p.v[i].y : (p.v[i].hy * static_cast<s32>(scale)) >> 4;
    }
    if (scale != 1) {
        s32 xbot = 0;
        ytop = 192 * static_cast<s32>(scale), ybot = 0, vtop = vbot = 0;
        for (u32 i = 0; i < n; ++i) {
            if (ys[i] < ytop) ytop = ys[i], vtop = i;
            if (ys[i] > ybot || (ys[i] == ybot && xs[i] > xbot)) xbot = xs[i], ybot = ys[i], vbot = i;
        }
    }
    w[0] = p.attr, w[1] = p.texparam, w[2] = p.texpal;
    w[3] = p.nverts | (vtop << 8) | (vbot << 16) | (flags << 24);
    w[4] = static_cast<u32>(ytop), w[5] = static_cast<u32>(ybot), w[6] = static_cast<u32>(p.xtop), w[7] = static_cast<u32>(p.xbot);
    for (u32 i = 0; i < n; ++i) {
        const gx::PolyVertex& v = p.v[i];
        u32* d = w + 16 + 9 * i;
        d[0] = static_cast<u32>(xs[i]), d[1] = static_cast<u32>(ys[i]), d[2] = static_cast<u32>(v.r), d[3] = static_cast<u32>(v.g), d[4] = static_cast<u32>(v.b);
        d[5] = static_cast<u32>(v.s), d[6] = static_cast<u32>(v.t), d[7] = static_cast<u32>(v.z), d[8] = static_cast<u32>(v.w);
    }
}

struct PushConstants {
    u32 dispcapcnt, capture, has_mmem, first_line, scale;
};
constexpr u32 kBindings = kComposerStorageBuffers;

void full_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);
}
void host_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);
}

VkShaderModule make_module(const uint32_t* code, size_t bytes, const char* name) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vk_check(vkCreateShaderModule(vk().device, &ci, nullptr, &m), name);
    return m;
}

double percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min<size_t>(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
}

}  // namespace

struct GpuComposer::Impl {
    struct Slot {
        Buffer staging, readback;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkQueryPool queries = VK_NULL_HANDLE;
        bool in_flight = false;
        u64 frame = 0;   // the frame in the slot
        bool had_3d = false;
    };

    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipeline sprites = VK_NULL_HANDLE, compose = VK_NULL_HANDLE, capture = VK_NULL_HANDLE, upscale = VK_NULL_HANDLE;
    // The 3D passes for each internal resolution (index scale - 1; graphics/shaders/r3d_common.glsl SCALE).
    VkPipeline r3d_clear[PresentRing::kMaxScale] = {}, r3d_lines[PresentRing::kMaxScale] = {}, r3d_final[PresentRing::kMaxScale] = {};
    u32 max_scale = 1, fixed_scale = 1;
    Buffer vram, pal_oam, lines, pages, info, mmem, out, obj, flags;
    Buffer r3d_color, r3d_depth, r3d_attr, r3d_out_hi, r3d_polys, r3d_regs, r3d_out, upscale_info, hi_screens;
    std::shared_ptr<const std::vector<gx::Polygon>> uploaded_polys;   // the list the device holds (identity: a new swap is a new list)
    u32 uploaded_scale = 0;                                            // the internal resolution it was packed for
    u32 capture_hold = 0;                                              // frames for which 3D stays native after a capture of it (kCaptureHold)
    u32 last_scale = 1;                                                // the internal resolution of the last frame (read_finer_screens)
    u64 polygon_uploads = 0, frames_3d = 0, frames_3d_submitted = 0, polygons_drawn = 0, polygons_max = 0;
    std::vector<float> gpu3d_ms;
    Slot slots[2];
    u32 next_slot = 0;
    PresentRing* ring = nullptr;
    PresentRing::Claim claim;   // the ring slot the frame being recorded copies into
    bool claimed = false;
    bool first = true;
    bool timestamps = false;
    // A one-off path for reading and writing the mirror outside a frame.
    Buffer util_upload, util_readback;
    VkCommandPool util_pool = VK_NULL_HANDLE;
    VkCommandBuffer util_cmd = VK_NULL_HANDLE;
    VkFence util_fence = VK_NULL_HANDLE;

    // Statistics.
    u64 frames = 0, pages_uploaded = 0, bytes_uploaded = 0, captures = 0, readbacks = 0, full_uploads = 0;
    u64 palette_versions_uploaded = 0, oam_versions_uploaded = 0;
    std::vector<float> cpu_ms, gpu_ms;
    double cpu_total = 0, gpu_total = 0;
    u64 gpu_timed = 0;
    std::vector<VkBufferCopy> copies;   // the VRAM upload regions of a frame (reserved once)

    ~Impl();
    void create_pipelines();
    VkPipeline make_pipeline(const uint32_t* code, size_t bytes, const char* name, u32 scale = 0);
    // Collects a finished slot's results (its fence has been waited for).
    void collect(Slot& s, Result& r);
    void submit(Slot& s);
    // Waits for everything submitted and copies bytes of a device buffer into a host one (outside a frame).
    void copy_out(const Buffer& from, VkDeviceSize offset, VkDeviceSize size, const Buffer& to, const char* what);
};

GpuComposer::Impl::~Impl() {
    if (!vk_ready()) return;
    VkDevice d = vk().device;
    {
        QueueGuard lock(QueueUser::composer);   // the presenter's thread may still be submitting and presenting (graphics/presenter.cpp): the one queue is externally synchronised
        vkDeviceWaitIdle(d);
    }
    for (Slot& s : slots) {
        if (s.fence) vkDestroyFence(d, s.fence, nullptr);
        if (s.queries) vkDestroyQueryPool(d, s.queries, nullptr);
        if (s.pool) vkDestroyCommandPool(d, s.pool, nullptr);
        destroy_buffer(s.staging);
        destroy_buffer(s.readback);
    }
    if (util_fence) vkDestroyFence(d, util_fence, nullptr);
    if (util_pool) vkDestroyCommandPool(d, util_pool, nullptr);
    destroy_buffer(util_upload);
    destroy_buffer(util_readback);
    for (Buffer* b : {&vram, &pal_oam, &lines, &pages, &info, &mmem, &out, &obj, &flags, &r3d_color, &r3d_depth, &r3d_attr, &r3d_out_hi, &r3d_polys, &r3d_regs, &r3d_out, &upscale_info, &hi_screens})
        destroy_buffer(*b);
    for (VkPipeline p : {sprites, compose, capture, upscale})
        if (p) vkDestroyPipeline(d, p, nullptr);
    for (u32 i = 0; i < PresentRing::kMaxScale; ++i)
        for (VkPipeline p : {r3d_clear[i], r3d_lines[i], r3d_final[i]})
            if (p) vkDestroyPipeline(d, p, nullptr);
    if (pool) vkDestroyDescriptorPool(d, pool, nullptr);
    if (layout) vkDestroyPipelineLayout(d, layout, nullptr);
    if (set_layout) vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
}

VkPipeline GpuComposer::Impl::make_pipeline(const uint32_t* code, size_t bytes, const char* name, u32 scale) {
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = make_module(code, bytes, name);
    ci.stage.pName = "main";
    // The 3D passes' SCALE (constant 0).
    const VkSpecializationMapEntry entry{0, 0, sizeof(u32)};
    const VkSpecializationInfo spec{1, &entry, sizeof(u32), &scale};
    if (scale) ci.stage.pSpecializationInfo = &spec;
    ci.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult result = vkCreateComputePipelines(vk().device, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
    vkDestroyShaderModule(vk().device, ci.stage.module, nullptr);
    vk_check(result, name);
    return p;
}

void GpuComposer::Impl::create_pipelines() {
    VkDevice d = vk().device;
    VkDescriptorSetLayoutBinding bindings[kBindings];
    for (u32 i = 0; i < kBindings; ++i) bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = kBindings;
    dl.pBindings = bindings;
    vk_check(vkCreateDescriptorSetLayout(d, &dl, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(d, &pl, nullptr, &layout), "vkCreatePipelineLayout");
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    vk_check(vkCreateDescriptorPool(d, &pi, nullptr, &pool), "vkCreateDescriptorPool");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout;
    vk_check(vkAllocateDescriptorSets(d, &ai, &set), "vkAllocateDescriptorSets");
    sprites = make_pipeline(kSpritesSpv, sizeof kSpritesSpv, "sprites pipeline");
    compose = make_pipeline(kComposeSpv, sizeof kComposeSpv, "compose pipeline");
    capture = make_pipeline(kCaptureSpv, sizeof kCaptureSpv, "capture pipeline");
    upscale = make_pipeline(kUpscaleSpv, sizeof kUpscaleSpv, "upscale pipeline");
    for (u32 s = 1; s <= max_scale; ++s) {
        r3d_clear[s - 1] = make_pipeline(kR3dClearSpv, sizeof kR3dClearSpv, "3D clear pipeline", s);
        r3d_lines[s - 1] = make_pipeline(kR3dLinesSpv, sizeof kR3dLinesSpv, "3D polygon pipeline", s);
        r3d_final[s - 1] = make_pipeline(kR3dFinalSpv, sizeof kR3dFinalSpv, "3D final pipeline", s);
    }
}

void gpu_set_stop_hook(void (*hook)(const std::string& text)) { vk_set_stop_hook(hook); }

GpuComposer::GpuComposer(const GpuOptions& options) : impl_(std::make_unique<Impl>()) {
    VkOptions vo;
    vo.validation = options.validation;
    vk_init(vo);
    Impl& g = *impl_;
    VkDevice d = vk().device;
    g.max_scale = std::clamp<u32>(options.max_scale, 1, PresentRing::kMaxScale);
    g.fixed_scale = std::clamp<u32>(options.scale, 1, g.max_scale);
    g.create_pipelines();
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const u32 plane_bytes = 2 * r3d_buf(g.max_scale) * 4, hi_words = 256 * g.max_scale * 192 * g.max_scale;
    g.vram = create_buffer(video::kVramBytes, storage, BufferKind::device, "VRAM mirror");
    g.pal_oam = create_buffer(kPalOamBytes, storage, BufferKind::device, "palette and OAM versions");
    g.lines = create_buffer(kLineBytes, storage, BufferKind::device, "line registers");
    g.pages = create_buffer(kPagesBytes, storage, BufferKind::device, "VRAM page maps");
    g.info = create_buffer(kInfoBytes, storage, BufferKind::device, "line versions");
    g.mmem = create_buffer(kMmemBytes, storage, BufferKind::device, "main memory display FIFO data");
    g.out = create_buffer(kOutBytes, storage, BufferKind::device, "output pixels");
    g.obj = create_buffer(kObjBytes, storage, BufferKind::device, "sprite pixels");
    g.flags = create_buffer(kFlagBytes, storage, BufferKind::device, "problem flags");
    g.r3d_color = create_buffer(plane_bytes, storage, BufferKind::device, "3D colour plane");
    g.r3d_depth = create_buffer(plane_bytes, storage, BufferKind::device, "3D depth plane");
    g.r3d_attr = create_buffer(plane_bytes, storage, BufferKind::device, "3D attribute plane");
    g.r3d_out_hi = create_buffer(g.max_scale > 1 ? hi_words * 4 : 16, storage, BufferKind::device, "3D image at the internal resolution");
    g.r3d_polys = create_buffer(kR3dPolyBytes, storage, BufferKind::device, "3D polygon list");
    g.r3d_regs = create_buffer(kR3dRegBytes, storage, BufferKind::device, "3D registers");
    g.r3d_out = create_buffer(kR3dOutBytes, storage, BufferKind::device, "3D image");
    g.upscale_info = create_buffer(g.max_scale > 1 ? kUpscaleInfoBytes : 16, storage, BufferKind::device, "upscale information");
    g.hi_screens = create_buffer(g.max_scale > 1 ? 2 * hi_words * 4 : 16, storage, BufferKind::device, "screens at the internal resolution");
    const Buffer* all[kBindings] = {&g.vram,       &g.pal_oam,   &g.lines,     &g.pages,     &g.info,      &g.out,     &g.obj,     &g.flags,        &g.mmem,
                                    &g.r3d_color,  &g.r3d_depth, &g.r3d_attr,  &g.r3d_out_hi, &g.r3d_polys, &g.r3d_regs, &g.r3d_out, &g.upscale_info, &g.hi_screens};
    VkDescriptorBufferInfo infos[kBindings];
    VkWriteDescriptorSet writes[kBindings];
    for (u32 i = 0; i < kBindings; ++i) {
        infos[i] = {all[i]->buffer, 0, VK_WHOLE_SIZE};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = g.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(d, kBindings, writes, 0, nullptr);

    g.timestamps = vk().timestamp_bits != 0;
    for (Impl::Slot& s : g.slots) {
        s.staging = create_buffer(kStagingBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, BufferKind::upload, "frame staging");
        s.readback = create_buffer(kReadbackBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferKind::readback, "frame readback");
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = vk().queue_family;
        vk_check(vkCreateCommandPool(d, &pi, nullptr, &s.pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = s.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(d, &ai, &s.cmd), "vkAllocateCommandBuffers");
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk_check(vkCreateFence(d, &fi, nullptr, &s.fence), "vkCreateFence");
        if (g.timestamps) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = 3;
            vk_check(vkCreateQueryPool(d, &qi, nullptr, &s.queries), "vkCreateQueryPool");
        }
    }
    g.util_upload = create_buffer(video::kVramBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, BufferKind::upload, "utility upload");
    g.util_readback = create_buffer(video::kVramBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferKind::readback, "utility readback");
    {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = vk().queue_family;
        vk_check(vkCreateCommandPool(d, &pi, nullptr, &g.util_pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = g.util_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(d, &ai, &g.util_cmd), "vkAllocateCommandBuffers");
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk_check(vkCreateFence(d, &fi, nullptr, &g.util_fence), "vkCreateFence");
    }
    g.copies.reserve(video::kVramBytes / 4096 + 1);
    g.cpu_ms.reserve(1 << 16);
    g.gpu3d_ms.reserve(1 << 16);
    g.gpu_ms.reserve(1 << 16);
    // The buffers start out zero: the mirror's first upload is the whole of VRAM.
    {
        VkCommandBuffer cmd = g.util_cmd;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        for (Buffer* b : {&g.vram, &g.pal_oam, &g.lines, &g.pages, &g.info, &g.mmem, &g.out, &g.obj, &g.flags}) vkCmdFillBuffer(cmd, b->buffer, 0, VK_WHOLE_SIZE, 0);
        vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        VkResult submitted;
        {
            QueueGuard lock(QueueUser::composer);
            submitted = vkQueueSubmit(vk().queue, 1, &si, g.util_fence);
        }
        vk_check(submitted, "vkQueueSubmit");
        vk_wait_fence(g.util_fence, kWaitMs, "clearing the composer's buffers");
        vk_check(vkResetFences(d, 1, &g.util_fence), "vkResetFences");
    }
}

GpuComposer::~GpuComposer() = default;

void GpuComposer::Impl::submit(Slot& s) {
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = s.cmd;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    if (claimed) {
        signal.semaphore = ring->timeline();
        signal.value = claim.value;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
    }
    VkResult submitted;
    {
        QueueGuard lock(QueueUser::composer);
        submitted = vkQueueSubmit2(vk().queue, 1, &si, s.fence);
    }
    vk_check(submitted, "vkQueueSubmit2");
    s.in_flight = true;
}

void GpuComposer::Impl::collect(Slot& s, Result& result) {
    if (!s.in_flight) return;
    vk_wait_fence(s.fence, kWaitMs, "the composer's frame");
    FrameResult& r = result.frames[result.count++];
    vk_check(vmaInvalidateAllocation(vk().vma, s.readback.allocation, 0, VK_WHOLE_SIZE), "vmaInvalidateAllocation");
    const u32* flag_words = reinterpret_cast<const u32*>(static_cast<const u8*>(s.readback.mapped) + kRbFlags);
    r.collected_frame = s.frame;
    r.flags = flag_words[0];
    r.sprite_limit_lines[0] = flag_words[1];
    r.sprite_limit_lines[1] = flag_words[2];
    if (timestamps && s.queries) {
        u64 ticks[3] = {};
        vk_check(vkGetQueryPoolResults(vk().device, s.queries, 0, 3, sizeof ticks, ticks, sizeof(u64), VK_QUERY_RESULT_64_BIT), "vkGetQueryPoolResults");
        const u64 mask = vk().timestamp_bits >= 64 ? ~0ull : ((1ull << vk().timestamp_bits) - 1);
        r.gpu_seconds = static_cast<double>((ticks[2] - ticks[0]) & mask) * static_cast<double>(vk().timestamp_period) * 1e-9;
        r.gpu3d_seconds = static_cast<double>((ticks[1] - ticks[0]) & mask) * static_cast<double>(vk().timestamp_period) * 1e-9;
        if (s.had_3d) {
            ++frames_3d;
            if (gpu3d_ms.size() < gpu3d_ms.capacity()) gpu3d_ms.push_back(static_cast<float>(r.gpu3d_seconds * 1e3));
        }
        gpu_total += r.gpu_seconds;
        ++gpu_timed;
        if (gpu_ms.size() < gpu_ms.capacity()) gpu_ms.push_back(static_cast<float>(r.gpu_seconds * 1e3));
    }
    s.in_flight = false;
}

GpuComposer::Result GpuComposer::finish() {
    Result result;
    Impl& g = *impl_;
    g.collect(g.slots[g.next_slot], result);
    g.collect(g.slots[g.next_slot ^ 1], result);
    return result;
}

GpuComposer::Result GpuComposer::render(const video::FrameInput& in, u64 frame, const std::vector<u32>& dirty_pages, video::FrameOutput* out) {
    const auto t0 = Clock::now();
    Impl& g = *impl_;
    VkDevice d = vk().device;
    Result result;
    if (!in.vram_data() || (!in.mmem.empty() && in.mmem.size() != kScreenWords)) fail("frame {}: missing VRAM or incomplete display FIFO", frame);
    if (in.maps.size() > kVersions || in.palette_versions.size() > kVersions || in.oam_versions.size() > kVersions) fail("frame {}: more than 256 page maps, palette or OAM versions", frame);
    Impl::Slot& s = g.slots[g.next_slot];
    g.next_slot ^= 1;
    g.collect(s, result);
    vk_check(vkResetFences(d, 1, &s.fence), "vkResetFences");
    s.frame = frame;

    // ---- upload staging: what changed, packed
    u8* st = static_cast<u8*>(s.staging.mapped);
    std::memcpy(st + kStLines, in.line, kLineBytes);
    static_assert(sizeof(video::LineRegs) * 2 * video::kHeight == kLineBytes);
    for (u32 y = 0; y < video::kHeight; ++y) {
        u32 info[4] = {in.palette_version[y], in.oam_version[y], in.map_version[y], in.powcnt1[y]};
        std::memcpy(st + kStInfo + y * 16, info, 16);
    }
    for (size_t i = 0; i < in.maps.size(); ++i) std::memcpy(st + kStPages + i * kMapBytes, in.maps[i].page, kMapBytes);
    for (size_t i = 0; i < in.palette_versions.size(); ++i) std::memcpy(st + kStPal + i * kVersionBytes, in.palette_versions[i].data(), kVersionBytes);
    for (size_t i = 0; i < in.oam_versions.size(); ++i) std::memcpy(st + kStOam + i * kVersionBytes, in.oam_versions[i].data(), kVersionBytes);
    const bool has_mmem = !in.mmem.empty();
    if (has_mmem) std::memcpy(st + kStMmem, in.mmem.data(), kMmemBytes);
    // ---- the 3D engine: the polygon list (uploaded when a swap made a new one) and the registers
    const bool uses3d = video::frame_uses_3d(in);
    s.had_3d = uses3d;
    // The internal resolution enhancement applies to frames that draw 3D (the presenter is told each frame's scale).
    const bool captures3d = uses3d && in.capture && ((in.dispcapcnt >> 29) & 3) != 1;   // mode 1 takes source B alone
    const bool native = captures3d || g.capture_hold != 0;
    if (captures3d) g.capture_hold = kCaptureHold;
    else if (g.capture_hold) --g.capture_hold;
    const u32 scale = !uses3d || native ? 1 : g.ring ? std::clamp<u32>(g.ring->render_scale(), 1, g.max_scale) : g.fixed_scale;
    g.last_scale = scale;
    bool upload_polys = false;
    u32 poly_count = 0;
    if (uses3d) {
        static const std::vector<gx::Polygon> kNone;
        const std::vector<gx::Polygon>& polys = in.polygons3d ? *in.polygons3d : kNone;
        if (polys.size() > gx::kMaxPolygons) fail("frame {}: {} polygons", frame, polys.size());
        poly_count = static_cast<u32>(polys.size());
        if (in.polygons3d != g.uploaded_polys || g.polygon_uploads == 0 || scale != g.uploaded_scale) {
            u32* w = reinterpret_cast<u32*>(st + kStPolys);
            for (u32 i = 0; i < poly_count; ++i) pack_polygon(polys[i], w + i * kR3dPolyWords, scale);
            upload_polys = poly_count != 0;
            g.uploaded_polys = in.polygons3d;
            g.uploaded_scale = scale;
            ++g.polygon_uploads;
        }
        u32* r = reinterpret_cast<u32*>(st + kStRegs);
        std::memset(r, 0, kR3dRegBytes);
        const gx::RenderRegisters& rr = in.regs3d;
        r[0] = rr.dispcnt, r[1] = rr.alpha_ref, r[2] = rr.clear1, r[3] = rr.clear2, r[4] = rr.fog_color, r[5] = rr.fog_offset, r[6] = rr.fog_shift, r[7] = poly_count;
        for (u32 i = 0; i < 8; ++i) r[8 + i] = rr.edge[i];
        for (u32 i = 0; i < 34; ++i) r[16 + i] = rr.fog_density[i];
        for (u32 i = 0; i < 32; ++i) r[50 + i] = rr.toon[i];
        ++g.frames_3d_submitted;
        g.polygons_drawn += poly_count;
        g.polygons_max = std::max<u64>(g.polygons_max, poly_count);
    }
    std::vector<VkBufferCopy>& vram_copies = g.copies;
    {
        std::vector<VkBufferCopy>& scratch = g.copies;
        scratch.clear();
        u32 packed = 0;
        if (g.first) {
            std::memcpy(st + kStVram, in.vram_data(), video::kVramBytes);
            scratch.push_back({kStVram, 0, video::kVramBytes});
            packed = video::kVramBytes;
            ++g.full_uploads;
        } else {
            std::bitset<video::kVramBytes / 4096> copied;
            for (u32 page : dirty_pages) {
                if (page >= copied.size()) fail("frame {}: invalid VRAM page {}", frame, page);
                if (copied.test(page)) continue;
                copied.set(page);
                std::memcpy(st + kStVram + packed, in.vram_data() + page * 4096u, 4096);
                if (!scratch.empty() && scratch.back().dstOffset + scratch.back().size == page * 4096ull && scratch.back().srcOffset + scratch.back().size == kStVram + packed) scratch.back().size += 4096;
                else scratch.push_back({kStVram + packed, page * 4096ull, 4096});
                packed += 4096;
            }
        }
        g.pages_uploaded += packed / 4096;
        g.bytes_uploaded += packed;
        g.first = false;
    }
    g.palette_versions_uploaded += in.palette_versions.size();
    g.oam_versions_uploaded += in.oam_versions.size();
    vk_check(vmaFlushAllocation(vk().vma, s.staging.allocation, 0, VK_WHOLE_SIZE), "vmaFlushAllocation");

    // ---- record
    VkCommandBuffer cmd = s.cmd;
    vk_check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    full_barrier(cmd);   // the previous frame's passes (they wrote the mirror) are done before this one's uploads
    if (g.timestamps) {
        vkCmdResetQueryPool(cmd, s.queries, 0, 3);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s.queries, 0);
    }
    if (!vram_copies.empty()) vkCmdCopyBuffer(cmd, s.staging.buffer, g.vram.buffer, static_cast<u32>(vram_copies.size()), vram_copies.data());
    auto copy = [&](const Buffer& dst, u32 src_offset, u32 size) {
        VkBufferCopy c{src_offset, 0, size};
        vkCmdCopyBuffer(cmd, s.staging.buffer, dst.buffer, 1, &c);
    };
    copy(g.lines, kStLines, kLineBytes);
    copy(g.info, kStInfo, kInfoBytes);
    copy(g.pages, kStPages, static_cast<u32>(in.maps.size()) * kMapBytes);
    {
        VkBufferCopy c{kStPal, 0, static_cast<u32>(in.palette_versions.size()) * kVersionBytes};
        vkCmdCopyBuffer(cmd, s.staging.buffer, g.pal_oam.buffer, 1, &c);
        VkBufferCopy o{kStOam, static_cast<VkDeviceSize>(kVersions) * kVersionBytes, static_cast<u32>(in.oam_versions.size()) * kVersionBytes};
        vkCmdCopyBuffer(cmd, s.staging.buffer, g.pal_oam.buffer, 1, &o);
    }
    if (has_mmem) copy(g.mmem, kStMmem, kMmemBytes);
    if (uses3d) {
        if (upload_polys) copy(g.r3d_polys, kStPolys, poly_count * kR3dPolyWords * 4);
        copy(g.r3d_regs, kStRegs, kR3dRegBytes);
    }
    vkCmdFillBuffer(cmd, g.flags.buffer, 0, kFlagBytes, 0);
    full_barrier(cmd);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &g.set, 0, nullptr);
    PushConstants pc{in.dispcapcnt, in.capture ? 1u : 0u, has_mmem ? 1u : 0u, 0, scale};
    vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    if (uses3d) {
        const u32 clear_groups = (r3d_buf(scale) + 63) / 64;
        vk_note_dispatch("3d clear", frame, clear_groups, 1, 1);
        vk_set_checkpoint(cmd, 10);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.r3d_clear[scale - 1]);
        vkCmdDispatch(cmd, clear_groups, 1, 1);
        full_barrier(cmd);
        vk_note_dispatch("3d polygons", frame, 192 * scale, 1, 1);   // a workgroup a scanline
        vk_set_checkpoint(cmd, 11);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.r3d_lines[scale - 1]);
        vkCmdDispatch(cmd, 192 * scale, 1, 1);
        full_barrier(cmd);
        vk_note_dispatch("3d final", frame, 16 * scale, 12 * scale, 1);
        vk_set_checkpoint(cmd, 12);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.r3d_final[scale - 1]);
        vkCmdDispatch(cmd, 16 * scale, 12 * scale, 1);
        full_barrier(cmd);
    }
    if (g.timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s.queries, 1);
    // The capture bank stays in LCDC mode through the last captured line. After
    // a short capture either engine may immediately use its new contents.
    auto compose_lines = [&](u32 lines) {
        vk_note_dispatch("sprites", frame, lines / 64, 2, 1);
        vk_set_checkpoint(cmd, 1);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.sprites);
        vkCmdDispatch(cmd, lines / 64, 2, 1);
        full_barrier(cmd);
        vk_note_dispatch("compose", frame, 16, lines / 16, 2);
        vk_set_checkpoint(cmd, 2);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.compose);
        vkCmdDispatch(cmd, 16, lines / 16, 2);
    };
    const u32 lines = in.capture ? video::capture_height(in.dispcapcnt) : video::kHeight;
    compose_lines(lines);
    if (in.capture) {
        full_barrier(cmd);
        vk_note_dispatch("capture", frame, 1, 1, 1);
        vk_set_checkpoint(cmd, 3);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.capture);
        vkCmdDispatch(cmd, 1, 1, 1);
        ++g.captures;
        if (lines < video::kHeight) {
            full_barrier(cmd);
            pc.first_line = lines;
            vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            compose_lines(video::kHeight - lines);
        }
    }
    full_barrier(cmd);
    if (scale > 1) {
        vk_note_dispatch("upscale", frame, 16 * scale, 12 * scale, 2);
        vk_set_checkpoint(cmd, 4);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.upscale);
        vkCmdDispatch(cmd, 16 * scale, 12 * scale, 2);
        full_barrier(cmd);
    }
    if (g.timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s.queries, 2);
    {
        VkBufferCopy c{0, kRbFlags, kFlagBytes};
        vkCmdCopyBuffer(cmd, g.flags.buffer, s.readback.buffer, 1, &c);
        if (out) {
            VkBufferCopy p{0, kRbOut, kOutBytes};
            vkCmdCopyBuffer(cmd, g.out.buffer, s.readback.buffer, 1, &p);
            if (uses3d) {
                VkBufferCopy t{0, kRb3d, kR3dOutBytes};
                vkCmdCopyBuffer(cmd, g.r3d_out.buffer, s.readback.buffer, 1, &t);
            }
            if (in.capture) {
                VkBufferCopy v{0, kRbVram, video::kVramBytes};
                vkCmdCopyBuffer(cmd, g.vram.buffer, s.readback.buffer, 1, &v);
            }
        }
    }
    if (g.ring) {
        // The screens go to the presenter's ring (graphics/present_ring.h): top and bottom, the first two thirds of the output buffer.
        g.claim = g.ring->claim(kWaitMs);
        g.claimed = true;
        VkBufferCopy c{0, 0, PresentRing::kBytes};
        vkCmdCopyBuffer(cmd, g.out.buffer, g.claim.buffer, 1, &c);
        if (scale > 1) {
            VkBufferCopy h{0, PresentRing::kBytes, PresentRing::scaled_bytes(scale)};
            vkCmdCopyBuffer(cmd, g.hi_screens.buffer, g.claim.buffer, 1, &h);
        }
    }
    host_barrier(cmd);
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    g.submit(s);
    if (g.claimed) {
        g.ring->publish(g.claim, frame, scale);
        g.claimed = false;
    }
    ++g.frames;

    if (out) {
        g.collect(g.slots[g.next_slot], result);
        g.collect(s, result);
        const FrameResult& mine = result.frames[result.count - 1];
        std::memset(out->vram_pages_read, 0, sizeof out->vram_pages_read);
        const u8* rb = static_cast<const u8*>(s.readback.mapped);
        out->problems.clear();
        out->flags = mine.flags;
        out->sprite_limit_lines[0] = mine.sprite_limit_lines[0];
        out->sprite_limit_lines[1] = mine.sprite_limit_lines[1];
        for (int e = 0; e < 2; ++e) std::memcpy(out->screen[e].data(), rb + kRbOut + e * kScreenWords * 4, kScreenWords * 4);
        std::memcpy(out->pre_brightness.data(), rb + kRbOut + 2 * kScreenWords * 4, kScreenWords * 4);
        if (uses3d) out->render3d.assign(reinterpret_cast<const u32*>(rb + kRb3d), reinterpret_cast<const u32*>(rb + kRb3d) + kR3dOutBytes / 4);
        else out->render3d.clear();
        if (in.capture) out->vram_after_capture.assign(rb + kRbVram, rb + kRbVram + video::kVramBytes);
        else out->vram_after_capture.clear();
        for (u32 bit = 1; bit; bit <<= 1)
            if (out->flags & bit) out->problems.push_back(video::flag_text(bit));
        ++g.readbacks;
    }
    result.cpu_seconds = seconds_since(t0);
    g.cpu_total += result.cpu_seconds;
    if (g.cpu_ms.size() < g.cpu_ms.capacity()) g.cpu_ms.push_back(static_cast<float>(result.cpu_seconds * 1e3));
    return result;
}

void GpuComposer::set_present_ring(PresentRing* ring) { impl_->ring = ring; }

void GpuComposer::Impl::copy_out(const Buffer& from, VkDeviceSize offset, VkDeviceSize size, const Buffer& to, const char* what) {
    VkCommandBuffer cmd = util_cmd;
    vk_check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    full_barrier(cmd);
    VkBufferCopy c{offset, 0, size};
    vkCmdCopyBuffer(cmd, from.buffer, to.buffer, 1, &c);
    host_barrier(cmd);
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkResult submitted;
    {
        QueueGuard lock(QueueUser::composer);
        submitted = vkQueueSubmit(vk().queue, 1, &si, util_fence);
    }
    vk_check(submitted, "vkQueueSubmit");
    vk_wait_fence(util_fence, kWaitMs, what);
    vk_check(vkResetFences(vk().device, 1, &util_fence), "vkResetFences");
    vk_check(vmaInvalidateAllocation(vk().vma, to.allocation, 0, VK_WHOLE_SIZE), "vmaInvalidateAllocation");
}

void GpuComposer::read_vram(u32 offset, u32 size, u8* destination) {
    Impl& g = *impl_;
    if (static_cast<u64>(offset) + size > video::kVramBytes) fail("read_vram: 0x{:x}+0x{:x} is outside VRAM", offset, size);
    if (!size) return;
    if (!destination) fail("read_vram: missing destination");
    g.copy_out(g.vram, offset, size, g.util_readback, "reading back VRAM");
    std::memcpy(destination, g.util_readback.mapped, size);
}

u32 GpuComposer::read_finer_screens(std::vector<u32>& screens) {
    Impl& g = *impl_;
    screens.clear();
    if (g.last_scale == 1) return 1;
    const VkDeviceSize bytes = PresentRing::scaled_bytes(g.last_scale);
    Buffer host = create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferKind::readback, "finer screens readback");
    try {
        g.copy_out(g.hi_screens, 0, bytes, host, "reading back the finer screens");
        const u32* words = static_cast<const u32*>(host.mapped);
        screens.assign(words, words + bytes / 4);
    } catch (...) {
        destroy_buffer(host);
        throw;
    }
    destroy_buffer(host);
    return g.last_scale;
}

void GpuComposer::write_vram(u32 offset, u32 size, const u8* source) {
    Impl& g = *impl_;
    if (static_cast<u64>(offset) + size > video::kVramBytes) fail("write_vram: 0x{:x}+0x{:x} is outside VRAM", offset, size);
    if (!size) return;
    if (!source) fail("write_vram: missing source");
    std::memcpy(g.util_upload.mapped, source, size);
    vk_check(vmaFlushAllocation(vk().vma, g.util_upload.allocation, 0, VK_WHOLE_SIZE), "vmaFlushAllocation");
    VkCommandBuffer cmd = g.util_cmd;
    vk_check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    full_barrier(cmd);
    VkBufferCopy c{0, offset, size};
    vkCmdCopyBuffer(cmd, g.util_upload.buffer, g.vram.buffer, 1, &c);
    full_barrier(cmd);
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkResult submitted;
    {
        QueueGuard lock(QueueUser::composer);
        submitted = vkQueueSubmit(vk().queue, 1, &si, g.util_fence);
    }
    vk_check(submitted, "vkQueueSubmit");
    vk_wait_fence(g.util_fence, kWaitMs, "writing VRAM");
    vk_check(vkResetFences(vk().device, 1, &g.util_fence), "vkResetFences");
}

bool GpuComposer::mirror_equals(const u8* vram, u32& first_difference) {
    std::vector<u8> mirror(video::kVramBytes);
    read_vram(0, video::kVramBytes, mirror.data());
    for (u32 i = 0; i < video::kVramBytes; ++i)
        if (mirror[i] != vram[i]) {
            first_difference = i;
            return false;
        }
    return true;
}

void GpuComposer::report(JsonWriter& json) const {
    const Impl& g = *impl_;
    vk_report(json);
    json.key("gpu_composer").begin_object();
    json.field("frames", g.frames).field("frames_read_back", g.readbacks).field("full_vram_uploads", g.full_uploads).field("vram_pages_uploaded", g.pages_uploaded).field("vram_bytes_uploaded", g.bytes_uploaded)
        .field("captures", g.captures).field("palette_versions_uploaded", g.palette_versions_uploaded).field("oam_versions_uploaded", g.oam_versions_uploaded);
    json.key("cpu_ms_per_frame").begin_object().field("mean", g.frames ? g.cpu_total * 1e3 / static_cast<double>(g.frames) : 0.0).field("median", percentile(g.cpu_ms, 0.5)).field("p99", percentile(g.cpu_ms, 0.99)).end_object();
    json.key("gpu_3d").begin_object().field("frames_with_3d", g.frames_3d_submitted).field("polygon_list_uploads", g.polygon_uploads).field("polygons_in_all_frames", g.polygons_drawn).field("most_polygons_in_a_frame", g.polygons_max)
        .field("frames_timed", g.frames_3d).field("gpu_ms_median", percentile(g.gpu3d_ms, 0.5)).field("gpu_ms_p99", percentile(g.gpu3d_ms, 0.99)).field("gpu_ms_max", percentile(g.gpu3d_ms, 1.0)).end_object();
    json.key("gpu_ms_per_frame").begin_object().field("frames_timed", g.gpu_timed).field("mean", g.gpu_timed ? g.gpu_total * 1e3 / static_cast<double>(g.gpu_timed) : 0.0).field("median", percentile(g.gpu_ms, 0.5))
        .field("p99", percentile(g.gpu_ms, 0.99)).end_object();
    json.end_object();
}

}  // namespace ndogs
