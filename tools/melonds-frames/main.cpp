// melonds-frames: runs a cartridge on melonDS 1.1's core, headless, with FreeBIOS and the generated firmware (no dumps), and writes PNGs of both screens at the frames asked for, a
// per-frame hash list and a JSON manifest (DESIGN.txt section 6). It reads the input scripts of tests/README-input-script.txt, applied before each frame runs.
//
// Frame F is the F-th call of NDS::RunFrame: scanlines 0 to 262 from power on, so its VBlank is VBlank number F and the framebuffers afterwards hold the picture of its 192 visible scanlines,
// the same frame numbering as nintendogs-tool's screenshots (src/system/video_system.cpp). The settings follow the ones the synthesised firmware and the tool's headless runs use, so that the two
// emulators start from the same state: owner "Player", colour 0, birthday 1 January, English, the touch calibration of src/system/firmware.h, a blank 2 Mbit flash save, RTC 2000-01-01 00:00:00.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#include "input_script.h"

#include "Args.h"
#include "GPU.h"
#include "NDS.h"
#include "NDSCart.h"
#include "Platform.h"
#include "SPI_Firmware.h"

namespace melonDS::Platform {
void set_verbose(bool verbose);
bool stop_requested(StopReason& reason);
}  // namespace melonDS::Platform

int spu_replay(const std::string& log_file, const std::string& out_file, bool verbose);   // spu_replay.cpp

namespace fs = std::filesystem;
namespace input_script = ndogs::input_script;
using namespace melonDS;

namespace {

constexpr const char* kHarnessVersion = "melonds-frames 1";

struct Options {
    std::string spu_replay, spu_out, spu_writes;
    std::string rom, script, out = "melonds-frames-out", frames, rtc = "2000-01-01T00:00:00", dump_ram, ram_dump, poke, save;
    std::uint64_t until = 0;
    bool hashes = false, verbose = false;
};

// Every ARM7 write to the sound registers with the time it happened (in master clock cycles / 1024 + 1: the mixer step it precedes), for the sequencer comparison (nintendogs-tool sound --check --their-writes).
struct SpuWrite {
    std::uint32_t kind_width, step, a, b;
};
std::vector<SpuWrite> g_spu_writes;

class LoggingNDS final : public NDS {
public:
    using NDS::NDS;
    void ARM7Write8(u32 addr, u8 val) override {
        log(addr, 1, val);
        NDS::ARM7Write8(addr, val);
    }
    void ARM7Write16(u32 addr, u16 val) override {
        log(addr, 2, val);
        NDS::ARM7Write16(addr, val);
    }
    void ARM7Write32(u32 addr, u32 val) override {
        log(addr, 4, val);
        NDS::ARM7Write32(addr, val);
    }

private:
    void log(u32 addr, int width, u32 val) {
        if (addr >= 0x04000400 && addr < 0x04000520) g_spu_writes.push_back({static_cast<std::uint32_t>(width) << 8, static_cast<std::uint32_t>(ARM7Timestamp / 1024 + 1), addr, val});
    }
};

[[noreturn]] void die(const std::string& message, int code = 2) {
    std::fprintf(stderr, "melonds-frames: %s\n", message.c_str());
    std::exit(code);
}

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in) die("cannot read " + path);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

// "a,b,c-d,e-f/step": the frames to write.
std::set<std::uint64_t> parse_frames(const std::string& text) {
    std::set<std::uint64_t> frames;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        const std::string item = text.substr(at, end - at);
        at = end + 1;
        if (item.empty()) continue;
        std::uint64_t a = 0, b = 0, step = 1;
        const std::size_t dash = item.find('-'), slash = item.find('/');
        try {
            a = std::stoull(item.substr(0, dash));
            b = dash == std::string::npos ? a : std::stoull(item.substr(dash + 1, slash == std::string::npos ? std::string::npos : slash - dash - 1));
            if (slash != std::string::npos) step = std::stoull(item.substr(slash + 1));
        } catch (...) {
            die("bad frame list item '" + item + "'");
        }
        if (a < 1 || b < a || step < 1) die("bad frame list item '" + item + "'");
        for (std::uint64_t f = a; f <= b; f += step) frames.insert(f);
    }
    return frames;
}

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {   // GBATEK: the firmware's CRC-16, polynomial A001h, initial value FFFFh
    std::uint32_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return static_cast<std::uint16_t>(crc);
}

