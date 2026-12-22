#include "system/observe.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <print>

#include "common/file.h"
#include "common/sha256.h"
#include "cpu/arena.h"
#include "system/devices.h"
#include "system/mic.h"
#include "system/hints.h"
#include "system/video_system.h"

namespace ndogs {

namespace {

Observer& O(Machine& m) { return *m.obs; }

u16 reg16(const Machine& m, u32 offset) {
    u16 v;
    std::memcpy(&v, &m.display_io[offset], 2);
    return v;
}
u32 reg32(const Machine& m, u32 offset) {
    u32 v;
    std::memcpy(&v, &m.display_io[offset], 4);
    return v;
}

std::string hex8(u32 v) { return std::format("0x{:08x}", v); }

// Which engine drives which screen: POWCNT1 bit 15 set puts engine A on the upper screen (GBATEK, DS Power Control).
int engine_of_screen(const Machine& m, int screen) { return ((m.powcnt1 >> 15) & 1) == (screen == 0 ? 1 : 0) ? 0 : 1; }

// A screen shows its engine's picture when the LCDs and the engine are powered and the engine's display mode is not "display off".
bool screen_enabled(const Machine& m, int screen) {
    const int engine = engine_of_screen(m, screen);
    const bool lcd = m.powcnt1 & 1, powered = engine == 0 ? (m.powcnt1 & 2) : (m.powcnt1 & 0x200);
    const u32 mode = (reg32(m, engine ? 0x1000 : 0) >> 16) & 3;
    return lcd && powered && mode != 0;
}

// What each VRAM bank is mapped as (GBATEK, DS Memory Control - VRAM; the same table memory_map.cpp maps by).
std::string vram_use(int bank, u8 cnt) {
    if (!(cnt & 0x80)) return "disabled";
    const u32 mst = cnt & 7, ofs = (cnt >> 3) & 3;
    static const char* names = "ABCDEFGHI";
    const u32 lcdc[9] = {0x06800000, 0x06820000, 0x06840000, 0x06860000, 0x06880000, 0x06890000, 0x06894000, 0x06898000, 0x068A0000};
    if (mst == 0) return std::format("LCDC at 0x{:08x}", lcdc[bank]);
    auto at = [&](const char* what, u32 base, u32 add) { return std::format("{} at 0x{:08x}", what, base + add); };
    switch (bank) {
        case 0: case 1:
            if (mst == 1) return at("engine A BG", 0x06000000, 0x20000 * ofs);
            if (mst == 2) return at("engine A OBJ", 0x06400000, 0x20000 * (ofs & 1));
            if (mst == 3) return std::format("3D texture slot {}", ofs);
            break;
        case 2:
            if (mst == 1) return at("engine A BG", 0x06000000, 0x20000 * ofs);
            if (mst == 2) return at("ARM7 work RAM", 0x06000000, 0x20000 * (ofs & 1));
            if (mst == 3) return std::format("3D texture slot {}", ofs);
            if (mst == 4) return at("engine B BG", 0x06200000, 0);
            break;
        case 3:
            if (mst == 1) return at("engine A BG", 0x06000000, 0x20000 * ofs);
            if (mst == 2) return at("ARM7 work RAM", 0x06000000, 0x20000 * (ofs & 1));
            if (mst == 3) return std::format("3D texture slot {}", ofs);
            if (mst == 4) return at("engine B OBJ", 0x06600000, 0);
            break;
        case 4:
            if (mst == 1) return at("engine A BG", 0x06000000, 0);
            if (mst == 2) return at("engine A OBJ", 0x06400000, 0);
            if (mst == 3) return "3D texture palette slots 0-3";
            if (mst == 4) return "engine A BG extended palette slots 0-3";
            break;
        case 5: case 6:
            if (mst == 1) return at("engine A BG", 0x06000000, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1));
            if (mst == 2) return at("engine A OBJ", 0x06400000, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1));
            if (mst == 3) return std::format("3D texture palette slot {}", (ofs & 1) + (ofs >> 1) * 4);
            if (mst == 4) return std::format("engine A BG extended palette slot {}", ofs * 2);
            if (mst == 5) return "engine A OBJ extended palette";
            break;
        case 7:
            if (mst == 1) return at("engine B BG", 0x06200000, 0);
            if (mst == 2) return "engine B BG extended palette slots 0-3";
            break;
        case 8:
            if (mst == 1) return at("engine B BG", 0x06200000, 0x8000);
            if (mst == 2) return at("engine B OBJ", 0x06600000, 0);
            if (mst == 3) return "engine B OBJ extended palette";
            break;
    }
    return std::format("bank {} with MST {}: not a mapping the hardware defines", names[bank], mst);
}

// ---- hashing ----------------------------------------------------------------------------------------------------------------------------

struct Hasher {
    u64 h = 0xCBF29CE484222325ull;
    void word(u64 w) {
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    void bytes(const u8* p, size_t n) {
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            u64 w;
            std::memcpy(&w, p + i, 8);
            word(w);
        }
        u64 tail = 0;
        if (i < n) std::memcpy(&tail, p + i, n - i);
        word(tail ^ (static_cast<u64>(n) << 56));
    }
};

}  // namespace

