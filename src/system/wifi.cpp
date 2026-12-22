// The wireless hardware with nobody in range (DESIGN.txt section 3): the register file the ARM7's WM driver configures, the baseband and RF serial interfaces, the 8 KiB wifi RAM, the
// microsecond counter with its beacon timing, the transceiver's power states, and the transmitter. What is sent goes out as on hardware, with its duration, interrupts and status words, and
// nobody hears it; nothing is ever received. So searching for a partner, as a parent with beacons and as a child that scans, runs for as long as the player lets it.
//
// GBATEK, "DS Wireless Communications" (https://problemkaputt.de/gbatek-ds-wireless-communications.htm): I/O Map, Control, Interrupts, Power-Down Registers, Transmit Control, Transmit
// Buffers, Status, Timers, Multiplay Master, Hardware Headers, Baseband Chip, RF Chip. Where it is silent or unsure (how the power registers act together, how long the transceiver takes to
// wake, the timing of a multiplay command), the behaviour is melonDS 1.1's, src/Wifi.cpp (Copyright 2016-2025 melonDS team, GPL-3.0-or-later like this project): set_power, beacon,
// pre_beacon, post_beacon, millisecond_passed, transmit_next, request_transmits and transmit_step are derived from its UpdatePowerStatus, USTimer, MSTimer, SetIRQ13/14/15, FireTX, StartTX_*
// and ProcessTX, rewritten for events instead of its fixed 8 us tick.
//
// An access to a register that is not modelled stops the run, and so does what only a partner in range can cause (a frame to one station, a multiplay command to clients).

#include <algorithm>

#include "cpu/stop.h"
#include "system/devices.h"

