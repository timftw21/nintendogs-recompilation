// The cartridge slot (DESIGN.txt section 3): the ROM side with its eight command bytes and block transfers, and the backup flash on the card's SPI bus.
// The retail card is read in KEY2 mode (ROMCTRL bits 13 and 22): the hardware encrypts the command and decrypts the data on the way, so the CPU's view is
// plain commands and plain data; the ROM image is the plain data and KEY2 is transparent here. The BIOS's secure-area handshake (KEY1) is not run: the
// firmware hand-off is synthesised and the card is already in its normal operating state.

#include "common/file.h"
#include "cpu/stop.h"
#include "system/devices.h"
#include "system/observe.h"

namespace ndogs {

namespace {

CardState& C(Machine& m) { return *m.card; }

enum Kind : u8 { kNone, kHeader, kChipId, kDummy, kRead };

[[noreturn]] void card_stop(Machine& m, u32 address, u32 width, u32 value, const char* text, int cpu = -1) {
    StopDetail d;
    d.address = address;
    d.width = width;
    d.value = value;
    d.text = text;
    guest_stop(*m.ctx[cpu < 0 ? (m.exmemcnt >> 11) & 1 : cpu], StopReason::UnimplementedRegisterBit, d);
}

// EXMEMCNT bit 11 gives the slot to the ARM7 (1) or the ARM9 (0).
void require_owner(Machine& m, int cpu, u32 address, u32 width, u32 value) {
    if (static_cast<int>((m.exmemcnt >> 11) & 1) != cpu) card_stop(m, address, width, value, "the CPU does not own the card slot (EXMEMCNT bit 11)", cpu);
}

u32 clock_divider(const CardState& c) { return (c.romctrl >> 27) & 1 ? 8 : 5; }  // the card clock: 33.51 MHz / 5 = 6.7 MHz, or / 8 = 4.2 MHz

// ---- the ROM side ----------------------------------------------------------------------------------------------------------------------

// ROMCTRL gap 2 precedes each 512-byte sector, including the first.
u32 word_cycles(const CardState& c) {
    const u32 gap = c.delivered % 128 == 0 ? (c.romctrl >> 16) & 0x3F : 0;
    return (4 + gap) * clock_divider(c);
}

void finish_block(Machine& m) {
    CardState& c = C(m);
    c.busy = false;
    c.word_ready = false;
    if ((c.auxcnt >> 14) & 1) m.raise(static_cast<int>((m.exmemcnt >> 11) & 1), irq::CardTransfer);
    m.note_change();
}

void start_block(Machine& m, int cpu, u32 value) {
    CardState& c = C(m);
    if (!((c.auxcnt >> 15) & 1)) card_stop(m, 0x040001A4, 4, value, "a block start while the slot is disabled (AUXSPICNT bit 15)");
    if (!((value >> 29) & 1)) card_stop(m, 0x040001A4, 4, value, "a block start with RESB (bit 29) low: the card is held in reset");
    if ((value >> 30) & 1) card_stop(m, 0x040001A4, 4, value, "a card write transfer (ROMCTRL bit 30): the cartridge has no writable ROM side");
    if ((c.auxcnt >> 13) & 1) card_stop(m, 0x040001A4, 4, value, "a ROM block start while the slot is in SPI mode (AUXSPICNT bit 13)");
    const u32 size_field = (value >> 24) & 7;
    c.block_bytes = size_field == 0 ? 0 : size_field == 7 ? 4 : (0x100u << size_field);
    const u8* cmd = c.command;
    const u32 command = cmd[0];
    switch (command) {
        case 0x00:
            c.kind = kHeader;
            if (c.block_bytes > 0x200) card_stop(m, 0x040001A4, 4, value, "a header read (command 00h) longer than 200h bytes");
            break;
        case 0x90:
        case 0xB8:
            c.kind = kChipId;  // the 4-byte ID repeated (GBATEK, DS Cartridge Protocol: 90h in the normal mode, B8h in the KEY2 mode)
            break;
        case 0x9F: c.kind = kDummy; break;
        case 0xB7: {
            c.kind = kRead;
            const u32 address = (static_cast<u32>(cmd[1]) << 24) | (static_cast<u32>(cmd[2]) << 16) | (static_cast<u32>(cmd[3]) << 8) | cmd[4];
            c.address = address < 0x8000 ? 0x8000 + (address & 0x1FF) : address;  // GBATEK: 0-7FFFh read as 8000h + (addr AND 1FFh)
            if (c.address >= c.rom_bytes) card_stop(m, 0x040001A8, 8, c.address, "a ROM read beyond the end of the cartridge's ROM");
            break;
        }
        default: card_stop(m, 0x040001A8, 8, command, "a card command other than 00h, 90h, 9Fh, B7h and B8h");
    }
    (void)cpu;
    c.busy = true;
    c.word_ready = false;
    c.delivered = 0;
    ++m.stats.card_blocks;
    observe_card_block(m);
    const u32 gap1 = value & 0x1FFF;
    const u64 delay = (8 + gap1) * clock_divider(c) + (c.block_bytes ? word_cycles(c) : 0);
    m.schedule(m.now + delay, EventKind::Card, 0);
}

u32 next_word(Machine& m) {
    CardState& c = C(m);
    u32 v = 0;
    for (int i = 0; i < 4; ++i) {
        const u32 at = c.delivered * 4 + i;
        u8 byte = 0xFF;
        switch (c.kind) {
            case kHeader: byte = (*c.rom)[at & 0x1FF]; break;  // the header repeats (GBATEK: every 1000h bytes; a block is at most 200h here)
            case kChipId: byte = static_cast<u8>(c.chip_id >> (8 * (at & 3))); break;
            case kDummy: byte = 0xFF; break;
            case kRead: {  // a read wraps within its 4 KiB block
                const u32 from = (c.address & ~0xFFFu) + ((c.address + at) & 0xFFF);
                byte = from < c.rom->size() ? (*c.rom)[from] : 0xFF;
                break;
            }
        }
        v |= static_cast<u32>(byte) << (8 * i);
    }
    return v;
}

u32 romctrl_read(Machine& m, int cpu, u32 a) {
    CardState& c = C(m);
    require_owner(m, cpu, a, 4, 0);
    // The SDK's block read spins on this register, taking each word as its DRQ bit rises (0x02065f24): a loop with a store and a conditional device read,
    // which the polling analysis cannot call pure. A read that finds the block busy with no word ready is such a poll: the CPU waits here for the card's next
    // step (the scheduler resumes it when anything changed) and reads again. Nothing is skipped: the loop body does nothing on this result.
    while (c.busy && !c.word_ready && m.current_cpu == cpu) m.cpu_yield(cpu, Wait::poll);
    return (c.romctrl & 0x7F7FFFFF & ~0x8000u) | (c.word_ready ? 0x800000u : 0) | (c.busy ? 0x80000000u : 0);
}

void romctrl_write(Machine& m, int cpu, u32 a, u32 v) {
    CardState& c = C(m);
    require_owner(m, cpu, a, 4, v);
    if (v & 0x8000) card_stop(m, a, 4, v, "ROMCTRL bit 15 (apply the KEY2 seed): the KEY2 generator is not modelled, the ROM data is plain");
    const u32 keep = (v & 0x7F7FFFFF) | (c.romctrl & 0x20000000);  // RESB cannot be cleared by software
    if (c.busy) return;  // the control is locked while a block transfers
    c.romctrl = keep;
    if (v & 0x80000000u) start_block(m, cpu, v | keep);
}

u32 data_read(Machine& m, int cpu, u32 a) {
    CardState& c = C(m);
    require_owner(m, cpu, a, 4, 0);
    if (!c.word_ready) card_stop(m, a, 4, 0, "a read of the card data port while no word is ready (ROMCTRL bit 23 clear)");
    const u32 v = c.word;
    m.stats.card_bytes += 4;
    c.word_ready = false;
    ++c.delivered;
    if (c.delivered * 4 >= c.block_bytes) finish_block(m);
    else m.schedule(m.now + word_cycles(c), EventKind::Card, 1);
    m.note_change();
    return v;
}

// ---- the backup flash ------------------------------------------------------------------------------------------------------------------

void flash_deselect(Machine& m);

void flash_busy_for(Machine& m, u64 cycles) {
    CardState& c = C(m);
    c.write_in_progress = true;
    c.write_seq = m.schedule(m.now + cycles, EventKind::Card, 3);
}

u8 flash_transfer(Machine& m, u8 in) {
    CardState& c = C(m);
    ++m.stats.backup_bytes;
    switch (c.flash) {
        case CardState::Flash::ignore: return 0;
        case CardState::Flash::idle:
            c.flash_command = in;
            c.flash_address = 0;
            c.flash_address_bytes = 0;
            c.page_bytes = 0;
            if (c.deep_power_down && in != 0xAB) {
                c.flash = CardState::Flash::ignore;
                return 0;
            }
            if (c.write_in_progress && in != 0x05) {  // the chip is busy: it accepts RDSR only
                c.flash = CardState::Flash::ignore;
                return 0;
            }
            switch (in) {
                case 0x03: case 0x0A: case 0x02: case 0xDB: case 0xD8:
                    if (in != 0x03 && !c.write_enable) {  // a write, program or erase without WEL is ignored
                        c.flash = CardState::Flash::ignore;
                        return 0;
                    }
                    c.flash = CardState::Flash::address;
                    return 0;
                case 0x05: c.flash = CardState::Flash::status; return 0;
                case 0x06: c.write_enable = true; c.flash = CardState::Flash::ignore; return 0;
                case 0x04: c.write_enable = false; c.flash = CardState::Flash::ignore; return 0;
                case 0xB9: c.deep_power_down = true; c.flash = CardState::Flash::ignore; return 0;
                case 0xAB: c.deep_power_down = false; c.flash = CardState::Flash::ignore; return 0;
                default: card_stop(m, 0x040001A2, 1, in, "a backup flash command other than READ 03h, RDSR 05h, WREN 06h, WRDI 04h, PW 0Ah, PP 02h, PE DBh, SE D8h, DP B9h and RDP ABh");
            }
        case CardState::Flash::address:
            c.flash_address = (c.flash_address << 8) | in;
            if (++c.flash_address_bytes == 3) {
                if (c.flash_address >= c.save.size()) card_stop(m, 0x040001A2, 1, c.flash_address, "a backup flash address beyond the chip (256 KiB)");
                c.flash = CardState::Flash::data;
                c.page_start = c.flash_address;
            }
            return 0;
        case CardState::Flash::data:
            if (c.flash_command == 0x03) {
                const u8 v = c.save[c.flash_address];
                c.flash_address = (c.flash_address + 1) % static_cast<u32>(c.save.size());
                return v;
            }
            if (c.flash_command == 0x0A || c.flash_command == 0x02) {
                c.page[(c.page_start + c.page_bytes) & 0xFF] = in;
                if (c.page_bytes < 256) ++c.page_bytes;
                else c.page_start = (c.page_start & ~0xFFu) | ((c.page_start + 1) & 0xFF);
            }
            return 0;
        case CardState::Flash::status: return static_cast<u8>((c.write_enable ? 2 : 0) | (c.write_in_progress ? 1 : 0));
    }
    return 0;
}

// The chip select is released: the command in flight takes effect (a page write, program or erase starts its busy time).
void flash_deselect(Machine& m) {
    CardState& c = C(m);
    if (c.flash == CardState::Flash::address || c.flash == CardState::Flash::data) {
        const u32 page = c.page_start & ~0xFFu;
        switch (c.flash_command) {
            case 0x0A:
            case 0x02:
                if (c.flash_address_bytes == 3 && c.page_bytes) {
                    // M45PE20 sections 6.7-6.8: PW preserves untouched bytes, PP can only clear bits.
                    for (u32 i = 0; i < c.page_bytes; ++i) {
                        const u32 offset = (c.page_start + i) & 0xFF;
                        u8& byte = c.save[page + offset];
                        if (c.flash_command == 0x0A) byte = c.page[offset];
                        else byte &= c.page[offset];
                    }
                    c.save_dirty = true;
                    ++m.stats.backup_programs;
                    c.write_enable = false;
                    flash_busy_for(m, c.flash_command == 0x0A ? 11 * kMasterClockHz / 1000 : 12 * kMasterClockHz / 10000);  // typical 11 ms and 1.2 ms
                }
                break;
            case 0xDB:
                if (c.flash_address_bytes == 3) {
                    std::memset(&c.save[page], 0xFF, 256);
                    c.save_dirty = true;
                    ++m.stats.backup_erases;
                    c.write_enable = false;
                    flash_busy_for(m, 10 * kMasterClockHz / 1000);  // typical 10 ms
                }
                break;
            case 0xD8:
                if (c.flash_address_bytes == 3) {
                    std::memset(&c.save[c.page_start & ~0xFFFFu], 0xFF, 0x10000);
                    ++m.stats.backup_erases;
                    c.save_dirty = true;
                    c.write_enable = false;
                    flash_busy_for(m, kMasterClockHz);  // typical 1 s
                }
                break;
        }
    }
    c.flash = CardState::Flash::idle;
}

u32 auxcnt_read(Machine& m, int cpu, u32 a) {
    require_owner(m, cpu, a, 2, 0);
    return (C(m).auxcnt & 0xE043) | (C(m).spi_busy ? 0x80 : 0);
}

void auxcnt_write(Machine& m, int cpu, u32 a, u32 v) {
    CardState& c = C(m);
    require_owner(m, cpu, a, 2, v);
    const u16 old = c.auxcnt;
    c.auxcnt = static_cast<u16>(v & 0xE043);
    if ((old & 0xA000) == 0xA000 && (c.auxcnt & 0xA000) != 0xA000) flash_deselect(m);
}

u32 auxdata_read(Machine& m, int cpu, u32 a) {
    require_owner(m, cpu, a, 2, 0);
    return C(m).spi_in;
}

void auxdata_write(Machine& m, int cpu, u32 a, u32 v) {
    CardState& c = C(m);
    require_owner(m, cpu, a, 2, v);
    if (!((c.auxcnt >> 15) & 1) || !((c.auxcnt >> 13) & 1)) card_stop(m, a, 2, v, "an AUXSPIDATA write while the slot is disabled or not in SPI mode");
    if (c.spi_busy) return;
    c.spi_in = flash_transfer(m, static_cast<u8>(v));
    if (!((c.auxcnt >> 6) & 1)) flash_deselect(m);  // hold clear: the chip select is released after this byte
    c.spi_busy = true;
    m.schedule(m.now + spi_byte_cycles(c.auxcnt), EventKind::Card, 2);
}

}  // namespace

void card_event(Machine& m, u32 arg, u64) {
    CardState& c = C(m);
    switch (arg) {
        case 0:
        case 1:  // the next word of the block is on the bus (arg 0: after the command and gap)
            if (!c.busy) break;
            if (c.block_bytes == 0) {
                finish_block(m);
                break;
            }
            c.word = next_word(m);
            c.word_ready = true;
            dma_trigger_card(m);
            m.note_change();
            break;
        case 2: c.spi_busy = false; m.note_change(); break;
        case 3:
            if (c.write_in_progress) c.write_in_progress = false;
            m.note_change();
            break;
    }
}

void register_card(std::vector<IoReg>& regs) {
    auto add = [&](u32 address, u8 width, const char* name, IoReadFn r, IoWriteFn w, bool subword = false) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = 3;
        x.name = name;
        x.device = "card";
        x.read = r;
        x.write = w;
        x.subword = subword;
        regs.push_back(x);
    };
    add(0x040001A0, 2, "AUXSPICNT", auxcnt_read, auxcnt_write, true);
    add(0x040001A2, 2, "AUXSPIDATA", auxdata_read, auxdata_write, true);
    add(0x040001A4, 4, "ROMCTRL", romctrl_read, romctrl_write, true);
    for (int i = 0; i < 8; ++i)
        add(0x040001A8 + i, 1, "CARDCMD", nullptr, [](Machine& m, int cpu, u32 a, u32 v) {
            require_owner(m, cpu, a, 1, v);
            C(m).command[a - 0x040001A8] = static_cast<u8>(v);
        });
    add(0x04100010, 4, "CARDDATA", data_read, nullptr);
}

}  // namespace ndogs