std::string describe_video_state(const Machine& m) {
    JsonWriter j;
    j.begin_object();
    const u16 pow = m.powcnt1;
    j.field("frame", m.frames).field("virtual_cycle", m.now).field("scanline", m.video_line());
    j.field("powcnt1", std::format("0x{:04x}", pow));
    j.field("lcds_enabled", (pow & 1) != 0);
    j.key("screens").begin_object();
    for (int screen = 0; screen < 2; ++screen) {
        const int engine = engine_of_screen(m, screen);
        const u32 base = engine ? 0x1000 : 0;
        const u32 dispcnt = reg32(m, base);
        const bool powered = engine == 0 ? (pow & 2) : (pow & 0x200);
        j.key(screen == 0 ? "upper" : "lower").begin_object();
        j.field("engine", engine == 0 ? "A" : "B").field("engine_powered", powered).field("display_enabled", screen_enabled(m, screen));
        const u32 display_mode = (dispcnt >> 16) & 3;
        j.field("display_mode", display_mode).field("display_mode_name", display_mode == 0 ? "display off" : display_mode == 1 ? "graphics (BG and OBJ)" : display_mode == 2 ? "VRAM display" : "main memory display");
        j.field("dispcnt", hex8(dispcnt)).field("bg_mode", dispcnt & 7);
        j.key("layers").begin_array();
        static const char* layer[] = {"BG0", "BG1", "BG2", "BG3", "OBJ", "WIN0", "WIN1", "OBJWIN"};
        for (int i = 0; i < 8; ++i)
            if ((dispcnt >> (8 + i)) & 1) j.value(layer[i]);
        j.end_array();
        if (engine == 0) j.field("bg0_is_3d", ((dispcnt >> 3) & 1) != 0);
        j.key("bgcnt").begin_array();
        for (int i = 0; i < 4; ++i) j.value(std::format("0x{:04x}", reg16(m, base + 8 + 2 * i)));
        j.end_array();
        const u16 bright = reg16(m, base + 0x6C);
        const u32 bmode = (bright >> 14) & 3;
        j.key("master_brightness").begin_object().field("raw", std::format("0x{:04x}", bright)).field("mode", bmode == 0 ? "off" : bmode == 1 ? "up (towards white)" : bmode == 2 ? "down (towards black)" : "reserved").field("factor", bright & 0x1F).end_object();
        j.end_object();
    }
    j.end_object();
    const u32 a = reg32(m, 0);
    const bool three_d = ((a >> 3) & 1) && ((a >> 8) & 1) && (pow & 4) && (pow & 8);
    j.key("three_d").begin_object().field("on", three_d).field("dispcnt_a_bg0_3d", ((a >> 3) & 1) != 0).field("rendering_engine_powered", (pow & 4) != 0).field("geometry_engine_powered", (pow & 8) != 0)
        .field("disp3dcnt", std::format("0x{:04x}", reg16(m, 0x60))).end_object();
    j.key("vram_banks").begin_array();
    static const char* names = "ABCDEFGHI";
    for (int b = 0; b < 9; ++b)
        j.begin_object().field("bank", std::string(1, names[b])).field("size", phys::kBankSize[b]).field("vramcnt", std::format("0x{:02x}", m.vramcnt[b])).field("mapped_as", vram_use(b, m.vramcnt[b])).end_object();
    j.end_array();
    j.field("vram_conflict", m.vram_conflict);
    j.end_object();
    return j.text();
}

