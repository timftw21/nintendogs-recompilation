#pragma once
// The BIOS's SWIs, natively (DESIGN.txt section 3, GBATEK "BIOS Functions"). The BIOS is never dumped or translated: each routine the
// census finds (knowledge/swi_sites.tsv) is written from the documentation, and the tables the ARM7's sound routines read are derived and
// recorded in knowledge/bios_tables.tsv with how each value was established.

#include <functional>

#include "common/bytes.h"
#include "cpu/context.h"

namespace ndogs {

class Machine;

// The SWI `number` (the BIOS function: the comment field's top byte in ARM state, its low byte in Thumb) on the context's CPU. Returns when
// the routine is done (a halt or wait has then ended); stops for a SWI nothing implements (or records it and goes on in a survey run).
void bios_swi(Machine& m, Context& c, u32 number, u32 comment, u32 pc);

// ---- the pure parts, for the known-answer selftests ------------------------------------------------------------------------------------
// GetCRC16 (SWI 0Eh): CRC-16 with the polynomial 0xA001 (reflected 0x8005) over `bytes`, starting from `initial`.
u16 bios_crc16(u16 initial, std::span<const u8> bytes);

// The LZ77 decoder of SWI 11h/12h, fed one byte at a time by `next` and delivering the output as it forms: the header word first
// (type 1, the size in bits 8-31), then flag bytes and blocks. Returns the decompressed size, or -1 for a header that is not LZ77 data.
// Displacement 0 (a copy from the byte just written) is refused by the 16-bit-write variants (GBATEK warns they misread it): returns -2.
s32 bios_lz77(u32 header, const std::function<u8()>& next, std::vector<u8>& out, bool sixteen_bit_writes);

// What the BIOS routine `number` of `cpu` (0 ARM9, 1 ARM7) is here: "implemented", "stops" (bound, but a table or a case is not established) or "missing".
std::string bios_status(int cpu, u32 number);

// GetSineTable (SWI 1Ah) and GetPitchTable (SWI 1Bh) entries; the index is range checked by the caller.
u16 bios_sine_entry(u32 index);    // 0..0x3F
u16 bios_pitch_entry(u32 index);   // 0..0x2FF
u8 bios_volume_entry(u32 index);   // GetVolumeTable (SWI 1Ch), 0..0x2D3
// The tables' bytes (0 sine, 1 pitch as little-endian halfwords, 2 volume), for the checksum selftests.
std::string bios_table_bytes(int which);

}  // namespace ndogs
