#include "system/boot.h"

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/stop.h"
#include "system/devices.h"
#include "system/hints.h"

namespace ndogs {

namespace {

u32 chip_id_of(const NdsHeader& h) {
    // GBATEK, DS Cartridge Protocol: ROM chip ID bits 0-7 the manufacturer (C2h, Macronix), bits 8-15 the chip size in MB minus 1.
    if (h.device_capacity < 3 || h.device_capacity > 11) fail("unsupported cartridge capacity code {}", h.device_capacity);
    const u32 megabytes = 1u << (h.device_capacity - 3);
    return ((megabytes - 1) << 8) | 0xC2;
}

u8* ram(Machine& m, u32 address) {
    if (address < 0x02000000 || address >= 0x03000000) fail("boot: 0x{:08x} is not main RAM", address);
    return m.mem.physical(phys::kMainRam + (address & (phys::kMainRamSize - 1)));
}

void copy_to_ram(Machine& m, u32 address, std::span<const u8> bytes) {
    if (address < 0x02000000 || address >= 0x03000000 || bytes.size() > 0x03000000 - address) fail("boot: invalid main RAM copy at 0x{:08x}", address);
    while (!bytes.empty()) {
        const size_t n = std::min<size_t>(bytes.size(), phys::kMainRamSize - (address & (phys::kMainRamSize - 1)));
        std::memcpy(ram(m, address), bytes.data(), n);
        bytes = bytes.subspan(n);
        address += static_cast<u32>(n);
    }
}

// Reads a hints file and applies its rows: knowledge/hints/system_state.tsv (what the SDK keeps, by key) and boot_state.tsv (what the firmware leaves).
void load_system_state(Machine& m, const fs::path& file) {
    const Tsv t = read_tsv(file);
    const int key = t.column("key"), cpu = t.column("cpu"), value = t.column("value");
    if (key < 0 || cpu < 0 || value < 0) fail("{}: needs the columns key, cpu and value", display(file));
    for (const auto& row : t.rows) {
        if (row.size() <= static_cast<size_t>(std::max({key, cpu, value}))) fail("incomplete row in the boot hints");
        bool ok = false;
        const u32 v = static_cast<u32>(parse_number(row[value], &ok));
        if (!ok) fail("{}: '{}' is not a number (row '{}')", display(file), row[value], row[key]);
        m.state[std::format("{}.{}", row[key], row[cpu])] = v;
    }
}

struct BootContext {
    Machine& m;
    const NdsHeader& header;
    const Firmware& firmware;
    std::span<const u8> rom;
};

u64 resolve_value(const BootContext& b, std::string_view text, int cpu) {
    if (text == "$chip_id") return chip_id_of(b.header);
    if (text == "$header_crc16") return b.header.header_crc;
    if (text == "$secure_crc16") return b.header.secure_area_crc;
    if (text == "$entry") return cpu == 0 ? b.header.arm9_entry : b.header.arm7_entry;
    bool ok = false;
    const u64 v = parse_number(text, &ok);
    if (!ok) fail("boot_state.tsv: '{}' is not a number or a known $name", text);
    return v;
}

void apply_boot_state(const BootContext& b, const fs::path& file) {
    Machine& m = b.m;
    const Tsv t = read_tsv(file);
    const int kind = t.column("kind"), cpu = t.column("cpu"), target = t.column("target"), value = t.column("value");
    if (kind < 0 || cpu < 0 || target < 0 || value < 0) fail("{}: needs the columns kind, cpu, target and value", display(file));
    for (const auto& row : t.rows) {
        if (row.size() <= static_cast<size_t>(std::max({kind, cpu, target, value}))) fail("incomplete row in the boot hints");
        const std::string& k = row[kind];
        const std::string& c = row[cpu];
        const bool both = c == "both";
        if (!both && c != "arm9" && c != "arm7") fail("boot_state.tsv: unknown CPU '{}'", c);
        const int idx = c == "arm7" ? 1 : 0;
        if (k == "word" || k == "half" || k == "byte") {
            const u32 address = static_cast<u32>(parse_number(row[target]));
            const u64 v = resolve_value(b, row[value], idx);
            const size_t width = k == "word" ? 4 : k == "half" ? 2 : 1;
            copy_to_ram(m, address, {reinterpret_cast<const u8*>(&v), width});
        } else if (k == "bytes") {
            const u32 address = static_cast<u32>(parse_number(row[target]));
            if (row[value] == "$header_copy") {
                // The firmware copies the cartridge header (0x170 bytes) to 0x027FFE00 (GBATEK, DS Cartridge Header).
                copy_to_ram(m, address, b.rom.first(0x170));
            } else if (row[value] == "$user_settings") {
                copy_to_ram(m, address, b.firmware.ram_copy);
            } else fail("boot_state.tsv: unknown byte block {}", row[value]);
        } else if (k == "reg") {
            Context& cx = *m.ctx[idx];
            const u32 v = static_cast<u32>(resolve_value(b, row[value], idx));
            const std::string& r = row[target];
            if (r == "sp_sys") cx.r[13] = v;
            else if (r == "sp_irq") cx.bank_sp[bank_index(kModeIrq)] = v;
            else if (r == "sp_svc") cx.bank_sp[bank_index(kModeSvc)] = v;
            else if (r == "lr") cx.r[14] = v;
            else if (r == "r12") cx.r[12] = v;
            else if (r == "cpsr") { cx.cpsr = v & (kModeMask | kCpsrI | kCpsrF); cx.flags = v & kFlagsMask; }
            else fail("boot_state.tsv: unknown register {}", r);
        } else if (k == "cp15") {
            Cp15State& cp = m.ctx[0]->cp15;
            const u32 v = static_cast<u32>(resolve_value(b, row[value], 0));
            const std::string& r = row[target];
            if (r == "control") cp.control = v;
            else if (r == "dtcm") cp.dtcm = v;
            else if (r == "itcm") cp.itcm = v;
            else if (r == "data_cachable") cp.data_cachable = v;
            else if (r == "inst_cachable") cp.inst_cachable = v;
            else if (r == "data_write_buffer") cp.data_write_buffer = v;
            else if (r == "data_access") cp.data_access = v;
            else if (r == "inst_access") cp.inst_access = v;
            else if (r.starts_with("region") && r.size() == 7 && r[6] >= '0' && r[6] <= '7') cp.region[r[6] - '0'] = v;
            else fail("boot_state.tsv: unknown CP15 register {}", r);
        } else if (k == "io") {
            const u32 v = static_cast<u32>(resolve_value(b, row[value], idx));
            const std::string& r = row[target];
            if (r == "postflg") { if (both) m.postflg[0] = m.postflg[1] = static_cast<u16>(v); else m.postflg[idx] = static_cast<u16>(v); }
            else if (r == "exmemcnt") m.exmemcnt = static_cast<u16>(v);
            else if (r == "powcnt1") m.powcnt1 = static_cast<u16>(v);
            else if (r == "wramcnt") m.wramcnt = v & 3;
            else fail("boot_state.tsv: unknown register state {}", r);
        } else {
            fail("{}: unknown kind '{}'", display(file), k);
        }
    }
}

std::string describe_difference(const Image& image, const u8* actual, u64& differing) {
    differing = 0;
    u64 first = ~0ull;
    for (u32 i = 0; i < image.size; ++i)
        if (actual[i] != image.bytes[i]) {
            if (first == ~0ull) first = i;
            ++differing;
        }
    if (!differing) return {};
    return std::format("{} bytes differ, the first at offset 0x{:x} (0x{:08x}): RAM has 0x{:02x}, the image 0x{:02x}", differing, first, image.base + static_cast<u32>(first), actual[first], image.bytes[first]);
}

}  // namespace

std::unique_ptr<Machine> boot_machine(const InstallPaths& paths, const MachineOptions& options, BootData& data) {
    if (!tables_installed()) fail("the translated game is not built into this tool: run recompile --stage all and rebuild");
    data.rom = verify_rom(paths);
    data.images = load_images(paths.local);
    data.firmware = synthesise_firmware(options.owner_profile);
    if (const std::string why = check_firmware(data.firmware); !why.empty()) fail("the synthesised firmware is invalid: {}", why);

    auto machine_ptr = std::make_unique<Machine>(options);
    Machine& m = *machine_ptr;
    machine_install(&m);
    m.images = &data.images;
    m.firmware = &data.firmware.image;
    m.card->rom = &data.rom.bytes;
    m.card->chip_id = chip_id_of(data.rom.header);   // which checks the capacity code
    m.card->rom_bytes = 0x20000u << data.rom.header.device_capacity;
    if (!options.touch_trace_file.empty()) {
        m.touch_tracing = true;
        m.touch_trace.reserve(1 << 21);
    }
    m.card->save = std::move(m.options.save_image);
    if (m.card->save.size() != 256 * 1024) fail("boot: the backup image must be 256 KiB (type 0x1202), not {} bytes", m.card->save.size());
    const NdsHeader& h = data.rom.header;

    load_system_state(m, paths.knowledge / "hints" / "system_state.tsv");
    {
        const Tsv t = read_tsv(paths.knowledge / "hints" / "thread_switch.tsv");
        const int cpu = t.column("cpu"), load = t.column("load_return"), save = t.column("save_resume"), modes = t.column("modes"), offset = t.column("state_offset"), ended = t.column("state_ended");
        if (cpu < 0 || load < 0 || save < 0 || modes < 0 || offset < 0 || ended < 0) fail("thread_switch.tsv: needs the columns cpu, load_return, save_resume, modes, state_offset and state_ended");
        for (const auto& row : t.rows) {
            if (row.size() <= static_cast<size_t>(std::max({cpu, load, save, modes, offset, ended}))) fail("incomplete row in the boot hints");
            Machine::ThreadPair& p = m.thread_pair[row[cpu] == "arm7" ? 1 : 0];
            p.load_return = static_cast<u32>(parse_number(row[load]));
            p.save_resume = static_cast<u32>(parse_number(row[save]));
            p.modes = 1u << (parse_number(row[modes]) & 31);  // the column is the CPSR mode number (0x1f: System)
            p.state_offset = static_cast<u32>(parse_number(row[offset]));
            p.state_ended = static_cast<u32>(parse_number(row[ended]));
        }
    }

    // Both binaries at their load addresses, as the ROM holds them: the ARM9's stays compressed (its own start-up code unpacks it).
    const std::span<const u8> rom(data.rom.bytes);
    copy_to_ram(m, h.arm9_ram, slice(rom, h.arm9_offset, h.arm9_size));
    copy_to_ram(m, h.arm7_ram, slice(rom, h.arm7_offset, h.arm7_size));
    // The bindings and the data they rely on (knowledge/hints/bindings.tsv, column `data`): guest addresses are data, never literals in the code.
    {
        const Tsv t = read_tsv(paths.knowledge / "hints" / "bindings.tsv");
        const int cpu = t.column("cpu"), address = t.column("address"), kind = t.column("kind"), name = t.column("name"), data = t.column("data");
        if (cpu < 0 || address < 0 || kind < 0 || name < 0) fail("bindings.tsv: needs the columns cpu, address, kind and name");
        for (const auto& row : t.rows) {
            if (row.size() <= static_cast<size_t>(std::max({cpu, address, kind, name}))) fail("incomplete row in the boot hints");
            Machine::BindingRow b;
            b.cpu = row[cpu] == "arm7" ? 1 : 0;
            b.address = static_cast<u32>(parse_number(row[address]));
            b.kind = row[kind];
            b.name = row[name];
            if (data >= 0 && row.size() > static_cast<size_t>(data))
                for (size_t at = 0; at < row[data].size();) {
                    size_t end = row[data].find(';', at);
                    if (end == std::string::npos) end = row[data].size();
                    const std::string item = row[data].substr(at, end - at);
                    at = end + 1;
                    const size_t eq = item.find('=');
                    if (eq != std::string::npos) b.data[item.substr(0, eq)] = item.substr(eq + 1);
                }
            m.bindings.push_back(std::move(b));
        }
    }
    if (const Machine::BindingRow* window = m.binding("bios_logo_window", 0)) {
        // The ARM9 BIOS keeps the Nintendo logo at the window's address: the header's logo (GBATEK: the same bytes as the GBA header's), at the header offset the row names.
        const u32 size = window->number("size"), offset = window->number("header_offset");
        if (!size || static_cast<u64>(offset) + size > std::min<size_t>(rom.size(), 0x200)) fail("bindings.tsv: the bios_logo_window row needs size and header_offset inside the ROM header");
        m.bios_window_base = window->number("window");
        m.bios_window.assign(rom.data() + offset, rom.data() + offset + size);
    }
    m.arm_mirror_canary();
    m.entry_point[0] = h.arm9_entry;
    m.entry_point[1] = h.arm7_entry;

    // The reset state of the CPUs and of the memory the firmware fills in (knowledge/hints/boot_state.tsv, with its evidence).
    m.ctx[0]->cpsr = kModeSys | kCpsrI | kCpsrF;
    m.ctx[1]->cpsr = kModeSys | kCpsrI | kCpsrF;
    apply_boot_state({m, h, data.firmware, rom}, paths.knowledge / "hints" / "boot_state.tsv");
    if (const std::string e = m.remap_all(); !e.empty()) fail("the boot memory map: {}", e);

    // The CPUs' first threads, on fibers of their own.
    m.root = fiber_init();
    for (int i = 0; i < 2; ++i) {
        m.cpu[i].fiber = fiber_create(1u << 20, run_cpu_entry, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        if (!m.cpu[i].fiber) fail("the host could not create the {} fiber", i == 0 ? "ARM9" : "ARM7");
        m.cpu[i].started = true;
        m.irq_recompute(i);
    }
    return machine_ptr;
}

void check_startup_images(Machine& m, Context& c) {
    const int cpu = Machine::index_of(c);
    if (Machine::BindingRow* b = m.binding("startup_done", cpu)) ++b->matched;
    const Cpu which = cpu == 0 ? Cpu::arm9 : Cpu::arm7;
    Machine::Check check;
    check.what = std::format("{} RAM equals the extracted images after the start-up code", cpu_name(which));
    for (const Image& image : m.images->images) {
        if (image.cpu != which || image.overlay >= 0) continue;
        const u8* actual = arena_ptr(which, image.base);
        u64 differing = 0;
        const std::string text = describe_difference(image, actual, differing);
        check.bytes += image.size;
        if (!text.empty()) {
            check.ok = false;
            check.detail += std::format("{}{}: {}", check.detail.empty() ? "" : "; ", image.label(), text);
        }
    }
    m.checks.push_back(check);
    if (!check.ok) {
        static std::string keep;
        keep = check.detail;
        StopDetail d;
        const Machine::BindingRow* done = m.binding("startup_done", cpu);
        d.pc = done ? done->address : 0;
        d.text = keep.c_str();
        guest_stop(c, StopReason::ImageMismatch, d);
    }
}

void check_overlay_image(Machine& m, Context& c, u32 overlay, u32 address, u32 size, u32 site) {
    const Image* image = nullptr;
    for (const Image& i : m.images->images)
        if (i.cpu == Cpu::arm9 && i.overlay == static_cast<int>(overlay)) image = &i;
    Machine::Check check;
    check.what = std::format("overlay {} in RAM equals the extracted overlay after the loader decompressed it", overlay);
    if (!image) {
        check.ok = false;
        check.detail = "no extracted image for the overlay";
    } else {
        u64 differing = 0;
        if (address != image->base) {
            check.ok = false;
            check.detail = std::format("the loader put the overlay at 0x{:08x}, not 0x{:08x}", address, image->base);
        } else if (size < image->size) {
            check.ok = false;
            check.detail = std::format("the loader reports {} bytes, the overlay has {}", size, image->size);
        } else {
            const std::string text = describe_difference(*image, arena_ptr(Cpu::arm9, image->base), differing);
            check.bytes = image->size;
            if (!text.empty()) {
                check.ok = false;
                check.detail = text;
            }
        }
    }
    m.checks.push_back(check);
    if (!check.ok) {
        static std::string keep;
        keep = std::format("overlay {}: {}", overlay, check.detail);
        StopDetail d;
        d.pc = site;
        d.address = address;
        d.value = overlay;
        d.text = keep.c_str();
        guest_stop(c, StopReason::OverlayMismatch, d);
    }
    if (!m.overlay_checked.empty()) m.overlay_checked.back() = 1;
}

}  // namespace ndogs