u64 io_state_hash(Machine& m) {
    Hasher h;
    h.word(m.now);
    for (int c = 0; c < 2; ++c) {
        h.word(m.ime[c]);
        h.word(m.ie[c]);
        h.word(m.ifl[c]);
        h.word(m.dispstat_enable[c]);
        h.word(m.vcount_target[c]);
        h.word(m.keycnt[c]), h.word(m.postflg[c]);
        for (int n = 0; n < 4; ++n) {
            const auto& d = m.dma[c][n];
            h.word(d.source), h.word(d.destination), h.word(d.count), h.word(d.control), h.word(d.current_source), h.word(d.current_destination), h.word(d.current_count), h.word(d.waiting);
            const auto& t = m.timer[c][n];
            h.word(t.reload), h.word(t.control), h.word(t.base), h.word(t.start), h.word(t.running);
        }
    }
    for (int i = 0; i < 9; ++i) h.word(m.vramcnt[i]);
    h.word(m.wramcnt), h.word(m.exmemcnt), h.word(m.powcnt1), h.word(m.powcnt2), h.word(m.wifiwaitcnt), h.word(m.keyinput), h.word(m.extkeyin);
    h.word(m.arm7_slot_timing);
    for (const IoReg& r : m.regs)
        if (r.address >= 0x04000280 && r.address < 0x040002C0 && r.read) h.word(r.read(m, 0, r.address));
    for (u32 f : m.dma_fill) h.word(f);
    h.bytes(m.display_io, sizeof m.display_io);
    // the IPC
    for (int i = 0; i < 2; ++i) {
        const IpcFifo& f = m.ipc.fifo[i];
        h.word(f.head), h.word(f.count), h.word(f.last);
        for (int k = 0; k < f.count; ++k) h.word(f.data[(f.head + k) & 15]);
        h.word(m.ipc.sync_out[i]), h.word(m.ipc.sync_irq_enable[i]), h.word(m.ipc.send_empty_irq[i]), h.word(m.ipc.recv_not_empty_irq[i]), h.word(m.ipc.error[i]), h.word(m.ipc.fifo_enable[i]);
        h.word(m.ipc.sends[i]), h.word(m.ipc.receives[i]);
    }
    // the ARM7's devices
    const Arm7State& a = *m.a7;
    h.word(a.spicnt), h.word(a.spi_in), h.word(a.spi_busy), h.word(static_cast<u64>(a.flash)), h.word(a.flash_command), h.word(a.flash_address), h.word(a.flash_write_enable);
    h.bytes(a.power_regs, sizeof a.power_regs), h.word(a.power_phase), h.word(a.power_index), h.word(a.tsc_stream), h.word(a.touch_down), h.word(a.touch_x), h.word(a.touch_y), h.word(m.mic->conversions());
    h.word(a.rtc_io), h.word(a.rtc_cs), h.word(a.rtc_sck), h.word(a.rtc_bits), h.word(a.rtc_phase), h.word(a.rtc_shift), h.word(a.rtc_command), h.word(a.rtc_out), h.word(a.rtc_bytes_left);
    h.bytes(a.rtc_buffer, sizeof a.rtc_buffer), h.word(a.rtc_status1), h.word(a.rtc_status2), h.word(a.rtc_free), h.word(a.rtc_adjust), h.word(static_cast<u64>(a.rtc_offset_seconds)), h.word(a.rcnt);
    h.bytes(a.rtc_alarm1, sizeof a.rtc_alarm1), h.bytes(a.rtc_alarm2, sizeof a.rtc_alarm2);
    h.word(a.rtc_weekday_offset), h.word(a.rtc_int1_freq), h.word(a.rtc_byte), h.word(a.rtc_buffer_at), h.word(a.power_read);
    // sound
    const SoundState& s = *m.snd;
    h.word(s.spu.control()), h.word(s.spu.bias()), h.word(s.steps), h.word(s.next_index), h.word(s.mixer_scheduled), h.word(s.spu.steps());
    h.word(s.spu.power()), h.word(s.last_left), h.word(s.last_right);
    for (int i = 0; i < 16; ++i) {
        const Spu::Channel& c = s.spu.channel(i);
        h.word(c.cnt), h.word(c.sad), h.word(c.loop_pos), h.word(c.length), h.word(c.timer_reload), h.word(c.key_on), h.word(c.running), h.word(c.timer), h.word(static_cast<u64>(c.pos)), h.word(static_cast<u16>(c.sample));
        h.word(c.ended_hold), h.word(c.hold_start), h.word(static_cast<u16>(c.held)), h.word(static_cast<u32>(c.adpcm_val_loop)), h.word(static_cast<u32>(c.adpcm_index_loop));
        h.word(c.noise), h.word(static_cast<u32>(c.adpcm_val)), h.word(static_cast<u32>(c.adpcm_index)), h.word(c.adpcm_byte), h.bytes(reinterpret_cast<const u8*>(c.fifo), sizeof c.fifo), h.word(c.fifo_read), h.word(c.fifo_write), h.word(c.fifo_off), h.word(c.fifo_level);
    }
    for (int i = 0; i < 2; ++i) {
        const Spu::Capture& c = s.spu.capture(i);
        h.word(c.cnt), h.word(c.dst), h.word(c.length_words), h.word(c.timer_reload), h.word(c.timer), h.word(static_cast<u32>(c.pos)), h.bytes(reinterpret_cast<const u8*>(c.fifo), sizeof c.fifo), h.word(c.fifo_read), h.word(c.fifo_write), h.word(c.fifo_off), h.word(c.fifo_level);
    }
    // the card
    const CardState& c = *m.card;
    h.word(c.auxcnt), h.word(c.romctrl), h.bytes(c.command, sizeof c.command), h.word(c.busy), h.word(c.word_ready), h.word(c.word), h.word(c.block_bytes), h.word(c.delivered), h.word(c.kind), h.word(c.address);
    h.word(c.spi_in), h.word(c.spi_busy), h.word(static_cast<u64>(c.flash)), h.word(c.flash_command), h.word(c.flash_address), h.word(c.write_enable), h.word(c.write_in_progress), h.word(c.deep_power_down);
    h.word(c.flash_address_bytes), h.word(c.page_start), h.word(c.page_bytes);
    for (u32 i = 0; i < c.page_bytes; ++i) h.word(c.page[(c.page_start + i) & 255]);
    h.bytes(c.save.data(), c.save.size());
    // geometry
    const GeometryState& g = *m.gx;
    h.word(g.size), h.word(g.packed), h.word(g.packed_left), h.word(g.params_left), h.word(g.engine_time), h.word(g.engine.position_stack_level()), h.word(g.engine.projection_stack_level());
    h.word(g.engine.stack_error()), h.word(g.engine.polygon_count()), h.word(g.engine.vertex_count()), h.word(g.irq_mode), h.word(g.executed), h.word(g.swaps);
    h.bytes(reinterpret_cast<const u8*>(g.engine.position_matrix()), 64), h.bytes(reinterpret_cast<const u8*>(g.engine.projection_matrix()), 64), h.bytes(reinterpret_cast<const u8*>(g.engine.texture_matrix()), 64);
    h.word(g.polygons ? g.polygons->size() : 0);
    for (u32 i = 0; i < g.size; ++i) {
        const auto& e = g.ring[(g.head + i) % GeometryState::kRing];
        h.word(e.cmd), h.word(e.param);
    }
    h.bytes(g.control, sizeof g.control);
    h.word(wifi_state_hash(m));
    return h.h;
}

