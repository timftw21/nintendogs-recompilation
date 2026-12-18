// stb_image and stb_image_write (third_party/stb) implemented in one translation unit.

#include "graphics/png.h"

#include <cstring>
#include <limits>
#include <memory>

#include "common/file.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_WRITE_NO_STDIO
#include <stb_image.h>
#include <stb_image_write.h>

namespace ndogs {

namespace {
void collect(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<u8>*>(context);
    const u8* p = static_cast<const u8*>(data);
    out->insert(out->end(), p, p + size);
}
}  // namespace

void write_png(const std::filesystem::path& file, u32 width, u32 height, const u32* rgba) {
    // stb uses signed int sizes, including one filter byte per scanline.
    if (!rgba || !width || !height || width * 4ull + 1 > std::numeric_limits<int>::max() / height)
        fail("invalid PNG pixels or dimensions ({} x {})", width, height);
    std::vector<u8> bytes;
    if (!stbi_write_png_to_func(collect, &bytes, static_cast<int>(width), static_cast<int>(height), 4, rgba, static_cast<int>(width * 4))) fail("could not encode {} as PNG", display(file));
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
    write_file(file, bytes);
}

bool read_png(const std::filesystem::path& file, u32& width, u32& height, std::vector<u32>& rgba) {
    std::vector<u8> bytes;
    try {
        const auto size = std::filesystem::file_size(file);
        if (!size || size > std::numeric_limits<int>::max()) return false;
        bytes = read_file(file);
    } catch (...) {
        return false;
    }
    int w = 0, h = 0, n = 0;
    if (bytes.empty() || bytes.size() > std::numeric_limits<int>::max()) return false;
    std::unique_ptr<u8, decltype(&stbi_image_free)> pixels(stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4), stbi_image_free);
    if (!pixels) return false;
    width = static_cast<u32>(w), height = static_cast<u32>(h);
    rgba.resize(static_cast<size_t>(w) * h);
    std::memcpy(rgba.data(), pixels.get(), rgba.size() * 4);
    return true;
}

}  // namespace ndogs
