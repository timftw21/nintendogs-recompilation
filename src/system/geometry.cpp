// The geometry engine's command side (DESIGN.txt sections 3 and 4): see GeometryState in devices.h for what is and is not modelled.

#include <algorithm>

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

const Command* find_command(u8 id) {
    for (const Command& c : kCommands)
        if (c.id == id) return &c;
    return nullptr;
}

u32 entries_of(const Command& c) { return c.params ? c.params : 1; }

u64 next_vblank_at_or_after(u64 t) {
    const u64 into_frame = t % kCyclesPerFrame;
    const u64 vblank = static_cast<u64>(kVisibleLines) * kCyclesPerLine;
    return t - into_frame + (into_frame <= vblank ? vblank : kCyclesPerFrame + vblank);
}

u32 fifo_count(const GeometryState& g) { return g.size > 4 ? g.size - 4 : 0; }  // the pipe holds the first four entries (GBATEK, DS 3D Geometry Commands)

void execute(Machine& m, GeometryState& g, const Command& c, u64 start) {
    // The first entry's parameter for the commands with one; the command's other parameters are dropped with their entries.
    const u32 param = g.ring[g.head].param;
    ++g.executed;
    ++m.stats.geometry_commands;
    observe_gx(m, c.id, c.params ? param : 0);
    auto set_error = [&] { g.stack_error = true; };
    switch (c.id) {
        case 0x10: g.matrix_mode = static_cast<u8>(param & 3); break;
        case 0x11:  // MTX_PUSH: the matrix is copied to the entry the pointer shows, then the pointer moves up
            g.stack_busy_until = start + c.cycles;
            if (g.matrix_mode == 0) {
                if (g.projection_level != 0) set_error();
                g.projection_level = 1;
            } else if (g.matrix_mode == 3) {
                g.texture_level ^= 1;
            } else {
                if (g.position_level >= 0x1F) set_error();  // entries 1Fh..3Fh are invalid (GBATEK, DS 3D Matrix Stack)
                g.position_level = static_cast<u8>((g.position_level + 1) & 0x3F);
            }
            break;
        case 0x12: {  // MTX_POP: the pointer moves down by the signed 6-bit parameter, the matrix loads from where it lands
            g.stack_busy_until = start + c.cycles;
            if (g.matrix_mode == 0) {
                g.projection_level = static_cast<u8>(g.projection_level ^ 1);  // the parameter is ignored: the offset is +1
                if (g.projection_level != 0) set_error();                       // the entry above 0 is invalid
            } else if (g.matrix_mode == 3) {
                g.texture_level ^= 1;
            } else {
                int n = static_cast<int>(param & 0x3F);
                if (n & 0x20) n -= 0x40;
                g.position_level = static_cast<u8>((g.position_level - n) & 0x3F);
                if (g.position_level >= 0x1F) set_error();
            }
            break;
        }
        case 0x13:
        case 0x14:  // MTX_STORE and MTX_RESTORE: index 0-30 (31 overflows); the projection and texture stacks ignore the parameter
            g.stack_busy_until = start + c.cycles;
            if (g.matrix_mode != 0 && g.matrix_mode != 3 && (param & 0x1F) == 0x1F) set_error();
            break;
        case 0x29: g.polygon_attr = param; break;
        case 0x50:
            ++g.swaps;
            ++m.stats.geometry_swaps;
            g.engine_time = std::max(g.engine_time, next_vblank_at_or_after(start + c.cycles));  // the engine is held until the VBlank (GBATEK: the swap happens then)
            return;
        case 0x70: case 0x71: case 0x72:
            StopDetail d;
            d.value = c.id;
            d.text = "a geometry test command (BOX_TEST, POS_TEST, VEC_TEST) needs the geometry engine's math (step 4)";
            guest_stop(*m.ctx[0], StopReason::UnimplementedRegisterBit, d);
    }
}

// Starts every command that can start by `now`; returns the time of the next start if one is waiting, else 0.
u64 advance(Machine& m, u64 now) {
    GeometryState& g = G(m);
    for (;;) {
        if (g.size == 0) return 0;
        const Command* c = find_command(g.ring[g.head].cmd);
        const u32 need = entries_of(*c);
        if (g.size < need) return 0;  // the parameters are still to come
        const u64 start = std::max(g.engine_time, g.ring[(g.head + need - 1) % GeometryState::kRing].arrival);
        if (start > now) return start;
        execute(m, g, *c, start);
        g.engine_time = std::max(g.engine_time, start + c->cycles);
        g.head = (g.head + need) % GeometryState::kRing;
        g.size -= need;
    }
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
    ++g.size;
    m.stats.geometry_fifo_high = std::max<u64>(m.stats.geometry_fifo_high, g.size);
}

}  // namespace

u32 geometry_status(Machine& m) {
    GeometryState& g = G(m);
    advance(m, m.now);
    const u32 count = fifo_count(g);
    u32 v = 0;
    v |= static_cast<u32>(g.position_level & 0x1F) << 8;
    v |= static_cast<u32>(g.projection_level & 1) << 13;
    if (m.now < g.stack_busy_until) v |= 1u << 14;
    if (g.stack_error) v |= 1u << 15;
    v |= count << 16;
    if (count < 128) v |= 1u << 25;
    if (count == 0) v |= 1u << 26;
    if (g.size > 0 || m.now < g.engine_time) v |= 1u << 27;
    v |= static_cast<u32>(g.irq_mode) << 30;
    return v;
}

void geometry_irq_hold(Machine& m) {
    advance(m, m.now);
    if (irq_condition(G(m))) m.raise(0, irq::GeometryFifo);
}

void geometry_event(Machine& m, u64 time) {
    GeometryState& g = G(m);
    const u64 next = advance(m, time);
    if (irq_condition(g)) m.raise(0, irq::GeometryFifo);
    if (fifo_count(g) < 128) dma_trigger(m, 7);
    if (next) arm_event(m, next);
    else if (g.engine_time > m.now) arm_event(m, g.engine_time);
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
            if (--g.params_left == 0) {
                // the command is complete: go on with the packed word's next command
            }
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
    for (u32 a = 0x04000400; a < 0x04000440; a += 4) add(a, 4, "GXFIFO", nullptr, [](Machine& m, int cpu, u32, u32 v) { geometry_write(m, cpu, 0, v); });
    for (const Command& c : kCommands) {
        if (!c.port) continue;
        add(c.port, 4, c.name, nullptr, [](Machine& m, int cpu, u32 a, u32 v) {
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
            if (v & 0x8000) {  // writing 1 clears the error flag and resets the projection stack pointer
                g.stack_error = false;
                g.projection_level = 0;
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
        });
    // The 3D engine's write-only controls (GBATEK, DS 3D I/O Map): stored for the renderer of step 4.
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
            else add(c.address + off, 2, c.name, nullptr, [](Machine& m, int, u32 a, u32 v) { const u16 h = static_cast<u16>(v); std::memcpy(&G(m).control[(a - 0x04000000) & 0x3FF], &h, 2); });
        }
}

}  // namespace ndogs