void Machine::configure_observer() {
    Observer& o = *obs;
    o.state_hashes = options.state_hashes;
    o.report_dir = options.report_dir;
    o.snapshot_dir = options.snapshot_dir;
    o.frame_seconds.reserve(1 << 16);
    o.marks.reserve(1 << 10);
    if (options.state_hashes) o.hashes.reserve(1 << 16);
    for (size_t at = 0; at < options.snapshot_spec.size();) {
        size_t end = options.snapshot_spec.find(',', at);
        if (end == std::string::npos) end = options.snapshot_spec.size();
        const std::string token = options.snapshot_spec.substr(at, end - at);
        at = end + 1;
        if (token.empty()) continue;
        if (token == "first-display") o.snapshot_first_display = true;
        else if (token == "first-swap") o.snapshot_first_swap = true;
        else {
            bool valid;
            const u64 frame = parse_number(token, &valid);
            if (!valid || !frame) fail_usage("--snapshot: '{}' is neither a frame number (from 1) nor first-display nor first-swap", token);
            o.snapshot_frames.push_back(frame);
        }
    }
    if (!options.watch_file.empty() && std::filesystem::exists(options.watch_file)) {
        const Tsv t = read_tsv(options.watch_file);
        const int name = t.column("name"), cpu = t.column("cpu"), address = t.column("address"), indirect = t.column("through_pointer"), width = t.column("width"), evidence = t.column("evidence");
        if (name < 0 || cpu < 0 || address < 0 || indirect < 0 || width < 0) fail("watch.tsv: needs the columns name, cpu, address, through_pointer and width");
        for (const auto& row : t.rows) {
            if (row.size() <= static_cast<size_t>(std::max({name, cpu, address, indirect, width}))) fail("incomplete watch.tsv row");
            Observer::Watch w;
            w.name = row[name];
            w.cpu = row[cpu] == "arm7" ? 1 : 0;
            w.address = static_cast<u32>(parse_number(row[address]));
            w.indirect = row[indirect] == "1";
            w.width = static_cast<u32>(parse_number(row[width]));
            if (w.width != 1 && w.width != 2 && w.width != 4) fail("watch.tsv: width must be 1, 2 or 4 (row '{}')", w.name);
            if (evidence >= 0 && row.size() > static_cast<size_t>(evidence)) w.evidence = row[evidence];
            o.watches.push_back(std::move(w));
        }
    }
    o.snapshots = o.snapshot_first_display || o.snapshot_first_swap || !o.snapshot_frames.empty();
    o.snapshots_asked = o.snapshots;
    if (options.frame_capture_request && !o.snapshots) {
        // play: room for one F9 capture's recording, made now so that the request allocates nothing on this thread
        o.dma_log.reserve(1 << 14);
        o.gx_since_swap.reserve(1 << 18);
        o.gx_previous_frame.reserve(1 << 18);
    }
    if (o.snapshots) {
        o.dma_log.reserve(1 << 14);
        o.gx_since_swap.reserve(1 << 20);
        o.gx_previous_frame.reserve(1 << 20);
    }
}

