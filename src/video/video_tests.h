#pragma once
// Known-answer tests of the 2D pipeline (DESIGN.txt section 8, step 4): each case builds a frame by hand, from GBATEK's description of one hardware rule, and states the pixels
// (or captured bytes) that rule gives, computed here by hand and never by the code under test. The same cases run through the CPU reference (`selftest`) and through the GPU
// composer (`gx --check`), so each composer is held to the hardware's rules separately and then to each other.

#include <functional>
#include <string>
#include <vector>

#include "common/selftest.h"
#include "video/types.h"

namespace ndogs::video {

using VideoRenderer = std::function<void(const FrameInput&, FrameOutput&)>;

// Runs every case through `render`; each is reported to `check` as "<what> [<renderer>]".
void video_known_answer_tests(const std::string& renderer, const VideoRenderer& render, const CheckFn& check);
// The cases the shared front end (video/frontend.cpp: page maps, effective scanlines, affine reference points, window latches) is held to: they need no renderer.
void video_frontend_tests(const CheckFn& check);
// The number of cases (for reports).
size_t video_known_answer_count();

// Runs every case through both renderers and reports whether they agree bit for bit (pixels, the pre-brightness screen, captured VRAM, flags) and whether the check itself can see a
// difference (a deliberately changed copy of each output must be reported). Returns the cases that disagree, empty when all agree.
std::vector<std::string> video_renderer_agreement(const VideoRenderer& a, const VideoRenderer& b, u32& cases, bool& check_detects_differences);

}  // namespace ndogs::video
