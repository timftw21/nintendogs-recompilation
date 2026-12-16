#pragma once
// The SDL3 recording backend of MicCapture (ui/mic_capture.h): an audio stream on the default recording device (or the first whose name contains the setting), mono float, converted by SDL to the
// rate asked. The stream's callback runs on SDL's recording thread and hands what it got to `deliver` from a stack buffer: no allocation, lock or log of ours.

#include <memory>

#include "ui/mic_capture.h"

namespace ndogs {

std::unique_ptr<MicBackend> make_sdl_mic_backend();

}  // namespace ndogs