void observe_vblank(Machine& m) {
    Observer& o = O(m);
    const u64 f = m.frames;
    if (o.frame_seconds.size() < o.frame_seconds.capacity()) o.frame_seconds.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - m.run_start).count());

    if (f % 100 == 0 && o.marks.size() < o.marks.capacity()) {
        Observer::Mark mark;
        mark.frame = f, mark.scheduler_rounds = m.scheduler_rounds, mark.slices = m.cpu[0].slices + m.cpu[1].slices, mark.events = m.events_fired;
        for (int k = 0; k < 9; ++k) mark.events_by_kind[k] = m.events_by_kind[k];
        mark.host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m.run_start).count();
        o.marks.push_back(mark);
    }

    // Watched variables.
    for (Observer::Watch& w : o.watches) {
        u32 address = w.address;
        auto in_main_ram = [](u32 a, u32 width) { return a >= 0x02000000 && a <= 0x03000000 - width; };
        u32 value = 0xFFFFFFFF;
        bool ok = in_main_ram(address, w.indirect ? 4 : w.width);
        if (ok && w.indirect) {
            std::memcpy(&address, arena_ptr(w.cpu == 0 ? Cpu::arm9 : Cpu::arm7, address), 4);
            ok = in_main_ram(address, w.width);
        }
        if (ok) {
            value = 0;
            std::memcpy(&value, arena_ptr(w.cpu == 0 ? Cpu::arm9 : Cpu::arm7, address), w.width);
        }
        if (w.runs.empty() || w.runs.back().value != value) {
            if (w.runs.size() < 256) w.runs.push_back({value, f, f});
        } else {
            w.runs.back().last = f;
        }
    }

    // The first frames.
    bool first_display_now = false, first_swap_now = false;
    for (int screen = 0; screen < 2; ++screen)
        if (o.first_display_frame[screen] < 0 && screen_enabled(m, screen)) {
            o.first_display_frame[screen] = static_cast<s64>(f);
            if (o.state_first_display.empty()) {
                o.state_first_display = describe_video_state(m);
                first_display_now = true;
            }
        }
    if (o.swap_pending) {
        if (o.first_swap_effect_frame < 0) {
            o.first_swap_effect_frame = static_cast<s64>(f);
            o.state_first_swap = describe_video_state(m);
            first_swap_now = true;
        }
        o.swap_pending = false;
    }

    // The state hashes.
    if (o.state_hashes) {
        Observer::HashRow row;
        row.frame = f, row.now = m.now;
        auto region = [&](u32 offset, u32 size) {
            Hasher h;
            h.bytes(m.mem.physical(offset), size);
            return h.h;
        };
        row.main_ram = region(phys::kMainRam, phys::kMainRamSize);
        row.shared_wram = region(phys::kSharedWram, phys::kSharedWramSize);
        row.arm7_wram = region(phys::kArm7Wram, phys::kArm7WramSize);
        row.vram = region(phys::kVram, phys::kVramSize);
        row.palette = region(phys::kPalette, 0x800);
        row.oam = region(phys::kOam, 0x800);
        row.io = io_state_hash(m);
        Hasher all;
        for (u64 v : {row.now, row.main_ram, row.shared_wram, row.arm7_wram, row.vram, row.palette, row.oam, row.io}) all.word(v);
        all.word(region(phys::kItcm, phys::kItcmSize));
        all.word(region(phys::kDtcm, phys::kDtcmSize));
        row.all = all.h;
        o.hashes.push_back(row);
    }

    // Play's F9: start recording, and a few frames on write the capture where the window build keeps its debug files.
    if (std::atomic<u32>* request = m.options.frame_capture_request) {
        const u32 r = request->load(std::memory_order_acquire);
        if (r == 1 && !o.debug_tracking) {
            o.debug_tracking = true;
            o.debug_capture_at = f + 3;   // the next frame's stream starts at a swap and ends at the next one: three VBlanks cover it whatever the game's rate
            if (!o.snapshots) {
                o.snapshots = true;
                o.gx_since_swap.clear(), o.gx_previous_frame.clear(), o.dma_log.clear();
                o.gx_overflow = o.dma_overflow = false;
            }
        } else if (o.debug_tracking && f >= o.debug_capture_at) {
            video_sync_captures(m);   // a display capture the game has not read back yet is in VRAM as the capture made it
            const std::filesystem::path saved = o.snapshot_dir;
            o.snapshot_dir = m.options.debug_dir;
            u32 written = static_cast<u32>(f & 0x7FFFFFFF);
            try {
                snapshot_write(m, "f9");
                const s32 px = m.options.debug_pixel ? m.options.debug_pixel->load(std::memory_order_relaxed) : -1;
                if (px >= 0) {
                    const std::string text = std::format("screen\tx\ty\n{}\t{}\t{}\n", (px >> 16) ? "bottom" : "top", px & 0xFF, (px >> 8) & 0xFF);
                    write_text(m.options.debug_dir / std::format("frame_{:06}_f9", f) / "pixel.tsv", text);
                }
            } catch (const std::exception& e) {   // a full disk: the player's game goes on
                std::println(stderr, "frame capture: NOT written: {}", e.what());
                written = 0;
            }
            o.snapshot_dir = saved;
            o.debug_tracking = false;
            if (!o.snapshots_asked) o.snapshots = false;
            request->store(0x80000000u | written, std::memory_order_release);   // done: the frame it was written for, 0 when it could not be
        }
    }

    // Snapshots.
    if (o.snapshots) {
        std::string tag;
        auto add = [&](const char* t) { tag += (tag.empty() ? "" : "+") + std::string(t); };
        if (std::find(o.snapshot_frames.begin(), o.snapshot_frames.end(), f) != o.snapshot_frames.end()) add("frame");
        if (first_display_now && o.snapshot_first_display) add("first-display");
        if (first_swap_now && o.snapshot_first_swap) add("first-swap");
        if (!tag.empty()) snapshot_write(m, tag);
        o.dma_log.clear();
        o.dma_overflow = false;
    }
}

void observe_display_write(Machine& m, int cpu, u32 offset, u8 width, u32 value) { video_log_write(m, cpu, offset, width, value); }

void observe_dma(Machine& m, int cpu, int channel, const Machine::DmaChannel& d, u32 units) {
    Observer& o = O(m);
    if (!o.snapshots) return;
    if (o.dma_log.size() == o.dma_log.capacity()) {
        o.dma_overflow = true;
        return;
    }
    o.dma_log.push_back({static_cast<u16>(m.video_line()), static_cast<u8>(cpu), static_cast<u8>(channel), d.control, d.current_source, d.current_destination, units});
}

void observe_gx(Machine& m, u32 command, u32 parameter) {
    Observer& o = O(m);
    if (command == 0x50) {
        if (o.first_swap_executed_frame < 0) {
            o.first_swap_executed_frame = static_cast<s64>(m.frames);
            o.first_swap_cycle = m.now;
        }
        o.swap_pending = true;
    }
    if (!o.snapshots) return;
    if (o.gx_since_swap.size() == o.gx_since_swap.capacity()) {
        o.gx_overflow = true;
    } else {
        o.gx_since_swap.push_back({command, parameter});
    }
    if (command == 0x50) {  // the stream that produced the picture the swap shows is complete
        o.gx_previous_frame.swap(o.gx_since_swap);
        o.gx_since_swap.clear();
    }
}