namespace ndogs {

namespace {

// ---- the registers, from 0x04808000 (GBATEK's names) ----------------------------------------------------------------------------------------
enum Port : u32 {
    W_ID = 0x000, W_MODE_RST = 0x004, W_MODE_WEP = 0x006, W_TXSTATCNT = 0x008, W_IF = 0x010, W_IE = 0x012, W_RXCNT = 0x030, W_INTERNAL_034 = 0x034, W_POWER_US = 0x036, W_POWER_TX = 0x038,
    W_POWERSTATE = 0x03C, W_POWERFORCE = 0x040, W_RANDOM = 0x044, W_POWER_048 = 0x048, W_RXBUF_WRCSR = 0x054, W_RXBUF_WR_ADDR = 0x056, W_TXBUF_BEACON = 0x080, W_LISTENCOUNT = 0x088,
    W_BEACONINT = 0x08C, W_LISTENINT = 0x08E, W_TXBUF_CMD = 0x090, W_TXBUF_REPLY1 = 0x094, W_TXBUF_REPLY2 = 0x098, W_TXBUF_LOC1 = 0x0A0, W_TXBUF_LOC2 = 0x0A4, W_TXBUF_LOC3 = 0x0A8,
    W_TXREQ_RESET = 0x0AC, W_TXREQ_SET = 0x0AE, W_TXREQ_READ = 0x0B0, W_TXBUF_RESET = 0x0B4, W_TXBUSY = 0x0B6, W_TXSTAT = 0x0B8, W_PREAMBLE = 0x0BC, W_CMD_REPLYTIME = 0x0C4,
    W_US_COUNTCNT = 0x0E8, W_US_COMPARECNT = 0x0EA, W_CMD_COUNTCNT = 0x0EE, W_US_COMPARE0 = 0x0F0, W_US_COMPARE3 = 0x0F6, W_US_COUNT0 = 0x0F8, W_US_COUNT3 = 0x0FE, W_CONTENTFREE = 0x10C,
    W_PRE_BEACON = 0x110, W_CMD_COUNT = 0x118, W_BEACON_COUNT = 0x11C, W_POST_BEACON = 0x134, W_BB_CNT = 0x158, W_BB_WRITE = 0x15A, W_BB_READ = 0x15C, W_BB_BUSY = 0x15E, W_RF_DATA2 = 0x17C,
    W_RF_DATA1 = 0x17E, W_RF_BUSY = 0x180, W_TX_HDR_CNT = 0x194, W_RF_PINS = 0x19C, W_RXSTAT_INC_IF = 0x1A8, W_RXSTAT_OVF_IF = 0x1AC, W_TX_SEQNO = 0x210, W_RF_STATUS = 0x214,
    W_X_228 = 0x228, W_CONFIG_254 = 0x254, W_RXTX_ADDR = 0x268,
};

struct StoredReg {
    u16 offset;
    u16 mask;         // the bits that store
    u16 reset;
    const char* name;
};

// The registers the driver configures that behave as plain storage (GBATEK, DS Wifi I/O Map, R/W). The masks are GBATEK's where it gives one and 0xFFFF
// otherwise: the driver's own register test writes only patterns inside the masks it was written for, so a wider storage always passes it.
constexpr StoredReg kStored[] = {
    {0x006, 0x007F, 0x0000, "W_MODE_WEP"}, {0x008, 0xFFFF, 0x0000, "W_TXSTATCNT"}, {0x00A, 0xFFFF, 0x0000, "W_X_00Ah"}, {0x012, 0xFFFF, 0x0000, "W_IE"},
    {0x018, 0xFFFF, 0x0000, "W_MACADDR_0"}, {0x01A, 0xFFFF, 0x0000, "W_MACADDR_1"}, {0x01C, 0xFFFF, 0x0000, "W_MACADDR_2"},
    {0x020, 0xFFFF, 0x0000, "W_BSSID_0"}, {0x022, 0xFFFF, 0x0000, "W_BSSID_1"}, {0x024, 0xFFFF, 0x0000, "W_BSSID_2"},
    {0x028, 0x000F, 0x0000, "W_AID_LOW"}, {0x02A, 0x07FF, 0x0000, "W_AID_FULL"}, {0x02C, 0xFFFF, 0x0707, "W_TX_RETRYLIMIT"}, {0x030, 0xFFFF, 0x0000, "W_RXCNT"},
    {0x032, 0x8000, 0x0000, "W_WEP_CNT"}, {0x036, 0x0003, 0x0001, "W_POWER_US"}, {0x038, 0x0007, 0x0000, "W_POWER_TX"}, {0x048, 0x0003, 0x0000, "W_POWER_?"},
    {0x050, 0xFFFF, 0x4000, "W_RXBUF_BEGIN"}, {0x052, 0xFFFF, 0x4800, "W_RXBUF_END"}, {0x056, 0xFFFF, 0x0000, "W_RXBUF_WR_ADDR"}, {0x058, 0xFFFF, 0x0000, "W_RXBUF_RD_ADDR"},
    {0x05A, 0xFFFF, 0x0000, "W_RXBUF_READCSR"}, {0x05C, 0xFFFF, 0x0000, "W_RXBUF_COUNT"}, {0x062, 0xFFFF, 0x0000, "W_RXBUF_GAP"}, {0x064, 0xFFFF, 0x0000, "W_RXBUF_GAPDISP"},
    {0x068, 0xFFFF, 0x0000, "W_TXBUF_WR_ADDR"}, {0x06C, 0xFFFF, 0x0000, "W_TXBUF_COUNT"}, {0x074, 0xFFFF, 0x0000, "W_TXBUF_GAP"}, {0x076, 0xFFFF, 0x0000, "W_TXBUF_GAPDISP"},
    {0x080, 0xFFFF, 0x0000, "W_TXBUF_BEACON"}, {0x084, 0xFFFF, 0x0000, "W_TXBUF_TIM"}, {0x088, 0x00FF, 0x0000, "W_LISTENCOUNT"}, {0x08C, 0x03FF, 0x0000, "W_BEACONINT"},
    {0x08E, 0x00FF, 0x0000, "W_LISTENINT"}, {0x090, 0xFFFF, 0x0000, "W_TXBUF_CMD"}, {0x094, 0xFFFF, 0x0000, "W_TXBUF_REPLY1"}, {0x09C, 0xFFFF, 0x0000, "W_INTERNAL_09Ch"},
    {0x0A0, 0xFFFF, 0x0000, "W_TXBUF_LOC1"}, {0x0A4, 0xFFFF, 0x0000, "W_TXBUF_LOC2"}, {0x0A8, 0xFFFF, 0x0000, "W_TXBUF_LOC3"}, {0x0BC, 0x0007, 0x0001, "W_PREAMBLE"},
    {0x0C0, 0xFFFF, 0x0000, "W_CMD_TOTALTIME"}, {0x0C4, 0xFFFF, 0x0000, "W_CMD_REPLYTIME"}, {0x0D0, 0xFFFF, 0x0401, "W_RXFILTER"}, {0x0D4, 0xFFFF, 0x0001, "W_CONFIG_0D4h"},
    {0x0D8, 0xFFFF, 0x0000, "W_CONFIG_0D8h"}, {0x0DA, 0xFFFF, 0x0000, "W_RX_LEN_CROP"}, {0x0E0, 0xFFFF, 0x0008, "W_RXFILTER2"}, {0x0EC, 0xFFFF, 0x3F03, "W_CONFIG_0ECh"},
    {0x110, 0xFFFF, 0x0000, "W_PRE_BEACON"}, {0x11C, 0xFFFF, 0x0000, "W_BEACON_COUNT"},
    {0x120, 0xFFFF, 0x0000, "W_CONFIG_120h"}, {0x122, 0xFFFF, 0x0000, "W_CONFIG_122h"}, {0x124, 0xFFFF, 0x0000, "W_CONFIG_124h"},
    {0x128, 0xFFFF, 0x0000, "W_CONFIG_128h"}, {0x130, 0xFFFF, 0x0000, "W_CONFIG_130h"}, {0x132, 0xFFFF, 0x0000, "W_CONFIG_132h"}, {0x134, 0xFFFF, 0x0000, "W_POST_BEACON"},
    {0x140, 0xFFFF, 0x0000, "W_CONFIG_140h"}, {0x142, 0xFFFF, 0x0000, "W_CONFIG_142h"}, {0x144, 0xFFFF, 0x0000, "W_CONFIG_144h"}, {0x146, 0xFFFF, 0x0000, "W_CONFIG_146h"},
    {0x148, 0xFFFF, 0x0000, "W_CONFIG_148h"}, {0x14A, 0xFFFF, 0x0000, "W_CONFIG_14Ah"}, {0x14C, 0xFFFF, 0x0000, "W_CONFIG_14Ch"}, {0x150, 0xFFFF, 0x0000, "W_CONFIG_150h"},
    {0x154, 0xFFFF, 0x0000, "W_CONFIG_154h"}, {0x160, 0x0100, 0x0100, "W_BB_MODE"}, {0x168, 0x800F, 0x800D, "W_BB_POWER"}, {0x184, 0xFFFF, 0x0000, "W_RF_CNT"},
    {0x194, 0xFFFF, 0x0000, "W_TX_HDR_CNT"}, {0x1A0, 0xFFFF, 0x0000, "W_X_1A0h"}, {0x1A2, 0xFFFF, 0x0001, "W_X_1A2h"}, {0x1A4, 0xFFFF, 0x0000, "W_X_1A4h"},
    {0x1AA, 0xFFFF, 0x0000, "W_RXSTAT_INC_IE"}, {0x1AE, 0xFFFF, 0x0000, "W_RXSTAT_OVF_IE"}, {0x220, 0xFFFF, 0x0000, "W_RAM_DISABLE"}, {0x244, 0xFFFF, 0x0000, "W_X_244h"},
    {0x290, 0xFFFF, 0x0000, "W_X_290h"},
    // Statistic counters the driver reads (W_RXSTAT, W_TX_ERR_COUNT, W_CMD_STAT): they count nothing, because nothing is received and nothing that is sent waits for an answer.
    {0x1B0, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1B2, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1B4, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1B6, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1B8, 0xFFFF, 0x0000, "W_RXSTAT"},
    {0x1BA, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1BC, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1BE, 0xFFFF, 0x0000, "W_RXSTAT"}, {0x1C0, 0xFFFF, 0x0000, "W_TX_ERR_COUNT"},
    {0x1D0, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1D2, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1D4, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1D6, 0xFFFF, 0x0000, "W_CMD_STAT"},
    {0x1D8, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1DA, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1DC, 0xFFFF, 0x0000, "W_CMD_STAT"}, {0x1DE, 0xFFFF, 0x0000, "W_CMD_STAT"},
};

// The registers with a behaviour of their own (reg_read, reg_write) that the table above does not list, and which accesses are modelled. W_CONFIG_254h is the chip type, read only: the driver's
// register-clearing sequence writes it, and the hardware drops the write.
constexpr u8 kRead = 1, kWrite = 2;
struct SpecialReg {
    u16 offset;
    u8 access;
};
constexpr SpecialReg kSpecial[] = {
    {W_ID, kRead}, {W_MODE_RST, kRead | kWrite}, {W_IF, kRead | kWrite}, {W_POWERSTATE, kRead | kWrite}, {W_POWERFORCE, kRead | kWrite}, {W_RANDOM, kRead}, {W_RXBUF_WRCSR, kRead},
    {W_TXBUF_REPLY2, kRead}, {W_TXREQ_RESET, kWrite}, {W_TXREQ_SET, kWrite}, {W_TXREQ_READ, kRead}, {W_TXBUF_RESET, kWrite}, {W_TXBUSY, kRead}, {W_TXSTAT, kRead},
    {W_US_COUNTCNT, kRead | kWrite}, {W_US_COMPARECNT, kRead | kWrite}, {W_CMD_COUNTCNT, kRead | kWrite}, {0x0F0, kRead | kWrite}, {0x0F2, kRead | kWrite}, {0x0F4, kRead | kWrite},
    {0x0F6, kRead | kWrite}, {0x0F8, kRead | kWrite}, {0x0FA, kRead | kWrite}, {0x0FC, kRead | kWrite}, {0x0FE, kRead | kWrite}, {W_CONTENTFREE, kRead | kWrite},
    {W_CMD_COUNT, kRead | kWrite}, {W_BB_CNT, kWrite}, {W_BB_WRITE, kWrite}, {W_BB_READ, kRead}, {W_BB_BUSY, kRead}, {W_RF_DATA2, kRead | kWrite}, {W_RF_DATA1, kRead | kWrite},
    {W_RF_BUSY, kRead}, {W_RF_PINS, kRead}, {W_RXSTAT_INC_IF, kRead}, {W_RXSTAT_OVF_IF, kRead}, {W_TX_SEQNO, kRead}, {W_RF_STATUS, kRead}, {W_X_228, kWrite}, {W_CONFIG_254, kWrite},
    {W_RXTX_ADDR, kRead},
};

// ---- bits ---------------------------------------------------------------------------------------------------------------------------------------
// W_IF and W_IE.
enum WifiIrq { kIrqTransmitDone = 1, kIrqTransmitStart = 7, kIrqWakeUp = 11, kIrqCommandDone = 12, kIrqPostBeacon = 13, kIrqBeacon = 14, kIrqPreBeacon = 15 };
// W_POWERSTATE.
constexpr u16 kPowerSleepRequest = 1u << 0, kPowerWakeRequest = 1u << 1, kPowerWaking = 1u << 8, kPowerAsleep = 1u << 9;
// W_RF_STATUS, and what W_RF_PINS shows in each state (GBATEK, DS Wifi Status; bit 0 carrier, bit 1 data, bit 2 always, bit 6 transmitting, bit 7 receiver on).
enum RfStatus : u16 { kRfReset = 0, kRfListening = 1, kRfSending = 3, kRfAwaitingReplies = 5, kRfAcknowledging = 8, kRfIdle = 9 };
constexpr u16 kRfPins[10] = {0x0004, 0x0084, 0, 0x0046, 0, 0x0084, 0, 0, 0x0046, 0x0046};
// The transmit slots, by their bit in W_TXREQ_READ and W_TXBUSY. Bit 15 of a slot's register arms it; when several wait, the highest bit goes first.
enum Slot : int { kLoc1 = 0, kCmd = 1, kLoc2 = 2, kLoc3 = 3, kBeacon = 4, kSlots = 5 };
constexpr u32 kSlotPort[kSlots] = {W_TXBUF_LOC1, W_TXBUF_CMD, W_TXBUF_LOC2, W_TXBUF_LOC3, W_TXBUF_BEACON};
constexpr u16 kArmed = 0x8000;

constexpr u32 kMillisecond = 1024;     // the "milliseconds" of the beacon registers: W_US_COUNT / 1024
constexpr u32 kWakeUpUs = 2048;        // from the request to the transceiver's being ready (melonDS, UpdatePowerStatus)
constexpr u32 kFrameOffset = 12;       // a frame lies behind its 12-byte hardware header in wifi RAM (GBATEK, DS Wifi Hardware Headers)

// What a Wifi event ends (its arg).
enum WifiEvent : u32 { kBasebandDone, kRfDone, kWakeUpDone, kMillisecondPassed, kPreBeaconDue, kTransmitStep };

// The whole microseconds in `cycles`, and the cycles after which `us` microseconds have passed (by whole seconds first: a product of days of cycles would not fit).
constexpr u64 us_of_cycles(u64 cycles) { return cycles / kMasterClockHz * 1'000'000 + cycles % kMasterClockHz * 1'000'000 / kMasterClockHz; }
constexpr u64 cycles_of_us(u64 us) { return us / 1'000'000 * kMasterClockHz + (us % 1'000'000 * kMasterClockHz + 999'999) / 1'000'000; }

// A 16-bit register that counts down to zero and stays there, in steps of `step_us`.
struct Countdown {
    u32 step_us;
    u64 left_us = 0, since = 0;
    bool running = false;
    u64 left(u64 now) const {
        const u64 passed = running ? us_of_cycles(now - since) : 0;
        return left_us > passed ? left_us - passed : 0;
    }
    u32 read(u64 now) const { return static_cast<u32>((left(now) + step_us - 1) / step_us); }
    void write(u64 now, u32 v) { left_us = static_cast<u64>(v) * step_us, since = now; }
    void run(u64 now, bool on) { left_us = left(now), since = now, running = on; }
};

struct Wifi {
    u16 reg[0x800] = {};
    u16 mask[0x800] = {};
    u8 access[0x800] = {};     // kRead, kWrite: what is modelled
    bool touched[0x800] = {};  // registers the run accessed, for the run report
    u8 ram[0x2000] = {};
    // The baseband and RF chips.
    u8 bb[0x100] = {};
    u32 rf[0x20] = {};
    u16 bb_write = 0, bb_read = 0, rf_data1 = 0, rf_data2 = 0;
    bool bb_busy = false, rf_busy = false;
    // Time. The sequence numbers name the pending events: one that has been replaced or cancelled is stale (0: none).
    bool counting = false;              // W_US_COUNT runs
    u64 us_base = 0, us_start = 0;      // its value when it was last set or started, and the cycle then
    Countdown command{10}, contention_free{1};
    bool beacon_blocked = false;        // W_US_COMPARE0 bit 0: no beacon interrupt until the compare value has been reached
    u64 millisecond_seq = 0, pre_beacon_seq = 0, wake_up_seq = 0, transmit_seq = 0;
    // The transmitter.
    int slot = -1;                      // the slot being sent (-1: none)
    enum class Phase : u8 { preamble, frame, replies, acknowledge, expiry } phase = Phase::preamble;
    u32 address = 0, length = 0, us_per_byte = 8;   // of the frame being sent: its header in wifi RAM, its length in bytes, 8 us a byte at 1 Mbit/s and 4 at 2 Mbit/s
    u64 phase_start = 0;
    u32 random = 0x2A6;
    u64 pins_read_at = ~0ull;           // when W_RF_PINS was last read (see reg_read)

    Wifi() {
        for (const StoredReg& r : kStored) access[r.offset / 2] = kRead | kWrite, mask[r.offset / 2] = r.mask, reg[r.offset / 2] = r.reset;
        for (const SpecialReg& r : kSpecial) access[r.offset / 2] = r.access;
        // The baseband chip (GBATEK, DS Wifi Baseband Chip): register 00h is the chip ID 6Dh; 01h, 1Eh, 35h have the values the firmware leaves.
        bb[0x00] = 0x6D, bb[0x01] = 0x9E, bb[0x1E] = 0xBB, bb[0x35] = 0x1F, bb[0x5D] = 0x01;
        set_status(kRfIdle);
        contention_free.running = true;   // whatever W_US_COUNTCNT says (GBATEK, DS Wifi Timers)
    }
    u16& at(u32 port) { return reg[port / 2]; }
    void set_status(RfStatus s) { at(W_RF_STATUS) = s, at(W_RF_PINS) = kRfPins[s]; }
    u8& byte(u32 a) { return ram[a & 0x1FFF]; }
    u32 half(u32 a) { return byte(a) | (byte(a + 1) << 8); }
    void set_half(u32 a, u32 v) { byte(a) = static_cast<u8>(v), byte(a + 1) = static_cast<u8>(v >> 8); }
};

Wifi& W(Machine& m) {
    if (!m.wifi_state) m.wifi_state = std::make_shared<Wifi>();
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

u64 after_us(Machine& m, u64 us, WifiEvent what) { return m.schedule(m.now + cycles_of_us(us), EventKind::Wifi, what); }

// ---- interrupts (GBATEK, DS Wifi Interrupts): the ARM7's request bit is set when W_IF AND W_IE leaves zero, and not again while it stays nonzero ----------

void change_flags(Machine& m, Wifi& w, u16 flags, u16 enables) {
    const bool was = w.at(W_IF) & w.at(W_IE);
    w.at(W_IF) = flags, w.at(W_IE) = enables;
    if (!was && (flags & enables)) m.raise(1, irq::Wifi);
}
void raise_wifi(Machine& m, Wifi& w, WifiIrq n) { change_flags(m, w, static_cast<u16>(w.at(W_IF) | (1u << n)), w.at(W_IE)); }

// ---- the transceiver's power (GBATEK, DS Wifi Power-Down Registers; melonDS, UpdatePowerStatus) ---------------------------------------------------------

enum class Power { as_requested, wake, sleep };

// The receiver (4808034h: 1 on, 2 about to go off, 0 off) and the transceiver as a whole (W_POWERSTATE) go on and off together, except while a frame is still being sent or the transceiver is
// waking up. In this order: W_POWERFORCE bit 15 decides alone; W_MODE_RST bit 0 clear keeps both off; else `wish` does, or the requests in W_POWERSTATE, and 4808048h can hold them on.
void set_power(Machine& m, Wifi& w, Power wish) {
    u16& state = w.at(W_POWERSTATE);
    const bool receiver = w.at(W_INTERNAL_034) == 1, awake = !(state & kPowerAsleep);
    bool want_receiver = receiver, want_awake = awake;
    if (w.at(W_POWERFORCE) & 0x8000) {
        want_receiver = want_awake = !(w.at(W_POWERFORCE) & 1);
    } else if (!(w.at(W_MODE_RST) & 1)) {
        want_receiver = want_awake = false;
    } else {
        const u16 hold = w.at(W_POWER_048);
        if (wish == Power::as_requested) wish = !awake && (state & kPowerWakeRequest) ? Power::wake : awake && (state & kPowerSleepRequest) ? Power::sleep : wish;
        if (wish == Power::sleep && (hold & 1)) wish = Power::as_requested;
        if (wish == Power::sleep) want_receiver = want_awake = hold != 0;
        else if (wish == Power::wake || (hold & 2)) want_receiver = want_awake = true;
    }
    if (want_receiver == receiver && want_awake == awake) return;
    if (want_receiver && !receiver) {
        w.at(W_INTERNAL_034) = 1;
        w.set_status(kRfListening);
    } else if (!want_receiver) {
        const bool sending = w.slot >= 0;   // a frame on its way is finished first (transmit_done)
        w.at(W_INTERNAL_034) = sending ? 2 : 0;
        if (!sending) w.set_status(kRfIdle);
    }
    if (!want_awake) {
        state = static_cast<u16>((state & ~(kPowerSleepRequest | kPowerWaking)) | kPowerAsleep);
        w.wake_up_seq = 0;
    } else if (!awake && !w.wake_up_seq) {
        state |= kPowerWaking;
        w.wake_up_seq = after_us(m, kWakeUpUs, kWakeUpDone);
        raise_wifi(m, w, kIrqWakeUp);
    }
}

// ---- the transmitter (GBATEK, DS Wifi Transmit Control, Transmit Buffers, Hardware Headers, Multiplay Master; melonDS, FireTX, ProcessTX) ------------------

void enter_phase(Machine& m, Wifi& w, Wifi::Phase phase, u64 us) {
    w.phase = phase;
    w.phase_start = m.now;
    w.transmit_seq = after_us(m, us, kTransmitStep);
}

// Starts the next slot that waits in W_TXBUSY, when the transceiver is awake and nothing is being sent.
void transmit_next(Machine& m, Wifi& w) {
    const u16 busy = w.at(W_TXBUSY);
    if (w.slot >= 0 || !busy || (w.at(W_POWERSTATE) & kPowerAsleep)) return;
    w.slot = kSlots - 1;
    while (!((busy >> w.slot) & 1)) --w.slot;
    const u32 port = kSlotPort[w.slot];
    w.address = (w.at(port) & 0xFFF) * 2;
    w.length = w.half(w.address + 0x0A) & 0x3FFF;
    w.us_per_byte = w.byte(w.address + 0x08) == 0x14 ? 4 : 8;
    const u32 frame = w.address + kFrameOffset;
    if (w.slot != kCmd && w.slot != kBeacon && !(w.byte(frame + 4) & 1))   // the receiver address; bit 0 marks a group, which nobody acknowledges
        wifi_stop(m, 0x04808000 + port, 2, w.at(port), true, "a wireless frame to one station: nobody is in range to acknowledge it, and the retries and errors that follow are not modelled");
    const u32 preamble = w.us_per_byte == 4 && (w.at(W_PREAMBLE) & 4) ? 96 : 192;   // a short preamble only at 2 Mbit/s
    if (w.slot == kCmd) {
        if (const u32 clients = w.half(frame + 24 + 2)) wifi_stop(m, 0x04808000 + port, 2, clients, true, "a multiplay command to connected consoles (value: their mask): replies are not modelled");
        // The command, the pause and the acknowledgement have to fit into what W_CMD_COUNT has left, else it ends as expired shortly before that is over.
        const u64 left = w.command.left(m.now), needed = preamble + w.length * w.us_per_byte + 112 + 32 * w.us_per_byte + 100;
        if (left <= needed) return enter_phase(m, w, Wifi::Phase::expiry, left > 100 ? left - 100 : 0);
    }
    enter_phase(m, w, Wifi::Phase::preamble, preamble);
}

// W_TXREQ_SET, an armed slot or the receiver's enable bit has changed: the slots that are armed and requested wait to be sent.
void request_transmits(Machine& m, Wifi& w) {
    if (!(w.at(W_RXCNT) & 0x8000)) return;
    u16 ready = 0;
    for (int s = kLoc1; s <= kLoc3; ++s)
        if (w.at(kSlotPort[s]) & kArmed) ready |= static_cast<u16>(1u << s);
    ready &= w.at(W_TXREQ_READ) & ~w.at(W_TXBUSY);
    w.at(W_TXBUSY) |= ready;
    if (ready & (1u << kCmd)) set_power(m, w, Power::wake);   // a command wakes the transceiver by itself
    transmit_next(m, w);
}

void transmit_done(Machine& m, Wifi& w) {
    w.at(W_TXBUSY) &= static_cast<u16>(~(1u << w.slot));
    if (w.slot != kBeacon) w.at(kSlotPort[w.slot]) &= static_cast<u16>(~kArmed);   // the beacon goes out again at the next beacon time
    w.slot = -1;
    if (w.at(W_POWERSTATE) & kPowerAsleep) {   // it was told to sleep meanwhile
        w.at(W_TXBUSY) = 0;
        w.at(W_INTERNAL_034) = 0;
        w.set_status(kRfIdle);
        return;
    }
    w.set_status(kRfListening);
    request_transmits(m, w);
}

void set_transmit_status(Machine& m, Wifi& w, u16 status) {
    w.at(W_TXSTAT) = status;
    raise_wifi(m, w, kIrqTransmitDone);
}

void next_sequence_number(Wifi& w) { w.at(W_TX_SEQNO) = (w.at(W_TX_SEQNO) + 1) & 0xFFF; }

// The current phase of the frame being sent is over.
void transmit_step(Machine& m, Wifi& w) {
    switch (w.phase) {
        case Wifi::Phase::preamble:
            ++m.stats.wifi_frames;
            raise_wifi(m, w, kIrqTransmitStart);
            w.set_status(kRfSending);
            if (!w.byte(w.address + 0x04)) {   // the header's sequence control: 0 takes the hardware's number
                if (!(w.at(W_TX_HDR_CNT) & 4)) w.set_half(w.address + kFrameOffset + 22, w.at(W_TX_SEQNO) << 4);
                next_sequence_number(w);
            }
            enter_phase(m, w, Wifi::Phase::frame, w.length * w.us_per_byte);
            return;
        case Wifi::Phase::frame:
            w.byte(w.address + 0x05) = 0;
            if (w.slot == kCmd) {
                if (w.at(W_TXSTATCNT) & 0x4000) set_transmit_status(m, w, 0x0800);
                w.set_status(kRfAwaitingReplies);
                enter_phase(m, w, Wifi::Phase::replies, 16 + 96);   // 16 us, the time of each client asked (none), and the acknowledgement's preamble
                return;
            }
            w.set_half(w.address, 0x0001);   // sent
            if (w.slot == kBeacon) {
                if (w.at(W_TXSTATCNT) & 0x8000) set_transmit_status(m, w, 0x0301);
            } else {
                const u32 loc = w.slot == kLoc1 ? 0 : w.slot - kLoc2 + 1;
                set_transmit_status(m, w, static_cast<u16>(0x0001 | (loc << 12) | (w.at(kSlotPort[w.slot]) & 0x1000 ? 0x0700 : 0)));
            }
            transmit_done(m, w);
            return;
        case Wifi::Phase::replies:
            raise_wifi(m, w, kIrqTransmitStart);
            w.set_status(kRfAcknowledging);
            enter_phase(m, w, Wifi::Phase::acknowledge, 32 * w.us_per_byte);
            return;
        case Wifi::Phase::acknowledge:
            w.set_half(w.address, 0x0001);
            w.set_half(w.address + 0x02, 0);   // no client failed to reply
            if (w.byte(w.address + 0x04) != 0xFF) ++w.byte(w.address + 0x04);   // melonDS, IncrementTXCount
            next_sequence_number(w);
            if (w.at(W_TXSTATCNT) & 0x2000) set_transmit_status(m, w, 0x0B01);
            transmit_done(m, w);
            raise_wifi(m, w, kIrqCommandDone);
            return;
        case Wifi::Phase::expiry:
            w.set_half(w.address, 0x0005);   // W_CMD_COUNT ran out
            next_sequence_number(w);
            transmit_done(m, w);
            raise_wifi(m, w, kIrqCommandDone);
            return;
    }
}

// ---- the microsecond counter and the beacon times it drives (GBATEK, DS Wifi Timers; melonDS, USTimer, MSTimer, SetIRQ13/14/15) ------------------------------

u64 us_now(const Machine& m, const Wifi& w) { return w.us_base + (w.counting ? us_of_cycles(m.now - w.us_start) : 0); }
u64 schedule_at_us(Machine& m, const Wifi& w, u64 us, WifiEvent what) { return m.schedule(w.us_start + cycles_of_us(us - w.us_base), EventKind::Wifi, what); }

// Schedules what the counter does next, after anything it depends on has changed: its next whole millisecond, and before it the pre-beacon interrupt when that is due in this one.
void plan_counter(Machine& m, Wifi& w) {
    w.millisecond_seq = w.pre_beacon_seq = 0;
    if (!w.counting) return;
    const u64 now = us_now(m, w), millisecond = now & ~static_cast<u64>(kMillisecond - 1);
    w.millisecond_seq = schedule_at_us(m, w, millisecond + kMillisecond, kMillisecondPassed);
    // The beacon is W_BEACON_COUNT milliseconds away from the start of this one, and the pre-beacon time W_PRE_BEACON microseconds before it.
    const u64 beacon = w.at(W_BEACON_COUNT) * static_cast<u64>(kMillisecond), before = w.at(W_PRE_BEACON);
    if (!beacon || !before || before > beacon) return;
    const u64 due = millisecond + beacon - before;
    if (due >= now && due < millisecond + kMillisecond) w.pre_beacon_seq = schedule_at_us(m, w, due, kPreBeaconDue);
}

// The counter runs while W_US_COUNTCNT enables it, W_POWER_US has not stopped its clock and the hardware has power.
void update_counter(Machine& m, Wifi& w) {
    const bool run = (w.at(W_US_COUNTCNT) & 1) && !(w.at(W_POWER_US) & 1) && (m.powcnt2 & 2);
    if (run == w.counting) return;
    w.us_base = us_now(m, w);
    w.us_start = m.now;
    w.counting = run;
    plan_counter(m, w);
}

void pre_beacon(Machine& m, Wifi& w) {
    if (!(w.at(W_US_COMPARECNT) & 1)) return;
    raise_wifi(m, w, kIrqPreBeacon);
    if (w.at(W_POWER_TX) & 1) set_power(m, w, Power::wake);
}

void beacon(Machine& m, Wifi& w, bool compare_matched) {
    w.at(W_BEACON_COUNT) = w.at(W_BEACONINT);
    if ((w.beacon_blocked && !compare_matched) || !(w.at(W_US_COMPARECNT) & 1)) return;
    if (!w.at(W_PRE_BEACON)) pre_beacon(m, w);   // no time before it: the two interrupts come together
    raise_wifi(m, w, kIrqBeacon);
    w.at(W_POST_BEACON) = 0xFFFF;
    w.at(W_TXREQ_READ) &= static_cast<u16>(~((1u << kLoc1) | (1u << kLoc2) | (1u << kLoc3)));
    if (!w.at(W_LISTENCOUNT)) w.at(W_LISTENCOUNT) = w.at(W_LISTENINT);
    w.at(W_LISTENCOUNT) = (w.at(W_LISTENCOUNT) - 1) & 0xFF;
    if (w.at(W_TXBUF_BEACON) & kArmed) {
        w.at(W_TXBUSY) |= 1u << kBeacon;
        transmit_next(m, w);
    }
}

void post_beacon(Machine& m, Wifi& w) {
    raise_wifi(m, w, kIrqPostBeacon);
    if ((w.at(W_MODE_WEP) & 7) != 3 && !(w.at(W_POWER_TX) & 2)) set_power(m, w, Power::sleep);
}

void millisecond_passed(Machine& m, Wifi& w) {
    if (w.at(W_POST_BEACON) && --w.at(W_POST_BEACON) == 0) post_beacon(m, w);
    const u64 compare = (static_cast<u64>(w.at(W_US_COMPARE3)) << 48) | (static_cast<u64>(w.at(0x0F4)) << 32) | (static_cast<u64>(w.at(0x0F2)) << 16) | w.at(W_US_COMPARE0);
    if ((w.at(W_US_COMPARECNT) & 1) && us_now(m, w) == compare) {
        w.beacon_blocked = false;
        beacon(m, w, true);
    }
    if (w.at(W_BEACON_COUNT) && --w.at(W_BEACON_COUNT) == 0) beacon(m, w, false);
    if (!w.at(W_BEACON_COUNT)) w.at(W_BEACON_COUNT) = w.at(W_BEACONINT);
    plan_counter(m, w);
}

// ---- register access -------------------------------------------------------------------------------------------------------------------------------------

void apply_reset(Wifi& w, u32 bits) {
    // GBATEK, DS Wifi Control: W_MODE_RST bit 14 and bit 13 reset these ports to their documented values.
    auto set = [&](u16 offset, u16 value) { w.reg[offset / 2] = value; };
    if (bits & 0x4000) {
        for (const u16 zero : {0x006, 0x008, 0x00A, 0x018, 0x01A, 0x01C, 0x020, 0x022, 0x024, 0x028, 0x02A, 0x02E, 0x084, 0x194, 0x198}) set(zero, 0);
        set(0x02C, 0x0707), set(0x050, 0x4000), set(0x052, 0x4800), set(0x0BC, 0x0001), set(0x0D0, 0x0401), set(0x0D4, 0x0001), set(0x0E0, 0x0008), set(0x0EC, 0x3F03), set(0x1A2, 0x0001),
            set(0x224, 0x0003), set(0x230, 0x0047);
    }
    if (bits & 0x2000) set(0x056, 0), set(0x0C0, 0), set(0x0C4, 0), set(0x1A4, 0), set(0x278, 0x000F);
}

u32 reg_read(Machine& m, Wifi& w, u32 offset, u32 address) {
    if (!(w.access[offset / 2] & kRead)) wifi_stop(m, address, 2, 0, false, "a read of a wireless register that is not modelled (or write-only)");
    switch (offset) {
        case W_ID: return 0x1440;  // the original DS (GBATEK: C340h on the DS Lite)
        case W_RANDOM:  // 11 bits from a fixed LFSR, so that runs repeat
            w.random = ((w.random << 1) | (((w.random >> 10) ^ (w.random >> 8)) & 1)) & 0x7FF;
            return w.random;
        case 0x0F8: case 0x0FA: case 0x0FC: case 0x0FE: return static_cast<u32>((us_now(m, w) >> ((offset - W_US_COUNT0) * 8)) & 0xFFFF);
        case W_CMD_COUNT: return w.command.read(m.now);
        case W_CONTENTFREE: return w.contention_free.read(m.now);
        case W_BB_READ: return w.bb_read;
        case W_BB_BUSY: return w.bb_busy ? 1 : 0;
        case W_RF_DATA2: return w.rf_data2;
        case W_RF_DATA1: return w.rf_data1;
        case W_RF_BUSY: return w.rf_busy ? 1 : 0;
        // The pins change only at events or by the driver's own writes. The channel measurement (0x027ec488) samples them again and again, through the driver's task queue, until its alarm ends
        // the sampling, and translated code takes no time: a second read at the same moment waits for the next event, as a polling loop does. The measurement's result is the share of samples with a
        // carrier, so with nobody in range it is 0 however many samples there are; only their number depends on this wait.
        case W_RF_PINS:
            while (w.pins_read_at == m.now && m.current_cpu == 1) m.cpu_yield(1, Wait::poll);
            w.pins_read_at = m.now;
            return w.at(offset);
        case W_RXTX_ADDR: {  // the halfword being sent
            if (w.slot < 0 || w.phase == Wifi::Phase::preamble || w.phase == Wifi::Phase::expiry) return w.at(offset);
            if (w.phase != Wifi::Phase::frame) return 0xFC0;
            return (w.address / 2 + std::min<u32>(static_cast<u32>(us_of_cycles(m.now - w.phase_start)) / (2 * w.us_per_byte), w.length / 2)) & 0xFFF;
        }
    }
    return w.at(offset);
}

void reg_write(Machine& m, Wifi& w, u32 offset, u32 value, u32 address) {
    const u16 v = static_cast<u16>(value);
    if (!(w.access[offset / 2] & kWrite)) wifi_stop(m, address, 2, v, true, "a write to a wireless register that is not modelled (or read-only)");
    u16& r = w.at(offset);
    switch (offset) {
        case W_MODE_RST: {
            const u16 old = r;
            r = v & 0x8001;
            apply_reset(w, v);
            if ((v & 1) && !(old & 1)) w.at(W_INTERNAL_034) = 2, w.set_status(kRfIdle);
            if ((v ^ old) & 1) set_power(m, w, Power::as_requested);
            return;
        }
        case W_MODE_WEP:
        case W_POWER_TX:
            r = v & w.mask[offset / 2];
            if (!(w.at(W_POWER_TX) & 2)) return;   // "auto sleep off": the mode decides what 4808048h holds on (melonDS)
            if ((w.at(W_MODE_WEP) & 7) == 1) w.at(W_POWER_048) |= 2;
            if ((w.at(W_MODE_WEP) & 7) == 2) w.at(W_POWER_048) = 3;
            if (offset == W_MODE_WEP && (v & 7) != 3) w.at(W_POWERSTATE) &= kPowerWaking | kPowerAsleep;
            set_power(m, w, Power::as_requested);
            return;
        case W_POWER_048:
            r = v & w.mask[offset / 2];
            if (w.at(W_POWER_TX) & 2) {
                if ((w.at(W_MODE_WEP) & 7) == 1) r |= 2;
                if ((w.at(W_MODE_WEP) & 7) == 2) r = 3;
            }
            set_power(m, w, Power::as_requested);
            return;
        case W_POWER_US:
            r = v & w.mask[offset / 2];
            update_counter(m, w);
            return;
        case W_POWERSTATE: {  // requests, taken in mode 3 only (melonDS): to sleep while awake, to wake up while asleep
            if ((w.at(W_MODE_WEP) & 7) != 3) return;
            const bool asleep = r & kPowerAsleep;
            r = static_cast<u16>((r & (kPowerWaking | kPowerAsleep)) | (v & (asleep ? kPowerWakeRequest : kPowerSleepRequest)));
            set_power(m, w, Power::as_requested);
            return;
        }
        case W_POWERFORCE:
            r = v & 0x8001;
            if (r == 0x8001) w.at(W_TXREQ_READ) = 0;   // forced to sleep: the requests are dropped (GBATEK)
            set_power(m, w, Power::as_requested);
            return;
        case W_IF: change_flags(m, w, static_cast<u16>(r & ~v), w.at(W_IE)); return;  // a 1 acknowledges
        case W_IE: change_flags(m, w, w.at(W_IF), v); return;
        case W_RXCNT:
            if (v & 0x0001) w.at(W_RXBUF_WRCSR) = w.at(W_RXBUF_WR_ADDR) & 0xFFF;   // nothing is received: the write cursor stays where the driver puts it
            if (v & 0x0080) w.at(W_TXBUF_REPLY2) = w.at(W_TXBUF_REPLY1), w.at(W_TXBUF_REPLY1) = 0;
            r = v & 0xFF0E;
            request_transmits(m, w);
            return;
        case W_TXREQ_RESET: w.at(W_TXREQ_READ) &= static_cast<u16>(~v); return;
        case W_TXREQ_SET:
            w.at(W_TXREQ_READ) |= v & 0xF;
            request_transmits(m, w);
            return;
        case W_TXBUF_RESET:
            for (int s = kLoc1; s <= kLoc3; ++s)
                if ((v >> s) & 1) w.at(kSlotPort[s]) &= static_cast<u16>(~kArmed);
            if (v & 0x40) w.at(W_TXBUF_REPLY2) &= static_cast<u16>(~kArmed);
            if (v & 0x80) w.at(W_TXBUF_REPLY1) &= static_cast<u16>(~kArmed);
            return;
        case W_TXBUF_CMD:
        case W_TXBUF_LOC1:
        case W_TXBUF_LOC2:
        case W_TXBUF_LOC3:
            r = offset == W_TXBUF_CMD && !w.command.left(m.now) ? static_cast<u16>((v & ~kArmed) | (r & kArmed)) : v;   // a command is armed only while W_CMD_COUNT has time left
            request_transmits(m, w);
            return;
        case W_US_COUNTCNT:
            r = v & 1;
            update_counter(m, w);
            return;
        case W_US_COMPARECNT:
            if (v & 2) wifi_stop(m, address, 2, v, true, "a beacon interrupt forced by W_US_COMPARECNT bit 1 is not modelled");
            r = v & 1;
            return;
        case W_US_COMPARE0:
            if (v & 1) w.beacon_blocked = true;
            r = v & 0xFC00;
            return;
        case 0x0F8: case 0x0FA: case 0x0FC: case 0x0FE: {
            const u32 shift = (offset - W_US_COUNT0) * 8;
            w.us_base = (us_now(m, w) & ~(0xFFFFull << shift)) | (static_cast<u64>(v) << shift);
            w.us_start = m.now;
            plan_counter(m, w);
            return;
        }
        case W_PRE_BEACON:
        case W_BEACON_COUNT:
            r = v;
            plan_counter(m, w);
            return;
        case W_CMD_COUNTCNT:
            r = v & 1;
            w.command.run(m.now, v & 1);
            return;
        case W_CMD_COUNT: w.command.write(m.now, v); return;
        case W_CONTENTFREE: w.contention_free.write(m.now, v); return;
        case W_BB_WRITE: w.bb_write = v & 0xFF; return;
        case W_BB_CNT: {  // index, direction (5 write, 6 read); the transfer starts here
            // GBATEK asks for W_BB_POWER to be 0 first. The driver's shutdown routine (0x027e97a8) runs a second time when the driver starts over, with the chip already off, and sets three
            // registers to what they hold already: the chip answers here as when it is on (so does melonDS).
            const u32 index = v & 0xFF, direction = v >> 12;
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
            m.schedule(m.now + 64, EventKind::Wifi, kBasebandDone);
            return;
        }
        case W_RF_DATA1: w.rf_data1 = v; return;
        case W_RF_DATA2: {  // starts the 24-bit Type 2 transfer (the synthesised firmware's RF chip type, firmware[040h] = 2)
            w.rf_data2 = v & 0xFF;
            const u32 index = (v >> 2) & 0x1F;
            if (v & 0x80) {
                w.rf_data1 = static_cast<u16>(w.rf[index]);
                w.rf_data2 = static_cast<u16>((w.rf_data2 & ~3) | ((w.rf[index] >> 16) & 3));
            } else {
                w.rf[index] = (static_cast<u32>(v & 3) << 16) | w.rf_data1;
            }
            w.rf_busy = true;
            ++m.stats.wifi_rf;
            m.schedule(m.now + 96, EventKind::Wifi, kRfDone);
            return;
        }
        case W_X_228: return;       // firmware use (bit 3), write only; no effect without a radio
        case W_CONFIG_254: return;  // read only
    }
    r = w.mask[offset / 2] ? v & w.mask[offset / 2] : v;
}

}  // namespace

void wifi_event(Machine& m, u32 arg, u64 seq) {
    Wifi& w = W(m);
    switch (arg) {
        case kBasebandDone: w.bb_busy = false; break;
        case kRfDone: w.rf_busy = false; break;
        case kWakeUpDone:
            if (w.wake_up_seq != seq) return;   // replaced or cancelled since
            w.wake_up_seq = 0;
            w.at(W_POWERSTATE) = 0;
            w.set_status(kRfListening);
            set_power(m, w, Power::as_requested);
            transmit_next(m, w);
            break;
        case kMillisecondPassed:
            if (w.millisecond_seq == seq) millisecond_passed(m, w);
            break;
        case kPreBeaconDue:
            if (w.pre_beacon_seq == seq) pre_beacon(m, w);
            break;
        case kTransmitStep:
            if (w.transmit_seq == seq) transmit_step(m, w);
            break;
    }
    m.note_change();
}

// POWCNT2 bit 1: without power nothing runs. The registers keep their values (the driver has shut down by then, and sets everything again at its next start).
void wifi_power_changed(Machine& m) {
    if (!m.wifi_state) return;
    Wifi& w = W(m);
    update_counter(m, w);
    if (m.powcnt2 & 2) return;
    w.bb_busy = w.rf_busy = false;
    w.wake_up_seq = w.transmit_seq = 0;
    w.slot = -1;
    w.at(W_TXBUSY) = 0;
}

// Whether the model implements a read or a write of a wireless address (the coverage report, boot --plan): the table that reg_read and reg_write go by.
bool wifi_models(u32 address, bool write) {
    static const Wifi table;
    if (address >= 0x04804000 && address < 0x04808000) return true;
    if (address < 0x04808000 || address >= 0x04809000) return false;
    return table.access[(address - 0x04808000) / 2] & (write ? kWrite : kRead);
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
    mix(w.bb_write), mix(w.bb_read), mix(w.rf_data1), mix(w.rf_data2), mix(w.bb_busy), mix(w.rf_busy), mix(w.counting), mix(w.us_base), mix(w.us_start), mix(w.random);
    mix(w.command.left_us), mix(w.command.since), mix(w.contention_free.left_us), mix(w.contention_free.since), mix(w.beacon_blocked);
    mix(static_cast<u64>(w.slot)), mix(static_cast<u64>(w.phase)), mix(w.address), mix(w.length), mix(w.phase_start);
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
            w.touched[offset / 2] = true;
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
