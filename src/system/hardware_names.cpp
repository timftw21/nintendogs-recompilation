#include "system/hardware_names.h"

namespace ndogs {

namespace {

struct Entry {
    u32 address;
    u8 size;
    std::string_view name;
};

// Registers both CPUs have at the same address.
constexpr Entry kCommon[] = {
    {0x04000004, 2, "DISPSTAT"}, {0x04000006, 2, "VCOUNT"},
    {0x040000B0, 4, "DMA0SAD"}, {0x040000B4, 4, "DMA0DAD"}, {0x040000B8, 4, "DMA0CNT"},
    {0x040000BC, 4, "DMA1SAD"}, {0x040000C0, 4, "DMA1DAD"}, {0x040000C4, 4, "DMA1CNT"},
    {0x040000C8, 4, "DMA2SAD"}, {0x040000CC, 4, "DMA2DAD"}, {0x040000D0, 4, "DMA2CNT"},
    {0x040000D4, 4, "DMA3SAD"}, {0x040000D8, 4, "DMA3DAD"}, {0x040000DC, 4, "DMA3CNT"},
    {0x04000100, 2, "TM0CNT_L"}, {0x04000102, 2, "TM0CNT_H"}, {0x04000104, 2, "TM1CNT_L"}, {0x04000106, 2, "TM1CNT_H"},
    {0x04000108, 2, "TM2CNT_L"}, {0x0400010A, 2, "TM2CNT_H"}, {0x0400010C, 2, "TM3CNT_L"}, {0x0400010E, 2, "TM3CNT_H"},
    {0x04000130, 2, "KEYINPUT"}, {0x04000132, 2, "KEYCNT"},
    {0x04000180, 4, "IPCSYNC"}, {0x04000184, 4, "IPCFIFOCNT"}, {0x04000188, 4, "IPCFIFOSEND"},
    {0x040001A0, 2, "AUXSPICNT"}, {0x040001A2, 2, "AUXSPIDATA"}, {0x040001A4, 4, "ROMCTRL"}, {0x040001A8, 8, "CARDCMD"},
    {0x040001B0, 4, "ENCSEED0_L"}, {0x040001B4, 4, "ENCSEED1_L"}, {0x040001B8, 2, "ENCSEED0_H"}, {0x040001BA, 2, "ENCSEED1_H"},
    {0x04000208, 4, "IME"}, {0x04000210, 4, "IE"}, {0x04000214, 4, "IF"},
    {0x04000300, 1, "POSTFLG"},
    {0x04100000, 4, "IPCFIFORECV"}, {0x04100010, 4, "CARDDATA"},
};

// 2D engine registers, at 0x04000000 for engine A and 0x04001000 for engine B.
constexpr Entry kEngine[] = {
    {0x00, 4, "DISPCNT"}, {0x08, 2, "BG0CNT"}, {0x0A, 2, "BG1CNT"}, {0x0C, 2, "BG2CNT"}, {0x0E, 2, "BG3CNT"},
    {0x10, 2, "BG0HOFS"}, {0x12, 2, "BG0VOFS"}, {0x14, 2, "BG1HOFS"}, {0x16, 2, "BG1VOFS"},
    {0x18, 2, "BG2HOFS"}, {0x1A, 2, "BG2VOFS"}, {0x1C, 2, "BG3HOFS"}, {0x1E, 2, "BG3VOFS"},
    {0x20, 2, "BG2PA"}, {0x22, 2, "BG2PB"}, {0x24, 2, "BG2PC"}, {0x26, 2, "BG2PD"}, {0x28, 4, "BG2X"}, {0x2C, 4, "BG2Y"},
    {0x30, 2, "BG3PA"}, {0x32, 2, "BG3PB"}, {0x34, 2, "BG3PC"}, {0x36, 2, "BG3PD"}, {0x38, 4, "BG3X"}, {0x3C, 4, "BG3Y"},
    {0x40, 2, "WIN0H"}, {0x42, 2, "WIN1H"}, {0x44, 2, "WIN0V"}, {0x46, 2, "WIN1V"}, {0x48, 2, "WININ"}, {0x4A, 2, "WINOUT"},
    {0x4C, 2, "MOSAIC"}, {0x50, 2, "BLDCNT"}, {0x52, 2, "BLDALPHA"}, {0x54, 2, "BLDY"}, {0x6C, 2, "MASTER_BRIGHT"},
};

constexpr Entry kArm9[] = {
    {0x04000060, 2, "DISP3DCNT"}, {0x04000064, 4, "DISPCAPCNT"}, {0x04000068, 4, "DISP_MMEM_FIFO"},
    {0x040000E0, 4, "DMA0FILL"}, {0x040000E4, 4, "DMA1FILL"}, {0x040000E8, 4, "DMA2FILL"}, {0x040000EC, 4, "DMA3FILL"},
    {0x04000204, 2, "EXMEMCNT"},
    {0x04000240, 1, "VRAMCNT_A"}, {0x04000241, 1, "VRAMCNT_B"}, {0x04000242, 1, "VRAMCNT_C"}, {0x04000243, 1, "VRAMCNT_D"},
    {0x04000244, 1, "VRAMCNT_E"}, {0x04000245, 1, "VRAMCNT_F"}, {0x04000246, 1, "VRAMCNT_G"}, {0x04000247, 1, "WRAMCNT"},
    {0x04000248, 1, "VRAMCNT_H"}, {0x04000249, 1, "VRAMCNT_I"},
    {0x04000280, 4, "DIVCNT"}, {0x04000290, 8, "DIV_NUMER"}, {0x04000298, 8, "DIV_DENOM"}, {0x040002A0, 8, "DIV_RESULT"},
    {0x040002A8, 8, "DIVREM_RESULT"}, {0x040002B0, 4, "SQRTCNT"}, {0x040002B4, 4, "SQRT_RESULT"}, {0x040002B8, 8, "SQRT_PARAM"},
    {0x04000304, 2, "POWCNT1"},
    {0x04000320, 1, "RDLINES_COUNT"}, {0x04000330, 16, "EDGE_COLOR"}, {0x04000340, 1, "ALPHA_TEST_REF"},
    {0x04000350, 4, "CLEAR_COLOR"}, {0x04000354, 2, "CLEAR_DEPTH"}, {0x04000356, 2, "CLRIMAGE_OFFSET"},
    {0x04000358, 4, "FOG_COLOR"}, {0x0400035C, 2, "FOG_OFFSET"}, {0x04000360, 32, "FOG_TABLE"}, {0x04000380, 64, "TOON_TABLE"},
    {0x04000400, 64, "GXFIFO"},
    {0x04000440, 4, "MTX_MODE"}, {0x04000444, 4, "MTX_PUSH"}, {0x04000448, 4, "MTX_POP"}, {0x0400044C, 4, "MTX_STORE"},
    {0x04000450, 4, "MTX_RESTORE"}, {0x04000454, 4, "MTX_IDENTITY"}, {0x04000458, 4, "MTX_LOAD_4x4"}, {0x0400045C, 4, "MTX_LOAD_4x3"},
    {0x04000460, 4, "MTX_MULT_4x4"}, {0x04000464, 4, "MTX_MULT_4x3"}, {0x04000468, 4, "MTX_MULT_3x3"}, {0x0400046C, 4, "MTX_SCALE"},
    {0x04000470, 4, "MTX_TRANS"}, {0x04000480, 4, "COLOR"}, {0x04000484, 4, "NORMAL"}, {0x04000488, 4, "TEXCOORD"},
    {0x0400048C, 4, "VTX_16"}, {0x04000490, 4, "VTX_10"}, {0x04000494, 4, "VTX_XY"}, {0x04000498, 4, "VTX_XZ"},
    {0x0400049C, 4, "VTX_YZ"}, {0x040004A0, 4, "VTX_DIFF"}, {0x040004A4, 4, "POLYGON_ATTR"}, {0x040004A8, 4, "TEXIMAGE_PARAM"},
    {0x040004AC, 4, "PLTT_BASE"}, {0x040004C0, 4, "DIF_AMB"}, {0x040004C4, 4, "SPE_EMI"}, {0x040004C8, 4, "LIGHT_VECTOR"},
    {0x040004CC, 4, "LIGHT_COLOR"}, {0x040004D0, 4, "SHININESS"}, {0x04000500, 4, "BEGIN_VTXS"}, {0x04000504, 4, "END_VTXS"},
    {0x04000540, 4, "SWAP_BUFFERS"}, {0x04000580, 4, "VIEWPORT"}, {0x040005C0, 4, "BOX_TEST"}, {0x040005C4, 4, "POS_TEST"},
    {0x040005C8, 4, "VEC_TEST"}, {0x04000600, 4, "GXSTAT"}, {0x04000604, 4, "RAM_COUNT"}, {0x04000610, 2, "DISP_1DOT_DEPTH"},
    {0x04000620, 16, "POS_RESULT"}, {0x04000630, 8, "VEC_RESULT"}, {0x04000640, 64, "CLIPMTX_RESULT"}, {0x04000680, 36, "VECMTX_RESULT"},
};

constexpr Entry kArm7[] = {
    {0x04000120, 4, "SIODATA32"}, {0x04000128, 4, "SIOCNT"}, {0x04000134, 2, "RCNT"}, {0x04000136, 2, "EXTKEYIN"}, {0x04000138, 1, "RTC"},
    {0x040001C0, 2, "SPICNT"}, {0x040001C2, 2, "SPIDATA"},
    {0x04000204, 2, "EXMEMSTAT"}, {0x04000206, 2, "WIFIWAITCNT"},
    {0x04000240, 1, "VRAMSTAT"}, {0x04000241, 1, "WRAMSTAT"},
    {0x04000301, 1, "HALTCNT"}, {0x04000304, 2, "POWCNT2"}, {0x04000308, 4, "BIOSPROT"},
    {0x04000500, 2, "SOUNDCNT"}, {0x04000504, 2, "SOUNDBIAS"}, {0x04000508, 1, "SNDCAP0CNT"}, {0x04000509, 1, "SNDCAP1CNT"},
    {0x04000510, 4, "SNDCAP0DAD"}, {0x04000514, 2, "SNDCAP0LEN"}, {0x04000518, 4, "SNDCAP1DAD"}, {0x0400051C, 2, "SNDCAP1LEN"},
};

constexpr std::string_view kSoundChannel[16] = {"SOUND0", "SOUND1", "SOUND2", "SOUND3", "SOUND4", "SOUND5", "SOUND6", "SOUND7",
                                                "SOUND8", "SOUND9", "SOUND10", "SOUND11", "SOUND12", "SOUND13", "SOUND14", "SOUND15"};

template <size_t N>
const Entry* find(const Entry (&table)[N], u32 address, u32 base = 0) {
    for (const Entry& e : table)
        if (address >= base + e.address && address < base + e.address + e.size) return &e;
    return nullptr;
}

}  // namespace

IoRegister io_register(Cpu cpu, u32 address) {
    IoRegister r;
    auto take = [&](const Entry* e, u32 base) {
        r.address = base + e->address;
        r.size = e->size;
        r.name = e->name;
        r.offset = address - r.address;
    };
    if (const Entry* e = find(kCommon, address)) {
        take(e, 0);
        return r;
    }
    if (cpu == Cpu::arm9) {
        if (const Entry* e = find(kArm9, address)) take(e, 0);
        else if (const Entry* e = find(kEngine, address, 0x04000000)) take(e, 0x04000000);
        else if (const Entry* e = find(kEngine, address, 0x04001000)) take(e, 0x04001000);
    } else {
        if (const Entry* e = find(kArm7, address)) take(e, 0);
    }
    return r;
}

std::string io_register_label(Cpu cpu, u32 address) {
    if (cpu == Cpu::arm7 && address >= 0x04000400 && address < 0x04000500) {
        static constexpr std::string_view kField[] = {"CNT", "CNT", "CNT", "CNT", "SAD", "SAD", "SAD", "SAD", "TMR", "TMR", "PNT", "PNT", "LEN", "LEN", "LEN", "LEN"};
        static constexpr u32 kFieldStart[] = {0, 0, 0, 0, 4, 4, 4, 4, 8, 8, 10, 10, 12, 12, 12, 12};
        const u32 channel = (address - 0x04000400) / 16, at = (address - 0x04000400) % 16;
        const u32 extra = at - kFieldStart[at];
        return std::format("{}{}{}", kSoundChannel[channel], kField[at], extra ? std::format("+{}", extra) : std::string{});
    }
    if (cpu == Cpu::arm7 && address >= 0x04800000 && address < 0x05000000) {
        const u32 offset = (address - 0x04800000) & 0xFFFF;
        if (offset >= 0x4000 && offset < 0x6000) return std::format("WIFI_RAM+0x{:04x}", offset - 0x4000);
        return std::format("WIFI+0x{:04x}", offset);
    }
    const IoRegister r = io_register(cpu, address);
    if (r.name.empty()) return "?";
    const bool engine_b = cpu == Cpu::arm9 && r.address >= 0x04001000 && r.address < 0x04002000;
    std::string label(r.name);
    if (engine_b) label += "_B";
    if (r.offset) label += std::format("+{}", r.offset);
    return label;
}

std::string_view swi_name(Cpu cpu, u32 number) {
    switch (number) {
        case 0x00: return "SoftReset";
        case 0x03: return "WaitByLoop";
        case 0x04: return "IntrWait";
        case 0x05: return "VBlankIntrWait";
        case 0x06: return "Halt";
        case 0x07: return cpu == Cpu::arm7 ? "Sleep" : "";
        case 0x08: return cpu == Cpu::arm7 ? "SoundBias" : "";
        case 0x09: return "Div";
        case 0x0B: return "CpuSet";
        case 0x0C: return "CpuFastSet";
        case 0x0D: return "Sqrt";
        case 0x0E: return "GetCRC16";
        case 0x0F: return "IsDebugger";
        case 0x10: return "BitUnPack";
        case 0x11: return "LZ77UnCompReadNormalWrite8bit";
        case 0x12: return "LZ77UnCompReadByCallbackWrite16bit";
        case 0x13: return "HuffUnCompReadByCallback";
        case 0x14: return "RLUnCompReadNormalWrite8bit";
        case 0x15: return "RLUnCompReadByCallbackWrite16bit";
        case 0x16: return cpu == Cpu::arm9 ? "Diff8bitUnFilterWrite8bit" : "";
        case 0x18: return cpu == Cpu::arm9 ? "Diff16bitUnFilter" : "";
        case 0x1A: return cpu == Cpu::arm7 ? "GetSineTable" : "";
        case 0x1B: return cpu == Cpu::arm7 ? "GetPitchTable" : "";
        case 0x1C: return cpu == Cpu::arm7 ? "GetVolumeTable" : "";
        case 0x1D: return cpu == Cpu::arm7 ? "GetBootProcs" : "";
        case 0x1F: return "CustomPost";
        case kSemihosting: return "semihosting";
        default: return "";
    }
}

std::string_view semihosting_operation(u32 r0) {
    switch (r0) {
        case 0x03: return "SYS_WRITEC";
        case 0x07: return "SYS_READC";
        case 0x18: return "SYS_EXIT";
        default: return "";
    }
}

std::string_view memory_region(Cpu cpu, u32 address) {
    if (cpu == Cpu::arm9) {
        if (address >= 0x027C0000 && address < 0x027C4000) return "DTCM";  // where this build's CP15 setup places it
        if (address < 0x02000000) return "ITCM";
        if (address < 0x03000000) return "main RAM";
        if (address < 0x04000000) return "shared WRAM";
        if (address < 0x05000000) return "I/O";
        if (address < 0x06000000) return "palettes";
        if (address < 0x07000000) return "VRAM";
        if (address < 0x08000000) return "OAM";
        if (address < 0x0A000000) return "GBA slot ROM";
        if (address < 0x0B000000) return "GBA slot RAM";
        if (address >= 0xFFFF0000) return "BIOS";
        return "unmapped";
    }
    if (address < 0x00004000) return "BIOS";
    if (address < 0x02000000) return "unmapped";
    if (address < 0x03000000) return "main RAM";
    if (address < 0x03800000) return "shared WRAM";
    if (address < 0x04000000) return "ARM7 WRAM";
    if (address < 0x04800000) return "I/O";
    if (address < 0x05000000) return "wireless";
    if (address >= 0x06000000 && address < 0x07000000) return "VRAM";
    if (address >= 0x08000000 && address < 0x0B000000) return "GBA slot";
    return "unmapped";
}

}  // namespace ndogs
