#include "install/decompress.h"

namespace ndogs {

std::vector<u8> blz_decompress(std::span<const u8> packed) {
    if (packed.size() < 8) fail("BLZ image of {} bytes is too short for its footer", packed.size());
    const u32 growth = load<u32>(packed, packed.size() - 4);
    if (growth == 0) return {packed.begin(), packed.end() - 8};
    const u32 lengths = load<u32>(packed, packed.size() - 8);
    const size_t footer = lengths >> 24;
    const size_t encoded = lengths & 0xFFFFFF;
    if (footer < 8 || footer > encoded || encoded > packed.size())
        fail("BLZ footer is inconsistent (footer {}, packed {}, image {})", footer, encoded, packed.size());

    std::vector<u8> out(packed.size() + growth);
    std::copy(packed.begin(), packed.end(), out.begin());
    size_t src = packed.size() - footer;  // read position, moving down
    size_t dst = out.size();              // write position, moving down
    const size_t stop = packed.size() - encoded;
    while (src > stop) {
        const u8 flags = packed[--src];
        for (int bit = 7; bit >= 0 && src > stop; --bit) {
            if (!((flags >> bit) & 1)) {
                if (dst == 0) fail("BLZ literal writes below the image");
                out[--dst] = packed[--src];
                continue;
            }
            if (src < stop + 2) fail("BLZ match is cut off at 0x{:x}", src);
            const u8 high = packed[--src];
            const u8 low = packed[--src];
            const size_t count = (high >> 4) + 3;
            const size_t distance = ((static_cast<size_t>(high & 0xF) << 8) | low) + 3;
            if (count > dst || dst + distance > out.size()) fail("BLZ match at 0x{:x} reaches outside the image", src);
            for (size_t i = 0; i < count; ++i) {
                --dst;
                out[dst] = out[dst + distance];
            }
        }
    }
    if (dst < stop) fail("BLZ output overlaps the stored prefix");
    if (dst != stop) fail("BLZ stream ended {} bytes short of its prefix", dst - stop);
    return out;
}

std::vector<u8> lz77_decompress(std::span<const u8> packed, size_t* consumed) {
    if (packed.size() < 4 || packed[0] != 0x10) fail("not an LZ77 (0x10) stream");
    const size_t size = load<u32>(packed, 0) >> 8;
    std::vector<u8> out;
    out.reserve(size);
    size_t src = 4;
    while (out.size() < size) {
        if (src >= packed.size()) fail("LZ77 stream ends at 0x{:x} with {} of {} bytes unpacked", src, out.size(), size);
        const u8 flags = packed[src++];
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (!((flags >> bit) & 1)) {
                if (src >= packed.size()) fail("LZ77 literal past the end at 0x{:x}", src);
                out.push_back(packed[src++]);
                continue;
            }
            if (src + 2 > packed.size()) fail("LZ77 match past the end at 0x{:x}", src);
            const u8 high = packed[src++];
            const u8 low = packed[src++];
            const size_t count = (high >> 4) + 3;
            const size_t distance = ((static_cast<size_t>(high & 0xF) << 8) | low) + 1;
            if (distance > out.size()) fail("LZ77 match at 0x{:x} reaches before the start", src - 2);
            for (size_t i = 0; i < count && out.size() < size; ++i) out.push_back(out[out.size() - distance]);
        }
    }
    if (consumed) *consumed = src;
    return out;
}

bool looks_like_lz77(std::span<const u8> data) {
    if (data.size() < 8 || data[0] != 0x10) return false;
    const size_t size = load<u32>(data, 0) >> 8;
    if (size == 0 || size < data.size() / 2 || size > 64 * data.size()) return false;
    try {
        size_t consumed = 0;
        lz77_decompress(data, &consumed);
        return data.size() - consumed < 4 || std::all_of(data.begin() + static_cast<ptrdiff_t>(consumed), data.end(), [](u8 b) { return b == 0; });
    } catch (const Failure&) {
        return false;
    }
}

}  // namespace ndogs