void observe_timer(Machine& m, int cpu, int timer, u16 reload, u16 control, bool is_reload) {
    Observer& o = O(m);
    auto& seen = o.timer_seen[cpu][timer];
    for (auto& s : seen)
        if (s.is_reload == is_reload && (is_reload ? s.reload == reload : s.control == control)) {
            ++s.count;
            return;
        }
    if (seen.size() < 16) seen.push_back({reload, control, m.frames, 1, is_reload});
}

void observe_card_block(Machine& m) { O(m).last_load_frame = m.frames; }

}  // namespace ndogs

namespace ndogs {

// ---- snapshots ----------------------------------------------------------------------------------------------------------------------------
// knowledge/snapshot_format.txt documents the layout: a directory per snapshot, one raw file per piece of video state and a manifest.json that lists them.

void snapshot_write(Machine& m, const std::string& tag) {
    Observer& o = O(m);
    VideoSystem& v = *m.video;
    const video::FrameInput& in = *v.input;
    namespace fs = std::filesystem;
    const fs::path dir = o.snapshot_dir / std::format("frame_{:06}_{}", m.frames, tag);
    fs::create_directories(dir);
    struct Piece {
        std::string file, what;
        std::vector<u8> bytes;
    };
    std::vector<Piece> pieces;
    auto add = [&](std::string file, std::string what, const u8* p, size_t n) { pieces.push_back({std::move(file), std::move(what), std::vector<u8>(p, p + n)}); };
    // The fixed header the replay reads: little endian, 64 bytes.
    {
        u8 state[80] = {};
        std::memcpy(state, "NDSNAP03", 8);
        auto put = [&](u32 at, u64 value, u32 bytes) { for (u32 i = 0; i < bytes; ++i) state[at + i] = static_cast<u8>(value >> (8 * i)); };
        put(8, 3, 4);                                        // version
        put(12, m.frames, 8);
        put(20, m.now, 8);
        put(28, in.powcnt1.back(), 2);
        for (int b = 0; b < 9; ++b) state[30 + b] = m.vramcnt[b];
        put(40, in.dispcapcnt, 4);
        state[44] = v.latch_before.active[0], state[45] = v.latch_before.active[1];
        put(48, in.palette_versions.size(), 4);
        put(52, in.oam_versions.size(), 4);
        for (int b = 0; b < 9; ++b) state[56 + b] = v.base_vramcnt[b];
        put(66, v.base_powcnt1, 2);
        put(68, sizeof(gx::Polygon), 4);
        put(72, in.polygons3d ? in.polygons3d->size() : 0, 4);
        put(76, sizeof(gx::RenderRegisters), 4);
        add("state.bin", "80 bytes: 'NDSNAP03', u32 version 3 at 8, u64 frame at 12, u64 virtual cycle at 20, u16 POWCNT1 at 28 and u8 VRAMCNT_A-I at 30-38 (both as this frame ends), u32 DISPCAPCNT at 40 (at line 0 of the frame), the two engines' window Y latches at 44-45 (before the frame), u32 palette version count at 48, u32 OAM version count at 52, u8 VRAMCNT_A-I at 56-64 and u16 POWCNT1 at 66 as the previous VBlank left them (the state the frame's register log starts from), u32 sizeof(Polygon) at 68, u32 polygon count at 72, u32 sizeof(RenderRegisters) at 76", state, sizeof state);
    }
    add("regs_engine_a.bin", "the 0x70 bytes of engine A's registers at this VBlank (address 0x04000000 + offset); DISPSTAT and VCOUNT are not 2D registers and are not here", &m.display_io[0], 0x70);
    add("regs_engine_b.bin", "the 0x70 bytes of engine B's registers at this VBlank (address 0x04001000 + offset)", &m.display_io[0x1000], 0x70);
    add("regs_base_engine_a.bin", "engine A's registers at the previous VBlank (the state the frame's register log starts from)", v.base_regs[0], 0x70);
    add("regs_base_engine_b.bin", "engine B's registers at the previous VBlank", v.base_regs[1], 0x70);
    static const char* letters = "abcdefghi";
    for (int b = 0; b < 9; ++b) add(std::format("vram_bank_{}.bin", letters[b]), "the bank's raw bytes as they were when the visible lines began (the renderers' input), whatever its mapping (see manifest vram_banks)", in.vram_data() + video::kBankOffset[b], video::kBankSize[b]);
    for (size_t i = 0; i < in.palette_versions.size(); ++i) add(std::format("palette_v{}.bin", i), i == 0 ? "2048 bytes: engine A's BG palette 0x000 and OBJ palette 0x200 (256 colours of 15 bits each), engine B's BG 0x400 and OBJ 0x600, at line 0" : "a later palette version: the contents from the first scanline that used it", in.palette_versions[i].data(), 0x800);
    for (size_t i = 0; i < in.oam_versions.size(); ++i) add(std::format("oam_v{}.bin", i), i == 0 ? "2048 bytes: 128 OBJ attribute entries of 8 bytes for engine A (0x000-0x3FF) and for engine B (0x400-0x7FF), at line 0" : "a later OAM version", in.oam_versions[i].data(), 0x800);
    {
        std::vector<u8> lines(2 * video::kHeight);
        for (u32 y = 0; y < video::kHeight; ++y) lines[y] = in.palette_version[y], lines[video::kHeight + y] = in.oam_version[y];
        pieces.push_back({"line_versions.bin", "384 bytes: for each scanline 0-191 the palette version, then for each the OAM version, that scanline is drawn with", std::move(lines)});
    }
    static const std::vector<gx::Polygon> no_polygons;
    const std::vector<gx::Polygon>& polygons3d = in.polygons3d ? *in.polygons3d : no_polygons;
    add("gx_polygons.bin", "the polygon list the rendering engine draws this frame (the one the last SWAP_BUFFERS handed over), as raw video/gx.h Polygon structs of the size state.bin gives: drawing order, 9-bit colours, 12.4 texture coordinates, Z and W", reinterpret_cast<const u8*>(polygons3d.data()), polygons3d.size() * sizeof(gx::Polygon));
    add("gx_render_regs.bin", "the registers the renderer latched with that list (raw video/gx.h RenderRegisters): DISP3DCNT, alpha reference, clear colour and depth, fog, edge and toon tables", reinterpret_cast<const u8*>(&in.regs3d), sizeof(gx::RenderRegisters));
    add("gx_control.bin", "0x400 bytes, byte i is the 3D control register byte at 0x04000000 + i (EDGE_COLOR 0x330, ALPHA_TEST_REF 0x340, CLEAR_COLOR 0x350, CLEAR_DEPTH 0x354, CLRIMAGE_OFFSET 0x356, FOG_COLOR 0x358, FOG_OFFSET 0x35C, FOG_TABLE 0x360, TOON_TABLE 0x380, DISP_1DOT_DEPTH 0x610 stored at 0x210); DISP3DCNT is in regs_engine_a.bin at 0x60", m.gx->control, sizeof m.gx->control);
    add("gx_commands_since_swap.bin", "records of 8 bytes (u32 command id, u32 parameter): the geometry commands the engine executed since the previous SWAP_BUFFERS, in order (commands without a parameter have 0)", reinterpret_cast<const u8*>(o.gx_since_swap.data()), o.gx_since_swap.size() * sizeof(GxRecord));
    add("gx_commands_previous_frame.bin", "the same records for the stream that ended with the previous SWAP_BUFFERS (the last record is that SWAP_BUFFERS, id 0x50): the commands that produced the picture the swap shows", reinterpret_cast<const u8*>(o.gx_previous_frame.data()), o.gx_previous_frame.size() * sizeof(GxRecord));
    add("display_writes.bin", "records of 12 bytes (u16 scanline, u16 register offset: 0x000-0x06F engine A, 0x1000-0x106F engine B, 0x2000 POWCNT1, 0x2100 + bank VRAMCNT, u8 width in bytes, u8 source 0 ARM9 / 1 ARM7 / 2 DMA, u16 reserved, u32 value): every 2D register write since the previous VBlank, in order; scanline 192-262 is the previous VBlank (it sets this frame up), 0-191 this frame's visible lines. A write takes effect on the next scanline", reinterpret_cast<const u8*>(v.log.data()), v.log.size() * sizeof(video::RegWrite));
    add("dma_log.bin", "records of 20 bytes (u16 scanline, u8 cpu 0 ARM9 / 1 ARM7, u8 channel, u32 control, u32 source, u32 destination, u32 units): every DMA transfer since the previous VBlank", reinterpret_cast<const u8*>(o.dma_log.data()), o.dma_log.size() * sizeof(DmaRecord));

    u64 total = 0;
    JsonWriter j;
    j.begin_object();
    j.field("format", "ndogs-video-snapshot").field("version", 3).field("frame", m.frames).field("virtual_cycle", m.now).field("scanline", m.video_line()).field("tag", tag);
    j.field("taken", "at the start of the VBlank that ends this frame's visible lines: the inputs the frame was composed from (VRAM as the lines began, the palette and OAM versions, the registers at the previous VBlank and the log of writes since) and the other video state");
    j.key("files").begin_array();
    for (const Piece& p : pieces) {
        write_file(dir / p.file, p.bytes);
        total += p.bytes.size();
        j.begin_object().field("file", p.file).field("bytes", p.bytes.size()).field("sha256", hex(Sha256::of(p.bytes))).field("what", p.what).end_object();
    }
    j.end_array();
    j.field("dma_log_overflowed", o.dma_overflow).field("geometry_stream_overflowed", o.gx_overflow);
    j.key("video_state").json(describe_video_state(m));
    j.end_object();
    write_text(dir / "manifest.json", j.text());
    o.written.push_back({m.frames, tag, display(dir), total});
}

// ---- reports ------------------------------------------------------------------------------------------------------------------------------

void observe_finish(Machine& m) {
    Observer& o = O(m);
    if (!o.state_hashes || o.hashes.empty()) return;
    std::string text = "frame\tvirtual_cycle\tmain_ram\tshared_wram\tarm7_wram\tvram\tpalette\toam\tio\tall\n";
    for (const auto& r : o.hashes)
        text += std::format("{}\t{}\t{:016x}\t{:016x}\t{:016x}\t{:016x}\t{:016x}\t{:016x}\t{:016x}\t{:016x}\n", r.frame, r.now, r.main_ram, r.shared_wram, r.arm7_wram, r.vram, r.palette, r.oam, r.io, r.all);
    std::filesystem::create_directories(o.report_dir);
    write_text(o.report_dir / "state_hashes.tsv", text);
}

namespace {

struct Stats {
    double mean = 0, median = 0, p99 = 0, max = 0;
    size_t n = 0;
};
Stats stats_of(std::vector<double> v) {
    Stats s;
    s.n = v.size();
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / static_cast<double>(v.size());
    s.median = v[v.size() / 2];
    s.p99 = v[std::min(v.size() - 1, static_cast<size_t>(static_cast<double>(v.size()) * 0.99))];
    s.max = v.back();
    return s;
}

void write_stats(JsonWriter& j, const char* name, const Stats& s) {
    j.key(name).begin_object().field("frames", s.n).field("mean_ms", s.mean * 1e3).field("median_ms", s.median * 1e3).field("p99_ms", s.p99 * 1e3).field("max_ms", s.max * 1e3).end_object();
}

}  // namespace

void observe_report(Machine& m, JsonWriter& json) {
    Observer& o = O(m);
    json.key("first_frame").begin_object();
    json.key("first_swap_buffers").begin_object();
    if (o.first_swap_executed_frame >= 0) {
        json.field("executed_in_frame", o.first_swap_executed_frame).field("takes_effect_at_vblank_of_frame", o.first_swap_effect_frame).field("virtual_cycle", o.first_swap_cycle);
    } else {
        json.field("executed", false);
    }
    json.end_object();
    json.key("first_display_enabled_frame").begin_object();
    json.field("upper_screen", o.first_display_frame[0]).field("lower_screen", o.first_display_frame[1]);
    json.end_object();
    if (!o.state_first_display.empty()) json.key("video_state_at_first_display_enabled_frame").json(o.state_first_display);
    if (!o.state_first_swap.empty()) json.key("video_state_at_first_swap_buffers_frame").json(o.state_first_swap);
    json.end_object();

    json.key("watch").begin_array();
    for (const auto& w : o.watches) {
        json.begin_object().field("name", w.name).field("evidence", w.evidence).field("cpu", w.cpu == 0 ? "arm9" : "arm7").field("address", hex8(w.address)).field("through_pointer", w.indirect);
        json.key("runs").begin_array();
        for (const auto& r : w.runs) json.begin_object().field("value", r.value == 0xFFFFFFFF ? std::string("unset") : std::format("{}", r.value)).field("first_frame", r.first).field("last_frame", r.last).end_object();
        json.end_array().end_object();
    }
    json.end_array();

    json.key("timer_writes").begin_array();
    for (int c = 0; c < 2; ++c)
        for (int t = 0; t < 4; ++t) {
            const auto& seen = o.timer_seen[c][t];
            if (seen.empty()) continue;
            json.begin_object().field("cpu", c == 0 ? "arm9" : "arm7").field("timer", t);
            json.key("distinct_writes").begin_array();
            for (const auto& s : seen)
                json.begin_object().field(s.is_reload ? "reload" : "control", std::format("0x{:04x}", s.is_reload ? s.reload : s.control)).field("first_frame", s.first_frame).field("times", s.count).end_object();
            json.end_array().end_object();
        }
    json.end_array();

    if (o.state_hashes) {
        std::string series;
        for (const auto& r : o.hashes) series += std::format("{:016x}", r.all);
        json.key("state_hashes").begin_object().field("file", display(o.report_dir / "state_hashes.tsv")).field("frames", o.hashes.size())
            .field("series_sha256", hex(Sha256::of(std::span(reinterpret_cast<const u8*>(series.data()), series.size())))).end_object();
    }
    json.key("snapshots").begin_array();
    for (const auto& s : o.written) json.begin_object().field("frame", s.frame).field("tag", s.tag).field("directory", s.directory).field("bytes", s.bytes).end_object();
    json.end_array();

    json.key("marks_every_100_frames").begin_array();
    for (const auto& k : o.marks) {
        json.begin_object().field("frame", k.frame).field("host_seconds", k.host_seconds).field("scheduler_rounds", k.scheduler_rounds).field("slices", k.slices).field("events", k.events);
        static const char* names[] = {"line", "hblank", "wake", "timer", "spi", "sound", "card", "wifi", "geometry"};
        json.key("events_by_source").begin_object();
        for (int i = 0; i < 9; ++i) json.field(names[i], k.events_by_kind[i]);
        json.end_object().end_object();
    }
    json.end_array();
    // The host time of each frame (a frame's cost is the time between two VBlanks; the first includes boot).
    json.key("frame_cost").begin_object();
    if (o.frame_seconds.size() > 2) {
        std::vector<double> all, steady, loading;
        const u64 steady_from = o.last_load_frame + 1;  // the frames after the card's last block
        for (size_t i = 1; i < o.frame_seconds.size(); ++i) {
            const double dt = o.frame_seconds[i] - o.frame_seconds[i - 1];
            all.push_back(dt);
            ((i + 1) >= steady_from ? steady : loading).push_back(dt);
        }
        json.field("note", "host seconds between consecutive VBlanks; the first frame (which includes boot) is left out; `steady` is the frames after the card's last block read");
        json.field("steady_state_from_frame", steady_from);
        write_stats(json, "all_frames", stats_of(all));
        write_stats(json, "loading_frames", stats_of(loading));
        write_stats(json, "steady_state_frames", stats_of(steady));
    }
    json.end_object();
}

}  // namespace ndogs
