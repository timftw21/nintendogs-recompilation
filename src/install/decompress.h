#pragma once
// The two compression formats step 1 meets in the ROM:
// - BLZ, the backwards LZ that packs the ARM9 binary and its overlays: the
//   stream is read from the end, and a footer gives the packed length, the
//   footer length and how much the image grows;
// - LZ77 type 0x10, the BIOS format (header byte 0x10, 24-bit size), which the
//   game's assets use.
// Both are bounds-checked: malformed input fails instead of reading or writing
// outside its buffers.

#include "common/bytes.h"

namespace ndogs {

// Unpacks a BLZ image whose last eight bytes are its footer. An image whose
// growth word is 0 is stored plain and returned without its footer.
std::vector<u8> blz_decompress(std::span<const u8> packed);

// Unpacks an LZ77 (0x10) stream; `consumed` receives the bytes read.
std::vector<u8> lz77_decompress(std::span<const u8> packed, size_t* consumed = nullptr);

// True when `data` is exactly one LZ77 (0x10) stream (with at most three bytes
// of padding) of a plausible size: how the asset census tells packed files.
bool looks_like_lz77(std::span<const u8> data);

}  // namespace ndogs