// The 0x100-byte user settings the tool's synthesised firmware writes (src/system/firmware.cpp, write_user_settings with the default OwnerProfile), written into both copies of the
// generated firmware so that the guest finds the same owner, birthday, language and touch calibration, and the same bytes at 0x027FFC80.
void write_user_settings(Firmware& firmware) {
    auto put16 = [](std::uint8_t* b, std::size_t at, std::uint16_t v) { b[at] = static_cast<std::uint8_t>(v), b[at + 1] = static_cast<std::uint8_t>(v >> 8); };
    for (int copy = 0; copy < 2; ++copy) {
        std::uint8_t* b = firmware.GetUserDataPosition() + 0x100 * copy;
        std::memset(b, 0, 0x100);
        put16(b, 0x00, 5);
        b[0x02] = 0;   // favourite colour
        b[0x03] = 1;   // birthday month
        b[0x04] = 1;   // birthday day
        const char16_t nick[] = u"Player";
        for (int i = 0; i < 6; ++i) put16(b, 0x06 + 2 * i, nick[i]);
        put16(b, 0x1A, 6);
        put16(b, 0x50, 0);
        put16(b, 0x58, 512), put16(b, 0x5A, 512);
        b[0x5C] = 32, b[0x5D] = 32;
        put16(b, 0x5E, 3584), put16(b, 0x60, 2560);
        b[0x62] = 224, b[0x63] = 160;
        put16(b, 0x64, 1);   // English, every flag clear
        b[0x66] = 0;
        std::memset(b + 0x68, 0, 4);   // RTC offset
        std::memset(b + 0x6C, 0xFF, 4);
        put16(b, 0x70, static_cast<std::uint16_t>(copy));
        put16(b, 0x72, crc16(b, 0x70));
        put16(b, 0x74, 0);
        b[0x75] = 1;
        put16(b, 0x76, 0x3F);
        put16(b, 0xFE, crc16(b + 0x74, 0x8A));
    }
}

std::uint64_t hash_screen(const std::uint32_t* pixels) {   // FNV-1a over the RGB bytes of 256x192 pixels: the hash nintendogs-tool's `compare` computes for its own frames
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < 256 * 192; ++i) {
        const std::uint32_t p = pixels[i];
        for (int shift : {16, 8, 0}) {
            h ^= (p >> shift) & 0xFF;
            h *= 0x100000001B3ull;
        }
    }
    return h;
}

void write_png(const fs::path& file, const std::uint32_t* pixels) {
    std::vector<std::uint8_t> rgba(256 * 192 * 4);
    for (int i = 0; i < 256 * 192; ++i) {
        const std::uint32_t p = pixels[i];   // melonDS: 0xFFRRGGBB after its 6-bit to 8-bit conversion
        rgba[i * 4 + 0] = static_cast<std::uint8_t>(p >> 16), rgba[i * 4 + 1] = static_cast<std::uint8_t>(p >> 8), rgba[i * 4 + 2] = static_cast<std::uint8_t>(p), rgba[i * 4 + 3] = 255;
    }
    std::vector<std::uint8_t> bytes;
    auto collect = [](void* context, void* data, int size) { static_cast<std::vector<std::uint8_t>*>(context)->insert(static_cast<std::vector<std::uint8_t>*>(context)->end(), static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + size); };
    if (!stbi_write_png_to_func(collect, &bytes, 256, 192, 4, rgba.data(), 256 * 4)) die("could not encode " + file.string(), 3);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) die("could not write " + file.string(), 3);
}

