// The wireless hardware with an empty radio environment (DESIGN.txt section 3): the register file the ARM7's WM driver configures, the baseband and RF
// serial interfaces, the 8 KiB wifi RAM and the microsecond counter. Nothing is ever received and a transmit is not modelled: a register that
// starts one stops the run. GBATEK: "DS Wifi I/O Map", "DS Wifi Control", "DS Wifi Baseband Chip (BB)", "DS Wifi RF Chip".

#include "cpu/stop.h"
#include "system/devices.h"

namespace ndogs {

namespace {

struct WifiReg {
    u16 offset;       // from 0x04808000
    u16 mask;         // the bits that store (a read-only register: 0)
    u16 reset;
    const char* name;
};

// The registers the driver configures that behave as plain storage (GBATEK, DS Wifi I/O Map, R/W). The masks are GBATEK's where it gives one and 0xFFFF
// otherwise: the driver's own register test writes only patterns inside the masks it was written for, so a wider storage always passes it.
constexpr WifiReg kStored[] = {
    {0x006, 0x007F, 0x0000, "W_MODE_WEP"}, {0x008, 0xFFFF, 0x0000, "W_TXSTATCNT"}, {0x00A, 0xFFFF, 0x0000, "W_X_00Ah"}, {0x012, 0xFFFF, 0x0000, "W_IE"},
    {0x018, 0xFFFF, 0x0000, "W_MACADDR_0"}, {0x01A, 0xFFFF, 0x0000, "W_MACADDR_1"}, {0x01C, 0xFFFF, 0x0000, "W_MACADDR_2"},
    {0x020, 0xFFFF, 0x0000, "W_BSSID_0"}, {0x022, 0xFFFF, 0x0000, "W_BSSID_1"}, {0x024, 0xFFFF, 0x0000, "W_BSSID_2"},
    {0x028, 0x000F, 0x0000, "W_AID_LOW"}, {0x02A, 0x07FF, 0x0000, "W_AID_FULL"}, {0x02C, 0xFFFF, 0x0707, "W_TX_RETRYLIMIT"}, {0x030, 0xFFFF, 0x0000, "W_RXCNT"},
    {0x032, 0x8000, 0x0000, "W_WEP_CNT"}, {0x036, 0xFFFF, 0x0000, "W_POWER_US"}, {0x038, 0xFFFF, 0x0000, "W_POWER_TX"}, {0x048, 0xFFFF, 0x0000, "W_POWER_?"},
    {0x050, 0xFFFF, 0x4000, "W_RXBUF_BEGIN"}, {0x052, 0xFFFF, 0x4800, "W_RXBUF_END"}, {0x056, 0xFFFF, 0x0000, "W_RXBUF_WR_ADDR"}, {0x058, 0xFFFF, 0x0000, "W_RXBUF_RD_ADDR"},
    {0x05A, 0xFFFF, 0x0000, "W_RXBUF_READCSR"}, {0x05C, 0xFFFF, 0x0000, "W_RXBUF_COUNT"}, {0x062, 0xFFFF, 0x0000, "W_RXBUF_GAP"}, {0x064, 0xFFFF, 0x0000, "W_RXBUF_GAPDISP"},
    {0x068, 0xFFFF, 0x0000, "W_TXBUF_WR_ADDR"}, {0x06C, 0xFFFF, 0x0000, "W_TXBUF_COUNT"}, {0x074, 0xFFFF, 0x0000, "W_TXBUF_GAP"}, {0x076, 0xFFFF, 0x0000, "W_TXBUF_GAPDISP"},
    {0x080, 0xFFFF, 0x0000, "W_TXBUF_BEACON"}, {0x084, 0xFFFF, 0x0000, "W_TXBUF_TIM"}, {0x088, 0xFFFF, 0x0000, "W_LISTENCOUNT"}, {0x08C, 0xFFFF, 0x0000, "W_BEACONINT"},
    {0x08E, 0xFFFF, 0x0000, "W_LISTENINT"}, {0x090, 0xFFFF, 0x0000, "W_TXBUF_CMD"}, {0x094, 0xFFFF, 0x0000, "W_TXBUF_REPLY1"}, {0x09C, 0xFFFF, 0x0000, "W_INTERNAL_09Ch"},
    {0x0A0, 0xFFFF, 0x0000, "W_TXBUF_LOC1"}, {0x0A4, 0xFFFF, 0x0000, "W_TXBUF_LOC2"}, {0x0A8, 0xFFFF, 0x0000, "W_TXBUF_LOC3"}, {0x0BC, 0x0007, 0x0001, "W_PREAMBLE"},
    {0x0C0, 0xFFFF, 0x0000, "W_CMD_TOTALTIME"}, {0x0C4, 0xFFFF, 0x0000, "W_CMD_REPLYTIME"}, {0x0D0, 0xFFFF, 0x0401, "W_RXFILTER"}, {0x0D4, 0xFFFF, 0x0001, "W_CONFIG_0D4h"},
    {0x0D8, 0xFFFF, 0x0000, "W_CONFIG_0D8h"}, {0x0DA, 0xFFFF, 0x0000, "W_RX_LEN_CROP"}, {0x0E0, 0xFFFF, 0x0008, "W_RXFILTER2"}, {0x0EC, 0xFFFF, 0x3F03, "W_CONFIG_0ECh"},
    {0x0EE, 0xFFFF, 0x0000, "W_CMD_COUNTCNT"}, {0x0F0, 0xFFFF, 0x0000, "W_US_COMPARE0"}, {0x0F2, 0xFFFF, 0x0000, "W_US_COMPARE1"}, {0x0F4, 0xFFFF, 0x0000, "W_US_COMPARE2"},
    {0x0F6, 0xFFFF, 0x0000, "W_US_COMPARE3"}, {0x10C, 0xFFFF, 0x0000, "W_CONTENTFREE"}, {0x110, 0xFFFF, 0x0000, "W_PRE_BEACON"}, {0x118, 0xFFFF, 0x0000, "W_CMD_COUNT"},
    {0x11C, 0xFFFF, 0x0000, "W_BEACON_COUNT"}, {0x120, 0xFFFF, 0x0000, "W_CONFIG_120h"}, {0x122, 0xFFFF, 0x0000, "W_CONFIG_122h"}, {0x124, 0xFFFF, 0x0000, "W_CONFIG_124h"},
    {0x128, 0xFFFF, 0x0000, "W_CONFIG_128h"}, {0x130, 0xFFFF, 0x0000, "W_CONFIG_130h"}, {0x132, 0xFFFF, 0x0000, "W_CONFIG_132h"}, {0x134, 0xFFFF, 0x0000, "W_POST_BEACON"},
    {0x140, 0xFFFF, 0x0000, "W_CONFIG_140h"}, {0x142, 0xFFFF, 0x0000, "W_CONFIG_142h"}, {0x144, 0xFFFF, 0x0000, "W_CONFIG_144h"}, {0x146, 0xFFFF, 0x0000, "W_CONFIG_146h"},
    {0x148, 0xFFFF, 0x0000, "W_CONFIG_148h"}, {0x14A, 0xFFFF, 0x0000, "W_CONFIG_14Ah"}, {0x14C, 0xFFFF, 0x0000, "W_CONFIG_14Ch"}, {0x150, 0xFFFF, 0x0000, "W_CONFIG_150h"},
    {0x154, 0xFFFF, 0x0000, "W_CONFIG_154h"}, {0x160, 0x0100, 0x0100, "W_BB_MODE"}, {0x168, 0x800F, 0x800D, "W_BB_POWER"}, {0x184, 0xFFFF, 0x0000, "W_RF_CNT"},
    {0x194, 0xFFFF, 0x0000, "W_TX_HDR_CNT"}, {0x1A0, 0xFFFF, 0x0000, "W_X_1A0h"}, {0x1A2, 0xFFFF, 0x0001, "W_X_1A2h"}, {0x1A4, 0xFFFF, 0x0000, "W_X_1A4h"},
    {0x1AA, 0xFFFF, 0x0000, "W_RXSTAT_INC_IE"}, {0x1AE, 0xFFFF, 0x0000, "W_RXSTAT_OVF_IE"}, {0x220, 0xFFFF, 0x0000, "W_RAM_DISABLE"}, {0x244, 0xFFFF, 0x0000, "W_X_244h"},
    {0x290, 0xFFFF, 0x0000, "W_X_290h"},
};
// Statistic counters the driver clears and reads (W_RXSTAT, W_TX_ERR_COUNT, W_CMD_STAT): storage that counts nothing, because nothing is received.
constexpr u16 kCounters[] = {0x1B0, 0x1B2, 0x1B4, 0x1B6, 0x1B8, 0x1BA, 0x1BC, 0x1BE, 0x1C0, 0x1D0, 0x1D2, 0x1D4, 0x1D6, 0x1D8, 0x1DA, 0x1DC, 0x1DE};

struct Wifi {
    u16 reg[0x800] = {};
    u8 known[0x800] = {};      // 1 stored, 2 counter, 3 special, 4 read only (a write is dropped)
    u8 touched[0x800] = {};    // registers the run accessed, for the run report
    u16 mask[0x800] = {};
    u8 ram[0x2000] = {};
    u8 bb[0x100] = {};
    u32 rf[0x20] = {};
    u16 bb_write = 0, bb_read = 0, rf_data1 = 0, rf_data2 = 0;
    bool bb_busy = false, rf_busy = false;
    bool us_enabled = false;
    u64 us_base_us = 0, us_start = 0;   // the counter when it was last set, and the master cycle then
    u32 random = 0x2A6;
    u16 power_state = 0;
    u16 interrupt_flags = 0;
    u16 tx_requests = 0;   // W_TXREQ_READ: the flags W_TXREQ_SET sets and W_TXREQ_RESET clears
    Wifi() {
        for (const WifiReg& r : kStored) {
            known[r.offset / 2] = 1;
            mask[r.offset / 2] = r.mask;
            reg[r.offset / 2] = r.reset;
        }
        for (const u16 o : kCounters) known[o / 2] = 2;
        known[0x254 / 2] = 4;  // W_CONFIG_254h: the chip type, read only (GBATEK): writes are dropped, a read is not modelled
        for (const u16 o : {0x000, 0x004, 0x010, 0x03C, 0x040, 0x044, 0x054, 0x060, 0x070, 0x098, 0x0AC, 0x0AE, 0x0B0, 0x0B4, 0x0B6, 0x0B8, 0x0E8, 0x0EA, 0x0F8, 0x0FA, 0x0FC, 0x0FE,
                            0x158, 0x15A, 0x15C, 0x15E, 0x17C, 0x17E, 0x180, 0x19C, 0x1A8, 0x1AC, 0x210, 0x214, 0x21C, 0x228, 0x268})
            known[o / 2] = 3;
        // The baseband chip (GBATEK, DS Wifi Baseband Chip): register 00h is the chip ID 6Dh; 01h, 1Eh, 35h have the values the firmware leaves.
        bb[0x00] = 0x6D, bb[0x01] = 0x9E, bb[0x1E] = 0xBB, bb[0x35] = 0x1F, bb[0x5D] = 0x01;
        reg[0x214 / 2] = 0x0009;  // W_RF_STATUS after reset (GBATEK, DS Wifi Control)
        reg[0x19C / 2] = 0x0046;  // W_RF_PINS after reset
        power_state = 0;
    }
};

Wifi& W(Machine& m) {
    if (m.wifi_state) return *static_cast<Wifi*>(m.wifi_state.get());
    m.wifi_state = std::shared_ptr<void>(new Wifi, [](void* p) { delete static_cast<Wifi*>(p); });
    return *static_cast<Wifi*>(m.wifi_state.get());
}

[[noreturn]] void wifi_stop(Machine& m, u32 address, u32 width, u32 value, bool write, const char* text) {
    StopDetail d;
    d.address = address;
    d.width = width;
    d.value = value;
    d.extra = write;
    d.text = text;
    guest_stop(*m.ctx[1], StopReason::UnimplementedRegisterBit, d);
}

u64 us_now(Machine& m, Wifi& w) { return w.us_base_us + (w.us_enabled ? (m.now - w.us_start) * 1'000'000 / kMasterClockHz : 0); }

void apply_reset(Wifi& w, u32 bits) {
    // GBATEK, DS Wifi Control: W_MODE_RST bit 14 and bit 13 reset these ports to their documented values.
    auto set = [&](u16 offset, u16 value) { w.reg[offset / 2] = value; };
    if (bits & 0x4000) {
        set(0x008, 0), set(0x00A, 0), set(0x02C, 0x0707), set(0x02E, 0), set(0x050, 0x4000), set(0x052, 0x4800), set(0x084, 0), set(0x0D0, 0x0401), set(0x0D4, 0x0001), set(0x0E0, 0x0008),
        set(0x0EC, 0x3F03), set(0x194, 0), set(0x198, 0), set(0x1A2, 0x0001), set(0x224, 0x0003), set(0x230, 0x0047);
    }
    if (bits & 0x2000) set(0x056, 0), set(0x0C0, 0), set(0x0C4, 0), set(0x1A4, 0), set(0x278, 0x000F);
}

u32 reg_read(Machine& m, Wifi& w, u32 offset, u32 address) {
    const u32 i = offset / 2;
    switch (offset) {
        case 0x000: return 0x1440;  // W_ID of the original DS (GBATEK: C340h on the DS Lite)
        case 0x004: return w.reg[i];
        case 0x010: return w.interrupt_flags;
        case 0x03C: return w.power_state;
        case 0x040: return w.reg[i];
        case 0x044: {  // W_RANDOM: 11 bits from a fixed LFSR, so that runs repeat
            w.random = ((w.random << 1) | (((w.random >> 10) ^ (w.random >> 8)) & 1)) & 0x7FF;
            return w.random;
        }
        case 0x054: return 0;  // W_RXBUF_WRCSR: nothing was received
        case 0x0B0: return w.tx_requests;  // W_TXREQ_READ
        case 0x0B6: return 0;  // W_TXBUSY
        case 0x0B8: return 0;  // W_TXSTAT
        case 0x0E8: return w.us_enabled ? 1 : 0;
        case 0x0EA: return w.reg[i];
        case 0x0F8: return static_cast<u32>(us_now(m, w) & 0xFFFF);
        case 0x0FA: return static_cast<u32>((us_now(m, w) >> 16) & 0xFFFF);
        case 0x0FC: return static_cast<u32>((us_now(m, w) >> 32) & 0xFFFF);
        case 0x0FE: return static_cast<u32>((us_now(m, w) >> 48) & 0xFFFF);
        case 0x15C: return w.bb_read;
        case 0x15E: return w.bb_busy ? 1 : 0;
        case 0x17C: return w.rf_data2;
        case 0x17E: return w.rf_data1;
        case 0x180: return w.rf_busy ? 1 : 0;
        case 0x19C: return w.reg[i];
        case 0x1A8: case 0x1AC: return 0;  // the statistic flags: nothing counted
        case 0x210: return 0;              // W_TX_SEQNO: nothing sent
        case 0x214: return w.reg[i];
        case 0x228: case 0x268: break;
    }
    if (w.known[i] == 1) return w.reg[i];
    if (w.known[i] == 2) return w.reg[i];
    wifi_stop(m, address, 2, 0, false, "a read of a wireless register that is not modelled (or write-only)");
}

void reg_write(Machine& m, Wifi& w, u32 offset, u32 v, u32 address) {
    const u32 i = offset / 2;
    switch (offset) {
        case 0x004: {  // W_MODE_RST
            const u32 old = w.reg[i];
            w.reg[i] = static_cast<u16>(v & 0x8001);
            if (v & 0x6000) apply_reset(w, v);
            if ((v & 1) && !(old & 1)) w.reg[0x214 / 2] = 0x0009, w.reg[0x19C / 2] = 0x0046;  // bit 0 0->1 resets the RF ports
            return;
        }
        case 0x010: w.interrupt_flags &= static_cast<u16>(~v); return;  // W_IF: a write of 1 acknowledges
        case 0x03C:
            if (v == 0) return;
            wifi_stop(m, address, 2, v, true, "a write to W_POWERSTATE (the power-state queue is not modelled)");
        case 0x040:  // W_POWERFORCE: bit 15 applies bit 0 to W_POWERSTATE bit 9 (GBATEK)
            w.reg[i] = static_cast<u16>(v & 0x8001);
            if (v & 0x8000) w.power_state = static_cast<u16>((w.power_state & ~0x0200) | ((v & 1) << 9));
            return;
        case 0x0AC: w.tx_requests &= static_cast<u16>(~v); return;  // W_TXREQ_RESET
        case 0x0AE:                                                  // W_TXREQ_SET: bits 0-2 request a transmit of LOC1-3 (never modelled: nothing is sent); bit 3 is only kept
            if (v & 7) wifi_stop(m, address, 2, v, true, "a wireless transmit request (W_TXREQ_SET bits 0-2): transmitting is not modelled");
            w.tx_requests |= static_cast<u16>(v & 0xF);
            return;
        case 0x0B4: return;  // W_TXBUF_RESET: empties the transmit queue; nothing can be queued (transmitting is not modelled), so there is nothing to reset
        case 0x228: return;  // W_X_228h: firmware use (bit 3), write only; no effect without a radio
        case 0x0E8: {
            const bool on = v & 1;
            if (on != w.us_enabled) {
                w.us_base_us = us_now(m, w);
                w.us_start = m.now;
                w.us_enabled = on;
            }
            return;
        }
        case 0x0EA:
            if (v & 1) wifi_stop(m, address, 2, v, true, "the wireless microsecond compare interrupt is not modelled");
            w.reg[i] = static_cast<u16>(v);
            return;
        case 0x0F8: case 0x0FA: case 0x0FC: case 0x0FE: {
            const u32 shift = (offset - 0x0F8) / 2 * 16;
            const u64 now = us_now(m, w);
            w.us_base_us = (now & ~(0xFFFFull << shift)) | (static_cast<u64>(v & 0xFFFF) << shift);
            w.us_start = m.now;
            return;
        }
        case 0x15A: w.bb_write = static_cast<u16>(v & 0xFF); return;
        case 0x158: {  // W_BB_CNT: index, direction (5 write, 6 read); the transfer starts here
            if (w.reg[0x168 / 2] != 0) wifi_stop(m, address, 2, v, true, "a baseband access while W_BB_POWER is not 0 (GBATEK: it must be 0000h)");
            const u32 index = v & 0xFF, direction = (v >> 12) & 0xF;
            if (index > 0x68) wifi_stop(m, address, 2, v, true, "a baseband register index above 68h");
            if (direction == 5) {
                const bool read_only = index == 0x00 || index == 0x4D || index == 0x5D || index == 0x64;
                const bool always_zero = (index >= 0x0D && index <= 0x12) || (index >= 0x16 && index <= 0x1A) || index == 0x27 || (index >= 0x5E && index <= 0x61) || index == 0x66;
                if (!read_only && !always_zero) w.bb[index] = static_cast<u8>(w.bb_write);
            } else if (direction == 6) {
                if (index == 0x4D || index == 0x64) wifi_stop(m, address, 2, v, true, "a read of a baseband register whose value depends on other registers (4Dh, 64h)");
                w.bb_read = w.bb[index];
            } else {
                wifi_stop(m, address, 2, v, true, "a W_BB_CNT direction other than 5 (write) and 6 (read)");
            }
            w.bb_busy = true;
            ++m.stats.wifi_bb;
            m.schedule(m.now + 64, EventKind::Wifi, 0);
            return;
        }
        case 0x17E: w.rf_data1 = static_cast<u16>(v); return;
        case 0x17C: {  // W_RF_DATA2: starts the 24-bit Type 2 transfer (the synthesised firmware's RF chip type, firmware[040h] = 2)
            w.rf_data2 = static_cast<u16>(v & 0xFF);
            const u32 index = (v >> 2) & 0x1F;
            const u32 data = (static_cast<u32>(v & 3) << 16) | w.rf_data1;
            if (v & 0x80) {
                const u32 r = w.rf[index];
                w.rf_data1 = static_cast<u16>(r);
                w.rf_data2 = static_cast<u16>((w.rf_data2 & ~3) | ((r >> 16) & 3));
            } else {
                w.rf[index] = data;
            }
            w.rf_busy = true;
            ++m.stats.wifi_rf;
            m.schedule(m.now + 96, EventKind::Wifi, 1);
            return;
        }
        case 0x21C: wifi_stop(m, address, 2, v, true, "W_IF_SET (a forced wireless interrupt) is not modelled");
    }
    if (w.known[i] == 1) {
        w.reg[i] = static_cast<u16>(v & w.mask[i]);
        return;
    }
    if (w.known[i] == 2) {
        w.reg[i] = static_cast<u16>(v);
        return;
    }
    if (w.known[i] == 4) return;
    wifi_stop(m, address, 2, v, true, "a write to a wireless register that is not modelled (or read-only)");
}

}  // namespace

void wifi_event(Machine& m, u32 arg, u64) {
    Wifi& w = W(m);
    if (arg == 0) w.bb_busy = false;
    else w.rf_busy = false;
    m.note_change();
}

// Which registers of the wireless window the model implements (for the coverage report and boot --plan), and which the run touched.
bool wifi_models(u32 address) {
    static const Wifi table;
    if (address >= 0x04804000 && address < 0x04808000) return true;
    if (address < 0x04808000 || address >= 0x04809000) return false;
    return table.known[(address - 0x04808000) / 2] != 0;
}

u64 wifi_state_hash(Machine& m) {
    Wifi& w = W(m);
    u64 h = 0xCBF29CE484222325ull;
    auto mix = [&](u64 v) {
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    };
    for (u16 v : w.reg) mix(v);
    for (u8 v : w.ram) mix(v);
    for (u8 v : w.bb) mix(v);
    for (u32 v : w.rf) mix(v);
    mix(w.bb_write), mix(w.bb_read), mix(w.rf_data1), mix(w.rf_data2), mix(w.bb_busy), mix(w.rf_busy), mix(w.us_enabled), mix(w.us_base_us), mix(w.us_start), mix(w.random);
    mix(w.power_state), mix(w.interrupt_flags), mix(w.tx_requests);
    return h;
}

bool wifi_touched(Machine& m, u32 address) { return address >= 0x04808000 && address < 0x04809000 && W(m).touched[(address - 0x04808000) / 2]; }

// An access of 1, 2 or 4 bytes inside 0x04800000-0x0480FFFF by the ARM7 (the other CPU has no access). Returns false when `address` is not wifi.
bool wifi_access(Machine& m, int cpu, bool write, u32 address, u32 width, u32& value) {
    if (cpu != 1 || address < 0x04800000 || address >= 0x04810000) return false;
    Wifi& w = W(m);
    if (!(m.powcnt2 & 2)) wifi_stop(m, address, width, value, write, "the wireless hardware is unpowered (POWCNT2 bit 1 clear)");
    const bool in_ram = address >= 0x04804000 && address < 0x04808000;
    const bool in_reg = address >= 0x04808000 && address < 0x04809000;
    if (width > (in_ram ? 0x04808000u : 0x04809000u) - address || (!in_ram && !in_reg)) wifi_stop(m, address, width, value, write, "an access to the unused part of the wireless address range");
    if (write && width == 1) wifi_stop(m, address, width, value, true, "a byte write to the wireless hardware (GBATEK: ignored on the hardware, and the game never does it)");
    u32 done = 0, out = 0;
    while (done < width) {
        const u32 a = (address + done) & ~1u;
        if (in_ram) {
            u8* p = &w.ram[(a - 0x04804000) & 0x1FFF];
            if (write) {
                p[0] = static_cast<u8>(value >> (done * 8));
                p[1] = static_cast<u8>(value >> (done * 8 + 8));
            } else {
                out |= (static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8)) << (done * 8);
            }
        } else {
            const u32 offset = a - 0x04808000;
            if (write) reg_write(m, w, offset, (value >> (done * 8)) & 0xFFFF, a);
            else out |= reg_read(m, w, offset, a) << (done * 8);
            w.touched[offset / 2] = 1;
        }
        done += width == 1 ? 1 : 2;
    }
    if (!write) {
        if (width == 1) out = (address & 1) ? (out >> 8) & 0xFF : out & 0xFF;
        value = out;
    }
    return true;
}

}  // namespace ndogs
