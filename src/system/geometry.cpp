// The geometry engine's command side (DESIGN.txt sections 3 and 4): see GeometryState in devices.h for what is and is not modelled.

#include <algorithm>
#include <bit>
#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "cpu/stop.h"
#include "system/devices.h"
#include "system/observe.h"

namespace ndogs {

namespace {

GeometryState& G(Machine& m) { return *m.gx; }

struct Command {
    u8 id;
    u8 params;     // parameter words (a command without parameters takes one dummy FIFO entry)
    u16 cycles;    // GBATEK, DS 3D I/O Map, in 33.51 MHz cycles
    u32 port;      // the direct command port (0 for NOP)
    const char* name;
};

constexpr Command kCommands[] = {
    {0x00, 0, 1, 0, "NOP"},
    {0x10, 1, 1, 0x04000440, "MTX_MODE"}, {0x11, 0, 17, 0x04000444, "MTX_PUSH"}, {0x12, 1, 36, 0x04000448, "MTX_POP"}, {0x13, 1, 17, 0x0400044C, "MTX_STORE"},
    {0x14, 1, 36, 0x04000450, "MTX_RESTORE"}, {0x15, 0, 19, 0x04000454, "MTX_IDENTITY"}, {0x16, 16, 34, 0x04000458, "MTX_LOAD_4x4"}, {0x17, 12, 30, 0x0400045C, "MTX_LOAD_4x3"},
    {0x18, 16, 35, 0x04000460, "MTX_MULT_4x4"}, {0x19, 12, 31, 0x04000464, "MTX_MULT_4x3"}, {0x1A, 9, 28, 0x04000468, "MTX_MULT_3x3"}, {0x1B, 3, 22, 0x0400046C, "MTX_SCALE"},
    {0x1C, 3, 22, 0x04000470, "MTX_TRANS"}, {0x20, 1, 1, 0x04000480, "COLOR"}, {0x21, 1, 9, 0x04000484, "NORMAL"}, {0x22, 1, 1, 0x04000488, "TEXCOORD"},
    {0x23, 2, 9, 0x0400048C, "VTX_16"}, {0x24, 1, 8, 0x04000490, "VTX_10"}, {0x25, 1, 8, 0x04000494, "VTX_XY"}, {0x26, 1, 8, 0x04000498, "VTX_XZ"}, {0x27, 1, 8, 0x0400049C, "VTX_YZ"},
    {0x28, 1, 8, 0x040004A0, "VTX_DIFF"}, {0x29, 1, 1, 0x040004A4, "POLYGON_ATTR"}, {0x2A, 1, 1, 0x040004A8, "TEXIMAGE_PARAM"}, {0x2B, 1, 1, 0x040004AC, "PLTT_BASE"},
    {0x30, 1, 4, 0x040004C0, "DIF_AMB"}, {0x31, 1, 4, 0x040004C4, "SPE_EMI"}, {0x32, 1, 6, 0x040004C8, "LIGHT_VECTOR"}, {0x33, 1, 1, 0x040004CC, "LIGHT_COLOR"},
    {0x34, 32, 32, 0x040004D0, "SHININESS"}, {0x40, 1, 1, 0x04000500, "BEGIN_VTXS"}, {0x41, 0, 1, 0x04000504, "END_VTXS"}, {0x50, 1, 392, 0x04000540, "SWAP_BUFFERS"},
    {0x60, 1, 1, 0x04000580, "VIEWPORT"}, {0x70, 3, 103, 0x040005C0, "BOX_TEST"}, {0x71, 2, 9, 0x040005C4, "POS_TEST"}, {0x72, 1, 5, 0x040005C8, "VEC_TEST"},
};

// Command ids to their row of kCommands (every FIFO entry is looked up as it starts: a table, not a search).
struct CommandTable {
    const Command* by_id[256] = {};
    constexpr CommandTable() {
        for (const Command& c : kCommands) by_id[c.id] = &c;
    }
};
constexpr CommandTable kCommandTable;

const Command* find_command(u8 id) { return kCommandTable.by_id[id]; }

u32 entries_of(const Command& c) { return c.params ? c.params : 1; }

// A command's time also depends on the commands before it (GBATEK, DS 3D I/O Map): MTX_MULT and MTX_TRANS take 30 more cycles in matrix mode 2 (they run on both matrices), and NORMAL takes
// 9 to 12 by the lights enabled at BEGIN_VTXS (melonDS GPU3D.cpp CalculateLighting: one more for each light after the first). The state starts as the engine's; next_visible carries it on
// through commands the engine has not run yet.
struct CommandTimes {
    u32 mode, attr, begun;
    explicit CommandTimes(const gx::GeometryEngine& e) : mode(e.matrix_mode()), attr(e.polygon_attr()), begun(e.begun_polygon_attr()) {}
    // The time of `c`, whose first parameter is `param`, and then what it changes for the commands after it.
    u32 next(const Command& c, u32 param) {
        switch (c.id) {
            case 0x10: mode = param & 3; break;
            case 0x18: case 0x19: case 0x1A: case 0x1C: return c.cycles + (mode == 2 ? 30u : 0u);
            case 0x21: return c.cycles + std::max(std::popcount(begun & 0xF), 1) - 1;
            case 0x29: attr = param; break;
            case 0x40: begun = attr; break;
        }
        return c.cycles;
    }
};

u64 next_vblank_after(const Machine& m, u64 t) {
    const u64 into_frame = (t - m.frame_origin) % kCyclesPerFrame;
    const u64 vblank = static_cast<u64>(kVisibleLines) * kCyclesPerLine;
    return t - into_frame + (into_frame < vblank ? vblank : kCyclesPerFrame + vblank);
}

u32 fifo_count(const GeometryState& g) { return g.size > 4 ? g.size - 4 : 0; }  // the pipe holds the first four entries (GBATEK, DS 3D Geometry Commands)

void execute(Machine& m, GeometryState& g, const Command& c, u64 start) {
    // The command's parameters, from its FIFO entries (a command without parameters took one dummy entry).
    u32 params[32] = {};
    const u32 n = entries_of(c);
    for (u32 i = 0; i < n && i < 32; ++i) params[i] = g.ring[(g.head + i) % GeometryState::kRing].param;
    ++g.executed;
    ++m.stats.geometry_commands;
    observe_gx(m, c.id, c.params ? params[0] : 0);
    if (m.obs->snapshots)
        for (u32 i = 1; i < n; ++i) observe_gx(m, c.id, params[i]);
    if (!g.tick_origin) g.tick_origin = __rdtsc(), g.clock_origin = std::chrono::steady_clock::now();
    const u64 t0 = __rdtsc();
    g.engine.command(c.id, params);
    g.engine_ticks += __rdtsc() - t0;
    ++g.engine_commands_timed;
    switch (c.id) {
        case 0x11: case 0x12: --g.stack_queued; g.stack_busy_until = start + c.cycles; break;   // the matrix stack is busy while it moves matrices (GXSTAT bit 14)
        case 0x50: {
            ++g.swaps;
            ++m.stats.geometry_swaps;
            // Count the depth modes requested by the game. Each swap sets the next list's mode.
            const u32 depth_bit = (c.params ? params[0] : 0) & 2;
            if (depth_bit) ++m.stats.swaps_w_buffering;
            if (g.swaps > 1 && depth_bit != g.last_swap_depth_bit && ++m.stats.swap_depth_mode_changes == 1)
                m.stats.swap_depth_mode_first_change_swap = g.swaps, m.stats.swap_depth_mode_first_change_frame = m.frames + 1;
            g.last_swap_depth_bit = depth_bit;
            g.engine_time = std::max(g.engine_time, next_vblank_after(m, start));  // the engine is held until the VBlank that swaps, however close it is (GBATEK); geometry_vblank frees it
            return;
        }
        case 0x70: case 0x71: case 0x72: g.test_queued -= n; g.test_busy_until = start + c.cycles; break;           // GXSTAT bit 0: a test command is running
    }
    // DISP3DCNT bit 13: polygon or vertex RAM overflowed (the engine dropped a polygon).
    if (g.engine.ram_overflowed()) {
        m.display_io[0x60 + 1] |= 0x20;
        g.engine.clear_ram_overflow();
    }
}

// Starts every command that can start by `now`; returns the time of the next start if one is waiting, else 0. Commands run lazily: the engine is brought up to date whenever its state
// is read or changed (GXSTAT, the results, the controls that affect it, the VBlank) and at the moments next_visible names, never later than the hardware would have run them.
u64 advance(Machine& m, u64 now) {
    GeometryState& g = G(m);
    for (;;) {
        if (g.size == 0 || g.engine.locked()) return 0;
        if (g.engine.swap_requested()) return g.engine_time;   // what follows a SWAP_BUFFERS belongs to the next list: not even a start at the VBlank itself comes before the swap
        const Command* c = find_command(g.ring[g.head].cmd);
        const u32 need = entries_of(*c);
        if (g.size < need) return 0;  // the parameters are still to come
        const u64 start = std::max(g.engine_time, g.ring[(g.head + need - 1) % GeometryState::kRing].arrival);
        if (start > now) return start;
        const u32 cycles = CommandTimes(g.engine).next(*c, g.ring[g.head].param);
        execute(m, g, *c, start);
        g.engine_time = std::max(g.engine_time, start + cycles);
        g.head = (g.head + need) % GeometryState::kRing;
        g.size -= need;
    }
}

bool gx_dma_waits(Machine& m) {
    for (const Machine::DmaChannel& d : m.dma[0])
        if (d.waiting && ((d.control >> 11) & 7) == 7) return true;
    return false;
}

// The next moment (after now; 0 for none) at which the engine's state changes in a way the guest sees without reading a register: a command that takes the FIFO below half full (the
// GXFIFO IRQ and DMA; while a DMA or the IRQ waits, every command below half full), one that empties it, a matrix stack, test or swap command (GXSTAT bits 0, 1, 14; the swap holds the
// engine), the end of a stack or test command's busy time, and the moment the engine falls idle (GXSTAT bit 27). The commands in between run at the next of these or at a read, at
// their own start times: nothing observes them earlier, so the scheduler is not woken for each. Expects advance(m, m.now) to have run.
u64 next_visible(Machine& m) {
    GeometryState& g = G(m);
    u64 best = 0;
    auto consider = [&](u64 t) {
        if (t > m.now && (!best || t < best)) best = t;
    };
    consider(g.stack_busy_until);
    consider(g.test_busy_until);
    if (g.engine.locked()) return best;   // until the VBlank, which runs geometry_event
    const bool eager = gx_dma_waits(m) || g.irq_mode == 1;
    u32 size = g.size, head = g.head;
    u64 engine = g.engine_time;
    CommandTimes times(g.engine);
    while (size) {
        const Command* c = find_command(g.ring[head].cmd);
        const u32 need = entries_of(*c);
        if (size < need) return best;   // its parameters are still to come: the write that completes them arms the next event
        const u64 start = std::max(engine, g.ring[(head + need - 1) % GeometryState::kRing].arrival);
        const u32 before = size > 4 ? size - 4 : 0;
        size -= need;
        const u32 after = size > 4 ? size - 4 : 0;
        const bool special = c->id == 0x11 || c->id == 0x12 || c->id == 0x50 || (c->id >= 0x70 && c->id <= 0x72);
        if (special || (after < 128 && (before >= 128 || eager)) || (after == 0 && before != 0)) {
            consider(start);
            return best;
        }
        engine = std::max(engine, start + times.next(*c, g.ring[head].param));
        head = (head + need) % GeometryState::kRing;
    }
    consider(engine);
    return best;
}

void arm_event(Machine& m, u64 when) {
    GeometryState& g = G(m);
    if (when <= m.now) when = m.now + 1;
    if (g.event_time > m.now && g.event_time <= when) return;  // an earlier event is already pending
    g.event_time = when;
    m.schedule(when, EventKind::Geometry, 0);
}

bool irq_condition(const GeometryState& g) {
    const u32 count = fifo_count(g);
    return (g.irq_mode == 1 && count < 128) || (g.irq_mode == 2 && count == 0);
}

void push(Machine& m, GeometryState& g, u8 cmd, u32 param) {
    if (g.size >= GeometryState::kRing) {
        StopDetail d;
        d.text = "the geometry command FIFO overflowed the model's capacity (2048 entries): a DMA overfill GBATEK warns about";
        guest_stop(*m.ctx[0], StopReason::UnimplementedRegisterBit, d);
    }
    g.ring[(g.head + g.size) % GeometryState::kRing] = {cmd, param, m.now};
    if (cmd == 0x11 || cmd == 0x12) ++g.stack_queued;
    if (cmd >= 0x70 && cmd <= 0x72) ++g.test_queued;
    ++g.size;
    m.stats.geometry_fifo_high = std::max<u64>(m.stats.geometry_fifo_high, g.size);
}

}  // namespace

u32 geometry_status(Machine& m) {
    GeometryState& g = G(m);
    advance(m, m.now);
    const u32 count = fifo_count(g);
    u32 v = 0;
    if (g.test_queued || m.now < g.test_busy_until) v |= 1u;
    if (g.engine.box_test_result()) v |= 2u;
    v |= g.engine.position_stack_level() << 8;
    v |= g.engine.projection_stack_level() << 13;
    if (g.stack_queued || m.now < g.stack_busy_until) v |= 1u << 14;
    if (g.engine.stack_error()) v |= 1u << 15;
    v |= count << 16;
    if (count < 128) v |= 1u << 25;
    if (count == 0) v |= 1u << 26;
    if (g.engine.locked() || g.size > 0 || m.now < g.engine_time) v |= 1u << 27;
    v |= static_cast<u32>(g.irq_mode) << 30;
    return v;
}

void geometry_irq_hold(Machine& m) {
    advance(m, m.now);
    if (irq_condition(G(m))) m.raise(0, irq::GeometryFifo);
}

void geometry_catch_up(Machine& m) { advance(m, m.now); }

void geometry_frame_moved(Machine& m, s64 cycles) {
    GeometryState& g = G(m);
    if (g.engine.swap_requested()) g.engine_time += static_cast<u64>(cycles);   // a swap waits for the VBlank, wherever that is now
}

void geometry_event(Machine& m, u64 time) {
    GeometryState& g = G(m);
    advance(m, time);
    if (irq_condition(g)) m.raise(0, irq::GeometryFifo);
    if (fifo_count(g) < 128) dma_trigger(m, 7);
    if (const u64 at = next_visible(m)) arm_event(m, at);
    m.note_change();
}

void geometry_write(Machine& m, int cpu, u8 cmd, u32 value) {
    GeometryState& g = G(m);
    // A write while the FIFO is full waits for room (GBATEK: the bus stalls); a DMA's burst is let through (the model's ring has room).
    while (fifo_count(g) >= 256 && m.current_cpu == cpu) {
        advance(m, m.now);
        if (fifo_count(g) < 256) break;
        arm_event(m, std::max(g.engine_time, m.now + 1));
        m.cpu_yield(cpu, Wait::poll);
    }
    if (cmd) {
        // A direct port: one parameter word of `cmd` (a command without parameters takes one dummy write).
        if (g.params_left || g.packed_left) {
            StopDetail d;
            d.text = "a geometry command port written while a GXFIFO command is incomplete";
            guest_stop(*m.ctx[cpu], StopReason::UnimplementedRegisterBit, d);
        }
        push(m, g, cmd, value);
    } else {
        // The GXFIFO: a packed word of up to four command bytes, each followed (in order) by its parameters.
        if (g.params_left) {
            push(m, g, g.current_cmd, value);
            --g.params_left;
        } else if (!g.packed_left) {
            g.packed = value;
            g.packed_left = 4;
        } else {
            StopDetail d;
            d.text = "a GXFIFO word where a parameter was expected";
            guest_stop(*m.ctx[cpu], StopReason::UnimplementedRegisterBit, d);
        }
        // Consume the packed commands until one needs parameters.
        while (!g.params_left && g.packed_left) {
            const u8 id = static_cast<u8>(g.packed & 0xFF);
            g.packed >>= 8;
            --g.packed_left;
            if (id == 0) continue;
            const Command* c = find_command(id);
            if (!c) continue;  // an invalid command is ignored and fetches no parameters (GBATEK)
            if (c->params == 0) {
                push(m, g, id, 0);
            } else {
                g.current_cmd = id;
                g.params_left = c->params;
            }
        }
        if (!g.params_left && !g.packed_left) g.packed = 0;
    }
    const u64 next = advance(m, m.now);
    if (next) arm_event(m, next);
    else if (g.size > 0 || g.engine_time > m.now) arm_event(m, std::max(g.engine_time, m.now + 1));
    if (irq_condition(g)) m.raise(0, irq::GeometryFifo);
    m.note_change();
}

// The renderer's registers are latched at the VBlank (melonDS GPU3D.cpp VBlank(); GBATEK, DS 3D Display Control): DISP3DCNT, the alpha test reference (zero unless DISP3DCNT bit 2),
// the clear colour and depth, the fog colour, offset and table, the toon table and the edge colours. A swap hands the polygon list over at the same moment.
void geometry_vblank(Machine& m) {
    GeometryState& g = G(m);
    advance(m, m.now);   // a SWAP_BUFFERS that started by now has run
    gx::RenderRegisters& r = g.regs;
    auto u16at = [&](u32 a) { return static_cast<u32>(g.control[a] | (g.control[a + 1] << 8)); };
    auto u32at = [&](u32 a) { return u16at(a) | (u16at(a + 2) << 16); };
    r.dispcnt = static_cast<u32>(m.display_io[0x60] | (m.display_io[0x61] << 8));
    r.alpha_ref = (r.dispcnt & 4) ? (g.control[0x340] & 0x1F) : 0;
    r.clear1 = u32at(0x350);
    r.clear2 = u32at(0x354);
    r.fog_color = u32at(0x358);
    r.fog_offset = (u16at(0x35C) & 0x7FFF) * 0x200;
    r.fog_shift = (r.dispcnt >> 8) & 0xF;
    for (u32 i = 0; i < 8; ++i) r.edge[i] = static_cast<u16>(u16at(0x330 + 2 * i));
    r.fog_density[0] = g.control[0x360] & 0x7F;
    for (u32 i = 0; i < 32; ++i) r.fog_density[1 + i] = g.control[0x360 + i] & 0x7F;
    r.fog_density[33] = g.control[0x360 + 31] & 0x7F;
    for (u32 i = 0; i < 32; ++i) r.toon[i] = static_cast<u16>(u16at(0x380 + 2 * i));
    if (g.engine.swap_requested()) {
        gx::Frame3D f;
        g.engine.do_swap(f);
        g.polygons = std::make_shared<const std::vector<gx::Polygon>>(std::move(f.polygons));
        g.swap_attributes = f.swap_attributes;
        // The next list starts now. MODEL: no cost after the VBlank. GBATEK gives the command 392 cycles and does not say when they pass; melonDS spends 325 after the VBlank (GPU3D.cpp Run).
        g.engine_time = m.now;
    }
}

void register_geometry(std::vector<IoReg>& regs) {
    auto add = [&](u32 address, u8 width, const char* name, IoReadFn r, IoWriteFn w, bool subword = false) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = 1;
        x.name = name;
        x.device = "geometry";
        x.read = r;
        x.write = w;
        x.subword = subword;
        regs.push_back(x);
    };
    // The command ports are write-only (GBATEK, DS 3D Geometry Commands); a read gives 0 (melonDS's GPU3D::Read32 falls through to 0; the SDK reads POLYGON_ATTR back after writing it, at
    // 0x020839bc, as a write fence: knowledge/platform-bindings.tsv).
    auto zero = [](Machine&, int, u32) -> u32 { return 0; };
    for (u32 a = 0x04000400; a < 0x04000440; a += 4) add(a, 4, "GXFIFO", zero, [](Machine& m, int cpu, u32, u32 v) { geometry_write(m, cpu, 0, v); });
    for (const Command& c : kCommands) {
        if (!c.port) continue;
        add(c.port, 4, c.name, zero, [](Machine& m, int cpu, u32 a, u32 v) {
            for (const Command& k : kCommands)
                if (k.port == a) {
                    geometry_write(m, cpu, k.id, v);
                    return;
                }
        });
    }
    add(0x04000600, 4, "GXSTAT", [](Machine& m, int, u32) -> u32 { return geometry_status(m); },
        [](Machine& m, int, u32, u32 v) {
            GeometryState& g = G(m);
            advance(m, m.now);
            if (v & 0x8000) {  // writing 1 clears the error flag and resets the projection stack pointer
                g.engine.clear_stack_error();
                g.engine.reset_projection_stack();
            }
            g.irq_mode = static_cast<u8>((v >> 30) & 3);
            if (g.irq_mode == 3) {
                StopDetail d;
                d.address = 0x04000600;
                d.width = 4;
                d.value = v;
                d.text = "GXSTAT FIFO IRQ mode 3 (reserved)";
                guest_stop(*m.ctx[0], StopReason::UnimplementedRegisterBit, d);
            }
            if (irq_condition(g)) m.raise(0, irq::GeometryFifo);
            if (const u64 at = next_visible(m)) arm_event(m, at);   // the IRQ mode decides which commands are seen
        });
    // RDLINES_COUNT (GBATEK, DS 3D Status: bits 0-5, the fewest lines the renderer was ahead of the display during the previous frame, minus 2; 46 when its 48-line buffer never drained).
    // The renderer here never falls behind (melonDS returns 46 too), so it never reports a load the game should answer with fewer polygons.
    add(0x04000320, 2, "RDLINES_COUNT", [](Machine&, int, u32) -> u32 { return 46; }, nullptr, true);
    // The results the game can read (GBATEK, DS 3D Status, DS 3D Test commands, DS 3D Matrix Stack): the polygon and vertex counts, the POS_TEST and VEC_TEST results, and the clip and
    // vector matrices as the engine holds them now.
    // Each read first runs the commands that have started by now (commands run lazily: advance).
    add(0x04000604, 4, "RAM_COUNT", [](Machine& m, int, u32) -> u32 {
        advance(m, m.now);
        return G(m).engine.polygon_count() | (G(m).engine.vertex_count() << 16);
    }, nullptr, true);
    for (u32 i = 0; i < 4; ++i)
        add(0x04000620 + 4 * i, 4, "POS_RESULT", [](Machine& m, int, u32 a) -> u32 {
            advance(m, m.now);
            return static_cast<u32>(G(m).engine.pos_result()[(a - 0x04000620) >> 2]);
        }, nullptr);
    for (u32 i = 0; i < 3; ++i)
        add(0x04000630 + 2 * i, 2, "VEC_RESULT", [](Machine& m, int, u32 a) -> u32 {
            advance(m, m.now);
            return static_cast<u32>(G(m).engine.vec_result()[(a - 0x04000630) >> 1]) & 0xFFFF;
        }, nullptr);
    for (u32 i = 0; i < 16; ++i)
        add(0x04000640 + 4 * i, 4, "CLIPMTX_RESULT", [](Machine& m, int, u32 a) -> u32 {
            advance(m, m.now);
            return static_cast<u32>(G(m).engine.clip_matrix()[(a - 0x04000640) >> 2]);
        }, nullptr);
    for (u32 i = 0; i < 9; ++i)
        add(0x04000680 + 4 * i, 4, "VECMTX_RESULT", [](Machine& m, int, u32 a) -> u32 {
            static const u8 index[9] = {0, 1, 2, 4, 5, 6, 8, 9, 10};
            advance(m, m.now);
            return static_cast<u32>(G(m).engine.vector_matrix()[index[(a - 0x04000680) >> 2]]);
        }, nullptr);
    // The 3D engine's write-only controls (GBATEK, DS 3D I/O Map): stored for the renderer (latched at each VBlank: geometry_vblank).
    struct Control {
        u32 address;
        u8 width;
        const char* name;
        u32 bytes;
    };
    static constexpr Control kControls[] = {
        {0x04000330, 2, "EDGE_COLOR", 0x10}, {0x04000340, 2, "ALPHA_TEST_REF", 2}, {0x04000350, 4, "CLEAR_COLOR", 4}, {0x04000354, 2, "CLEAR_DEPTH", 2},
        {0x04000356, 2, "CLRIMAGE_OFFSET", 2}, {0x04000358, 4, "FOG_COLOR", 4}, {0x0400035C, 2, "FOG_OFFSET", 2}, {0x04000360, 2, "FOG_TABLE", 0x20},
        {0x04000380, 2, "TOON_TABLE", 0x40}, {0x04000610, 2, "DISP_1DOT_DEPTH", 2},
    };
    for (const Control& c : kControls)
        for (u32 off = 0; off < c.bytes; off += c.width) {
            if (c.width == 4) add(c.address + off, 4, c.name, nullptr, [](Machine& m, int, u32 a, u32 v) { std::memcpy(&G(m).control[(a - 0x04000000) & 0x3FF], &v, 4); });
            else add(c.address + off, 2, c.name, nullptr, [](Machine& m, int, u32 a, u32 v) {
                const u16 h = static_cast<u16>(v);
                std::memcpy(&G(m).control[(a - 0x04000000) & 0x3FF], &h, 2);
                if (a == 0x04000610) {
                    advance(m, m.now);   // the commands already started used the old limit
                    G(m).engine.set_zero_dot_w_limit(((h & 0x7FFFu) * 0x200u) + 0x1FFu);
                }   // DISP_1DOT_DEPTH: the W above which a zero-dot polygon is dropped
            });
        }
}

}  // namespace ndogs