std::string json_string(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\', r += c;
        else if (static_cast<unsigned char>(c) < 0x20) r += std::format("\\u{:04x}", static_cast<int>(c));
        else r += c;
    }
    return r + "\"";
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) die("missing value after " + arg);
            return argv[++i];
        };
        if (arg == "--rom") o.rom = value();
        else if (arg == "--script") o.script = value();
        else if (arg == "--out") o.out = value();
        else if (arg == "--frames") {
            o.frames = value();
            if (!o.frames.empty() && o.frames[0] == '@') {   // @FILE: the list is in a file (nintendogs-tool compare --reference-frames writes one)
                const auto bytes = read_file(o.frames.substr(1));
                o.frames.assign(bytes.begin(), bytes.end());
                while (!o.frames.empty() && (o.frames.back() == '\n' || o.frames.back() == '\r')) o.frames.pop_back();
            }
        }
        else if (arg == "--until") o.until = std::stoull(value());
        else if (arg == "--rtc") o.rtc = value();
        else if (arg == "--save") o.save = value();   // a raw 256 KiB .sav the cartridge starts with (copied; melonDS's writes never reach the file)
        else if (arg == "--dump-ram") o.dump_ram = value();   // ADDRESS,LENGTH: the guest memory at frame 1's end, to out/ram_<address>.bin
        else if (arg == "--ram-dump") o.ram_dump = value();   // FRAME[,FRAME..]: main RAM (4 MiB) after those frames, to out/ram_frame_<N>.bin
        else if (arg == "--poke") o.poke = value();   // FRAME:HEXADDRESS=HEXVALUE,..: main RAM words written after that frame runs. A diagnostic to separate the causes of a difference, never part of a result
        else if (arg == "--spu-replay") o.spu_replay = value();   // a sound log (src/system/sound_log.h): melonDS's SPU driven by its register writes, no game
        else if (arg == "--spu-out") o.spu_out = value();
        else if (arg == "--spu-writes") o.spu_writes = value();   // FILE: every ARM7 write to the sound registers (0x04000400-0x0400051F) with its time, in src/system/sound_log.h's format (the sequencer comparison)
        else if (arg == "--hashes") o.hashes = true;
        else if (arg == "--verbose") o.verbose = true;
        else if (arg == "--help" || arg == "-h") {
            std::puts("usage: melonds-frames --rom FILE.nds [--script FILE] --out DIR [--frames LIST] [--until N] [--hashes] [--rtc YYYY-MM-DDTHH:MM:SS] [--save FILE.sav] [--dump-ram ADDRESS,LENGTH]\n"
                      "  --save    the raw 256 KiB backup image the cartridge starts with (the file is never written)\n"
                      "  --frames  the frames to write as PNGs: a comma list of N, A-B or A-B/STEP (frame 1 is the first RunFrame), or @FILE holding the list\n"
                      "  --until   the last frame to run (default: the last frame listed or the script's last event plus 60)\n"
                      "  --hashes  write frames.tsv: a hash of both screens for every frame run");
            return 0;
        } else die("unknown option " + arg);
    }
    if (!o.spu_replay.empty()) {
        if (o.spu_out.empty()) die("--spu-replay needs --spu-out FILE");
        return spu_replay(o.spu_replay, o.spu_out, o.verbose);
    }
    if (o.rom.empty()) die("--rom is required");
    Platform::set_verbose(o.verbose);

    input_script::Script script;
    if (!o.script.empty()) {
        const auto bytes = read_file(o.script);
        try {
            script = input_script::parse(std::string(bytes.begin(), bytes.end()), o.script);
        } catch (const std::exception& e) {
            die(e.what());
        }
        for (const auto& e : script.events)
            if (e.line != 0) die(std::format("{}: the harness runs whole frames: `line` is not supported (event at frame {}, line {})", o.script, e.frame, e.line));
    }
    const std::set<std::uint64_t> wanted = parse_frames(o.frames);
    std::uint64_t last = o.until;
    if (!last) last = !wanted.empty() ? *wanted.rbegin() : script.last_frame + 60;
    if (wanted.empty() && !o.hashes) die("nothing to write: give --frames and/or --hashes");

    int year = 2000, month = 1, day = 1, hour = 0, minute = 0, second = 0;
    if (std::sscanf(o.rtc.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) < 3) die("--rtc wants YYYY-MM-DDTHH:MM:SS");

    // The cartridge: a 2 Mbit flash save (what the ROM list gives this game code: 256 KiB), erased to FFh or as --save holds it.
    const std::vector<std::uint8_t> rom = read_file(o.rom);
    auto romdata = std::make_unique<std::uint8_t[]>(rom.size());
    std::memcpy(romdata.get(), rom.data(), rom.size());
    NDSCart::NDSCartArgs cartargs;
    cartargs.SRAM = std::make_unique<std::uint8_t[]>(0x40000);
    std::memset(cartargs.SRAM.get(), 0xFF, 0x40000);
    cartargs.SRAMLength = 0x40000;
    if (!o.save.empty()) {
        const std::vector<std::uint8_t> save = read_file(o.save);
        if (save.size() != 0x40000) die("--save wants a raw .sav of 262144 bytes (this game's 2 Mbit flash), not " + std::to_string(save.size()));
        std::memcpy(cartargs.SRAM.get(), save.data(), save.size());
    }
    auto cart = NDSCart::ParseROM(std::move(romdata), static_cast<std::uint32_t>(rom.size()), nullptr, std::move(cartargs));
    if (!cart) die("melonDS could not parse the ROM", 3);
    const NDSHeader& header = cart->GetHeader();
    char game_code[5] = {};
    std::memcpy(game_code, header.GameCode, 4);

    NDSArgs args;   // FreeBIOS (the default) and the generated firmware: nothing dumped
    args.JIT = std::nullopt;
    write_user_settings(args.Firmware);
    // The wireless MAC address in the firmware header: the game mixes it into its random number seed with the RTC (found by diffing main RAM against the tool's: 0x021A28D8), so the two
    // emulators must give it the same one: the tool's synthesised firmware has 00:16:56:00:00:01 (src/system/firmware.cpp).
    args.Firmware.GetHeader().MacAddr = {0x00, 0x16, 0x56, 0x00, 0x00, 0x01};
    args.Firmware.UpdateChecksums();
    auto nds_owner = std::make_unique<LoggingNDS>(std::move(args), nullptr);   // on the heap: the machine's RAM and framebuffers are tens of MiB, more than the stack
    NDS& nds = *nds_owner;
    nds.SetNDSCart(std::move(cart));
    nds.Reset();
    nds.SetupDirectBoot(fs::path(o.rom).filename().string());
    nds.RTC.SetDateTime(year, month, day, hour, minute, second);
    nds.Start();

    fs::create_directories(fs::path(o.out));
    std::string hashes_text = "frame\ttop\tbottom\n";
    std::string images;
    std::size_t next_event = 0;
    bool lid_closed = false;
    std::map<std::uint64_t, std::string> ram_files;
    const auto started = std::chrono::steady_clock::now();
    std::uint64_t frames_run = 0;
    for (std::uint64_t frame = 1; frame <= last; ++frame) {
        while (next_event < script.events.size() && script.events[next_event].frame <= frame) {
            const auto& e = script.events[next_event++];
            nds.SetKeyMask(static_cast<std::uint32_t>(e.keys & 0x3FF) | (static_cast<std::uint32_t>(e.ext & 3) << 10));
            if (e.pen) nds.TouchScreen(e.pen_x, e.pen_y);
            else nds.ReleaseScreen();
            if (e.lid_closed != lid_closed) nds.SetLidClosed(e.lid_closed), lid_closed = e.lid_closed;
        }
        nds.RunFrame();
        frames_run = frame;
        Platform::StopReason reason;
        if (Platform::stop_requested(reason) || !nds.IsRunning()) die(std::format("melonDS stopped at frame {} (reason {})", frame, static_cast<int>(reason)), 1);

        for (std::size_t at = 0; at < o.poke.size();) {
            std::size_t end = o.poke.find(',', at);
            if (end == std::string::npos) end = o.poke.size();
            const std::string item = o.poke.substr(at, end - at);
            at = end + 1;
            const std::size_t colon = item.find(':'), eq = item.find('=');
            if (colon == std::string::npos || eq == std::string::npos || eq < colon) die("--poke wants FRAME:HEXADDRESS=HEXVALUE, not '" + item + "'");
            if (std::stoull(item.substr(0, colon)) == frame)
                nds.ARM9Write32(static_cast<std::uint32_t>(std::stoul(item.substr(colon + 1, eq - colon - 1), nullptr, 16)), static_cast<std::uint32_t>(std::stoul(item.substr(eq + 1), nullptr, 16)));
        }
        if (!o.ram_dump.empty()) {
            for (std::size_t at = 0; at < o.ram_dump.size();) {
                std::size_t end = o.ram_dump.find(',', at);
                if (end == std::string::npos) end = o.ram_dump.size();
                if (std::stoull(o.ram_dump.substr(at, end - at)) == frame)
                    std::ofstream(fs::path(o.out) / std::format("ram_frame_{}.bin", frame), std::ios::binary).write(reinterpret_cast<const char*>(nds.MainRAM), 0x400000);
                at = end + 1;
            }
        }
        const bool want_png = wanted.count(frame) != 0;
        if (!want_png && !o.hashes && !(frame == 1 && !o.dump_ram.empty())) continue;
        const std::uint32_t* top = nds.GPU.Framebuffer[nds.GPU.FrontBuffer][0].get();
        const std::uint32_t* bottom = nds.GPU.Framebuffer[nds.GPU.FrontBuffer][1].get();
        const std::uint64_t top_hash = hash_screen(top), bottom_hash = hash_screen(bottom);
        if (o.hashes) hashes_text += std::format("{}\t{:016x}\t{:016x}\n", frame, top_hash, bottom_hash);
        if (want_png) {
            const std::string name = std::format("frame_{:06}", frame);
            write_png(fs::path(o.out) / (name + "_top.png"), top);
            write_png(fs::path(o.out) / (name + "_bottom.png"), bottom);
            if (!images.empty()) images += ",\n";
            images += std::format("    {{\"frame\": {}, \"top\": \"{}_top.png\", \"bottom\": \"{}_bottom.png\", \"top_hash\": \"{:016x}\", \"bottom_hash\": \"{:016x}\"}}", frame, name, name, top_hash, bottom_hash);
        }
        if (frame == 1 && !o.dump_ram.empty()) {
            unsigned long address = 0, length = 0;
            if (std::sscanf(o.dump_ram.c_str(), "%lx,%lu", &address, &length) != 2) die("--dump-ram wants HEXADDRESS,LENGTH");
            std::vector<std::uint8_t> bytes(length);
            for (unsigned long k = 0; k < length; ++k) bytes[k] = nds.ARM9Read8(static_cast<std::uint32_t>(address + k));
            const std::string file = std::format("ram_{:08x}.bin", address);
            std::ofstream(fs::path(o.out) / file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            ram_files[address] = file;
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (!o.spu_writes.empty()) {
        std::ofstream w(fs::path(o.spu_writes), std::ios::binary);
        const std::uint32_t version = 1, count = static_cast<std::uint32_t>(g_spu_writes.size()), flags = 2;
        w.write("NSLG", 4), w.write(reinterpret_cast<const char*>(&version), 4), w.write(reinterpret_cast<const char*>(&count), 4), w.write(reinterpret_cast<const char*>(&flags), 4);
        w.write(reinterpret_cast<const char*>(g_spu_writes.data()), static_cast<std::streamsize>(g_spu_writes.size() * sizeof(SpuWrite)));
    }

    if (o.hashes) std::ofstream(fs::path(o.out) / "frames.tsv", std::ios::binary) << hashes_text;
    std::string marks;
    for (const auto& [frame, name] : script.marks) marks += std::format("{}{{\"frame\": {}, \"name\": {}}}", marks.empty() ? "" : ", ", frame, json_string(name));
    std::string manifest = std::format(
        "{{\n  \"harness\": {},\n  \"melonds\": \"1.1\",\n  \"core\": \"interpreter, software 2D and 3D renderers, FreeBIOS, generated firmware, direct boot\",\n"
        "  \"rom\": {{\"file\": {}, \"size\": {}, \"game_code\": {}}},\n  \"save\": \"blank 2 Mbit flash (256 KiB of FFh)\",\n  \"rtc\": {},\n"
        "  \"owner\": {{\"nickname\": \"Player\", \"colour\": 0, \"birthday\": \"01-01\", \"language\": \"English\"}},\n  \"script\": {},\n  \"marks\": [{}],\n"
        "  \"frames_run\": {},\n  \"host_seconds\": {:.2},\n  \"hashes\": {},\n  \"images\": [\n{}\n  ]\n}}\n",
        json_string(kHarnessVersion), json_string(fs::path(o.rom).filename().string()), rom.size(), json_string(game_code), json_string(o.rtc),
        o.script.empty() ? "null" : json_string(o.script), marks, frames_run, seconds, o.hashes ? "\"frames.tsv\"" : "null", images);
    std::ofstream(fs::path(o.out) / "manifest.json", std::ios::binary) << manifest;
    std::printf("melonds-frames: %llu frames in %.2f s, %zu frame image pairs in %s\n", static_cast<unsigned long long>(frames_run), seconds, wanted.size(), o.out.c_str());
    return 0;
}
