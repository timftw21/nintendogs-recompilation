#pragma once
// PNG output for screenshots (stb_image_write) and reading for the reference comparison of step 4 phase 3 (stb_image).

#include <filesystem>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

// Writes an 8-bit RGBA image (R in the low byte of each u32) as a PNG.
void write_png(const std::filesystem::path& file, u32 width, u32 height, const u32* rgba);
// Reads a PNG or any stb_image format into RGBA8 (R in the low byte); false if it cannot be read.
bool read_png(const std::filesystem::path& file, u32& width, u32& height, std::vector<u32>& rgba);

}  // namespace ndogs
