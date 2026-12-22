#pragma once
// The GPU composer for the 2D engines (DESIGN.txt section 4): VRAM, palette and OAM mirrored in GPU buffers, a sprite pre-pass and one compute pass per frame that composes every
// line of both engines exactly, and display capture as a compute pass that writes into the mirror. Offscreen: no surface, no swapchain. Every pipeline, descriptor and buffer is created
// by the constructor; a frame only records and submits commands.

#include <memory>
#include <string>
#include <vector>

#include "common/json.h"
#include "video/types.h"

namespace ndogs {

struct GpuOptions {
    bool validation = false;   // --vk-validation
    u32 max_scale = 1;         // the largest internal resolution the composer prepares for (play: graphics/present_ring.h kMaxScale; the tool renders natively)
    u32 scale = 1;             // the internal resolution without a present ring (run --scale, a benchmark); with one, the ring's request decides
};

// Where a Vulkan failure or a GPU wait that timed out goes: the machine installs a hook that ends the run with a stop report naming the last dispatches; without one (a tool that
// replays a frame) the failure is thrown as Failure.
void gpu_set_stop_hook(void (*hook)(const std::string& text));

class GpuComposer {
public:
    explicit GpuComposer(const GpuOptions& options);
    ~GpuComposer();
    GpuComposer(const GpuComposer&) = delete;
    GpuComposer& operator=(const GpuComposer&) = delete;

    struct FrameResult {
        u64 collected_frame = 0;
        u32 flags = 0;                  // video::Flag bits the composition raised on that frame (data-dependent problems)
        u32 sprite_limit_lines[2] = {};
        double gpu_seconds = 0;         // the GPU time of that frame's passes
        double gpu3d_seconds = 0;       // of which the 3D engine's three passes
    };
    struct Result {
        double cpu_seconds = 0;
        // A synchronous readback can retire both outstanding frames as well as the current one.
        FrameResult frames[3];
        u32 count = 0;
    };
    // Collect outstanding diagnostics in submission order, including the last frames of a run.
    Result finish();
    // Composes one frame (`frame` names it in diagnostics). `dirty_pages`: the 4 KiB pages of in.vram_data() that differ from what the mirror holds (the first call uploads everything).
    // The frame must have no video::frame_problems. With `out`, waits (with a time limit) and reads back the screens, the composed engine A before brightness and, after a capture,
    // the whole VRAM array.
    Result render(const video::FrameInput& in, u64 frame, const std::vector<u32>& dirty_pages, video::FrameOutput* out);
    // Waits for everything submitted and copies bytes of the mirrored VRAM out (after a capture the guest's copy of those bytes is stale: system/video_system.cpp syncs it).
    void read_vram(u32 offset, u32 size, u8* destination);
    // The last frame's two screens at its internal resolution, as the present ring carries them (top, then bottom), into `screens`; returns that resolution (1: the frame was native, nothing is
    // read). Waits: for the checks (graphics/scale_tests.h).
    u32 read_finer_screens(std::vector<u32>& screens);
    // The mirror equals `vram` byte for byte (a check, not a steady-state operation).
    bool mirror_equals(const u8* vram, u32& first_difference);
    // Overwrites the mirror's `size` bytes at `offset` from `source` and waits (a tool path: the machine uploads through render()).
    void write_vram(u32 offset, u32 size, const u8* source);
    void report(JsonWriter& json) const;
    // Where the screens of every composed frame go for presentation (graphics/present_ring.h): each frame's command buffer copies them into a ring slot and its submit signals the ring's
    // timeline. Set before the first frame; the ring must outlive the composer.
    void set_present_ring(class PresentRing* ring);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ndogs
