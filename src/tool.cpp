// nintendogs-tool: install, recompilation and diagnostics (DESIGN.txt section 8).
//
// Every command is non-interactive, prints progress to stderr, prints a JSON
// result to stdout (also saved in data/local/reports/<command>.json) and exits with:
//   0 success, 1 a check failed or the input is unsupported, 2 usage error, 3 internal error.

#include <print>
#include <sstream>

#include "common/cpu.h"
#include "cpu/arena.h"
#include "cpu/cpu_command.h"
#include "cpu/dispatch.h"
#include "cpu/runtime.h"
#include "common/crc.h"
#include "common/file.h"
#include "common/frame_list.h"
#include "common/json.h"
#include "common/json_read.h"
#include "common/option_value.h"
#include "common/selftest.h"
#include "common/sha256.h"
#include "install/decompress.h"
#include "install/install.h"
#include "install/supported.h"
#include "recompiler/arm_decode.h"
#include "recompiler/census.h"
#include "recompiler/disasm.h"
#include "recompiler/images.h"
#include "recompiler/recompile.h"
#include "system/hardware_names.h"
#include "system/run.h"
#include "system/compare_command.h"
#include "system/frame_command.h"
#include "system/audio_command.h"
#include "system/sound_command.h"
#include "system/touch_command.h"
#include "system/video_commands.h"
#include "system/machine.h"

using namespace ndogs;

namespace {

constexpr const char* kUsage = R"(usage: nintendogs-tool <command> [options]

commands:
  selftest   check hashing, CRCs, decompression, the ARM/Thumb decoder and the register names against known answers
  verify     check the ROM without writing anything
  extract    verify, then unpack the binaries, overlays and NitroFS into data/local and record the layout in knowledge
  census     explore both CPUs' code and count instructions, functions, SWIs, I/O registers, assets, textures and sounds
             into knowledge (needs extract)
  inspect    <arm9|arm7> <address-hex> [--mode arm|thumb] [--count n] [--overlay n]
             the image holding an address, its region or register, and LLVM's disassembly (needs extract)
  recompile  [--stage analysis|generate|tests|all] [--shard-window bytes]
             translate every instruction the exploration reaches into C++ in data/local/generated, and write the
             reports data/local/reports/recompile.json and knowledge/recompile_summary.json (needs extract). --stage
             all (the default) also writes the CPU test functions to data/local/generated_tests, which cpu --unicorn needs;
             generate leaves them out, and tests writes only them.
  run        [--frames n] [--survey] [--watchdog-ms n] [--rtc 2000-01-01T00:00:00] [--state-hashes] [--snapshot list] [--profile]
             [--render] [--reference] [--check-video] [--no-render] [--screenshots list] [--screenshot-dir dir] [--frame-hashes file] [--ram-dump frame:file,..] [--capture frames] [--vk-validation] [--eager-capture] [--vram-hashes list] [--script file] [--save file.sav] [--scale 1-4] [--audio-wav file.wav] [--mic-wav file.wav] [--sound-log file] [--touch-trace file [--touch-trace-frames A-B]]
             boot the translated game on the machine, headless and muted, and run it until it stops, the frames are done or it hangs: the report
             names the stop, the progress, the hardware coverage by device, the ranked queue of what nothing implements yet and the run-time
             dispatch targets. --survey records unimplemented registers and SWIs and goes on (a diagnostic run, never a result). Needs recompile.
             --state-hashes writes data/local/reports/state_hashes.tsv (a hash of every memory and of the device state at each VBlank). --snapshot takes a
             comma list of frame numbers, first-display and first-swap and writes raw video state to data/local/snapshots (format: knowledge/snapshot_format.txt).
             A run composes both 2D engines and the 3D engine on the GPU at every VBlank by default (--render says so; --no-render runs with no renderer, where display capture stops the run), --reference with the CPU reference, --check-video with both and compares them bit for bit; --screenshots takes a
             comma list of frames (N, A-B or A-B/STEP) and writes a 256x192 PNG of each screen of those frames to data/local/screenshots or --screenshot-dir; --capture takes frames (N, A-B or A-B/STEP): each frame's full state is written in the snapshot format to data/local/captures/frame_<n>_frame (read it with `frame`), and data/local/captures/summary.tsv gets a line for every VBlank of the run; --frame-hashes writes a TSV with an FNV-1a hash of both screens at every VBlank (what `compare` aligns frames with); --vk-validation turns the Vulkan validation layer on.
             --profile times the scheduler, the events and the I/O handlers and samples where the host spends its time.
  gx         --check [--frames n] [--snapshot-dir dir]... [--vk-validation] | --geometry | --bench-dirty
             hold the GPU's 2D composer to the CPU reference: every known-answer case through the GPU and through both against each other, the harness's own controls, each
             snapshot directory rendered by both and compared pixel by pixel, and with --frames the game run for that many frames with every frame composed by both and compared.
             --geometry runs the geometry engine's known answers (matrices, stacks, lighting, the test commands, primitive assembly, clipping, the swap) and the rasteriser's on the CPU reference.
             --bench-dirty times the ways of finding the VRAM pages the CPUs wrote (write watch, scans, write protection) on this host
  replay     <snapshot dir> [--renderer gpu|reference] [--screen both|top|bottom|a|b] [--layer all|bg0|bg1|bg2|bg3|obj|backdrop] [--vk-validation]
             render a video snapshot (data/local/snapshots, written by run --snapshot) with no CPUs: PNGs of 256x192 in data/local/replay
  compare    <a.png> <b.png> [--tolerance n] [--rect x,y,w,h] [--out dir] | --refs file --ours dir [--scene id,..] [--script file] [--out dir] | --reference-frames [--refs file] [--script file] [--out dir] | --sheet dir --frames list --out file.png [--cols n]
             image comparison per screen at 256x192 with masks and tolerances: two images; or every scene of the reference catalogue (knowledge/references.json) against our run's frames (data/local/compare:
             side by side with the difference); or a contact sheet of the frames `run --screenshots` wrote
  frame      <capture dir> [--polygons] [--lines] | <capture dir> --pixel top|bottom|a|b,x,y
             read a frame capture (run --capture, run --snapshot: knowledge/snapshot_format.txt): both engines' per-line register state, the polygons with their attributes and the problems the CPU
             reference finds; --pixel traces one pixel through the layers, the 3D polygons that reached it and the texels that coloured it
  audio      --make-clip file.wav [--kind a|b|c|tone|noise|blow] [--seconds s] [--hz f] [--level x] [--seed n] | --analyse file.wav | --script file --frames n [--out file.wav] [--mic]
             synthetic clips for the microphone scenarios (a, b, c are different made-up words; deterministic), an analysis of a WAV, or a headless run that writes the mixer's output (and, with --mic, what the game read from the microphone)
  sound      --check [--log file] [--theirs file] | --scenario steps [--seed n] [--melonds-rules] [--log file]
             replay a sound log (run --sound-log) through the mixer sample for sample: against the recorded run, with melonDS's rules against GBATEK's, and, with --theirs (tools/melonds-frames
             --spu-replay's outputs), against melonDS's own SPU; every disagreement is attributed to a rule or fails
  touch      --sweep
             prove the stylus's pixel mapping through the game's own code: every pixel 0-255 x 0-191, at several positions inside it, is put on the touch controller, read through the SPI as the
             ARM7's SDK does and converted by the game's translated TP_GetCalibratedPoint with the synthesised calibration (needs recompile)
  boot       --plan
             the static boot path on both CPUs, the SWIs and registers it reaches, and the hardware frontier ranked by device (needs extract)
  cpu        [--smoke] [--unicorn] [--unicorn-functions] [--only text] [--cases n] [--functions n]
             check the translated CPU code: the SDK copy and fill routines against the host's memcpy and memset,
             every reached instruction form and whole functions against Unicorn (built by third_party/unicorn/build.cmd;
             needs recompile --stage all for --unicorn)

options:
  --rom <file>        use this ROM instead of searching "Nintendogs - Best Friends/"
  --game <folder>     search this folder for the ROM
)";

void usage_selftests(const CheckFn& check);   // after parse_arguments, below

int command_selftest(JsonWriter& result) {
    int failures = 0;
    result.key("tests").begin_array();
    auto check = [&](std::string_view name, bool ok) {
        result.begin_object().field("name", name).field("ok", ok).end_object();
        if (!ok) ++failures;
    };
    auto bytes_of = [](std::string_view text) { return std::span(reinterpret_cast<const u8*>(text.data()), text.size()); };

    const std::pair<std::string, std::string> vectors[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {std::string(1000000, 'a'), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"},
    };
    for (const bool hardware : {false, true}) {
        if (hardware && !cpu_has_sha()) continue;
        sha256_set_hardware(hardware);
        for (const auto& [text, digest] : vectors)
            check(std::format("sha256 {} ({} bytes)", hardware ? "sha-ni" : "portable", text.size()), hex(Sha256::of(bytes_of(text))) == digest);
    }
    sha256_set_hardware(true);

    check("crc16 (0xA001, init 0xFFFF) of 123456789", crc16(bytes_of("123456789")) == 0x4B37);
    check("crc32 of 123456789", crc32(bytes_of("123456789")) == 0xCBF43926);

    // BLZ, read backwards: literals c, b, a, then an 18-byte match at distance 3.
    const auto blz = [](std::string_view in_hex) {
        const auto in = *parse_hex(in_hex);
        const auto out = blz_decompress(in);
        return std::string(out.begin(), out.end());
    };
    std::string abc;
    for (int i = 0; i < 7; ++i) abc += "abc";
    check("blz literals and match", blz("00f0616263100e00000807000000") == abc);
    check("blz keeps the stored prefix", blz("585900f0616263100e00000807000000") == "XY" + abc);
    check("blz without growth is stored plain", blz("41424344" "0800000800000000") == "ABCD");
    bool rejected = false;
    try {
        blz("00ff616263100e00000807000000");  // the match reaches past the end
    } catch (const Failure&) {
        rejected = true;
    }
    check("blz rejects a match outside the image", rejected);

    const auto lz = [](std::string_view in_hex) {
        const auto in = *parse_hex(in_hex);
        const auto out = lz77_decompress(in);
        return std::string(out.begin(), out.end());
    };
    check("lz77 literals and overlapping match", lz("100c00001061626360020000") == "abcabcabcabc");
    rejected = false;
    try {
        lz("100c0000106162636005");  // distance 6 before the start
    } catch (const Failure&) {
        rejected = true;
    }
    check("lz77 rejects a match before the start", rejected);
    check("lz77 detection", looks_like_lz77(*parse_hex("100c00001061626360020000")) && !looks_like_lz77(*parse_hex("4e415243fffe0001")));

    {
        // The right game, version and size, but a damaged header that puts the ARM9 program in the last bytes of the 32-bit range.
        VerifiedRom rom;
        rom.bytes.resize(kUsedSize);
        const u32 offset = 0xFFFFFFFC;
        std::memcpy(rom.bytes.data() + 12, kGameCode.data(), 4);
        std::memcpy(rom.bytes.data() + 0x20, &offset, 4);
        check("a ROM whose header points outside the file is refused", !rom_mismatch(rom).empty());
    }

    // Decoder: flow and targets of hand-assembled instructions.
    const auto arm = [](u32 word, u32 at, Isa isa = Isa::v5te) {
        u8 b[4];
        std::memcpy(b, &word, 4);
        return decode(b, at, at, Mode::arm, isa);
    };
    const auto thumb = [](std::initializer_list<u16> halfwords, u32 at, Isa isa = Isa::v5te) {
        std::vector<u8> b;
        for (u16 h : halfwords) b.push_back(static_cast<u8>(h)), b.push_back(static_cast<u8>(h >> 8));
        return decode(b, at, at, Mode::thumb, isa);
    };
    {
        const Insn bl = arm(0xEB000000, 0x02000000);
        check("arm BL target", bl.flow == Flow::call && bl.target == 0x02000008 && bl.target_mode == Mode::arm);
        const Insn blx = arm(0xFB000000, 0x02000000);
        check("arm BLX immediate (H set) targets Thumb", blx.flow == Flow::call && blx.target == 0x0200000A && blx.target_mode == Mode::thumb);
        check("arm BLX immediate is undefined on ARMv4T", arm(0xFA000000, 0x02000000, Isa::v4t).flow == Flow::undefined);
        check("arm BX LR returns", arm(0xE12FFF1E, 0).flow == Flow::ret);
        check("arm LDMFD SP!, {r4, pc} returns", arm(0xE8BD8010, 0).flow == Flow::ret);
        check("arm SUBS PC, LR, #4 is an exception return", arm(0xE25EF004, 0).flow == Flow::exception_return);
        const Insn ldr = arm(0xE59F0010, 0x02000000);
        check("arm LDR literal address", ldr.literal && ldr.literal_address == 0x02000018 && ldr.memory.rt == 0);
        const Insn add = arm(0x908FF100, 0);
        check("arm ADDLS PC, PC, R0, LSL #2 is a table", add.table == TableKind::arm_add_pc && add.table_index == 0 && add.cond == 9);
        const Insn swi = arm(0xEF050000, 0);
        check("arm SWI number from the comment's top byte", swi.flow == Flow::swi && swi.swi == 5);
        const Insn mov = arm(0xE3A00301, 0);
        check("arm MOV R0, #0x04000000", mov.value.op == Alu::mov && mov.value.rm == kNoReg && mov.value.imm == 0x04000000);
        const Insn mcr = arm(0xEE070F90, 0);
        check("arm MCR p15, 0, R0, c7, c0, 4", mcr.coprocessor.valid && mcr.coprocessor.cp == 15 && mcr.coprocessor.crn == 7 && mcr.coprocessor.opc2 == 4 && !mcr.coprocessor.read);
        check("arm CLZ is undefined on ARMv4T", arm(0xE16F0F11, 0, Isa::v4t).flow == Flow::undefined && arm(0xE16F0F11, 0).flow == Flow::normal);
        const Insn pair = thumb({0xF000, 0xF800}, 0x02000000);
        check("thumb BL pair", pair.flow == Flow::call && pair.size == 4 && pair.target == 0x02000004 && pair.target_mode == Mode::thumb);
        const Insn pair_x = thumb({0xF000, 0xE800}, 0x02000002);
        check("thumb BLX pair targets ARM, aligned", pair_x.flow == Flow::call && pair_x.target == 0x02000004 && pair_x.target_mode == Mode::arm);
        check("thumb BLX pair is undefined on ARMv4T", thumb({0xF000, 0xE800}, 0, Isa::v4t).flow == Flow::undefined);
        const Insn lit = thumb({0x4801}, 0x02000002);
        check("thumb LDR literal aligns PC", lit.literal && lit.literal_address == 0x02000008);
        check("thumb POP {pc} returns", thumb({0xBD00}, 0).flow == Flow::ret);
        check("thumb BX LR returns", thumb({0x4770}, 0).flow == Flow::ret);
        const Insn bxpc = thumb({0x4778}, 0x02000002);
        check("thumb BX PC switches to ARM", bxpc.flow == Flow::branch && bxpc.target == 0x02000004 && bxpc.target_mode == Mode::arm);
        const Insn bne = thumb({0xD1FE}, 0x02000010);
        check("thumb BNE to itself", bne.flow == Flow::branch && bne.target == 0x02000010 && bne.cond == 1);
        check("thumb SWI number", thumb({0xDF06}, 0).swi == 6);
    }

    // Register names.
    check("io names", io_register_label(Cpu::arm9, 0x04000304) == "POWCNT1" && io_register_label(Cpu::arm9, 0x04001000) == "DISPCNT_B" &&
                          io_register_label(Cpu::arm7, 0x04000400) == "SOUND0CNT" && io_register_label(Cpu::arm7, 0x040004FA) == "SOUND15PNT" && io_register_label(Cpu::arm7, 0x040004F6) == "SOUND15SAD+2" &&
                          io_register_label(Cpu::arm9, 0x040000BA) == "DMA0CNT+2" && io_register_label(Cpu::arm7, 0x040001C2) == "SPIDATA");
    check("swi names", swi_name(Cpu::arm7, 0x1B) == "GetPitchTable" && swi_name(Cpu::arm9, 0x1B).empty());
    check("instruction form", instruction_form("ldr r0, [pc, #0x10]", 14) == "ldr r, [pc, #]" && instruction_form("bne #-0x8", 1) == "b<c> #" &&
                                  instruction_form("push {r4, r5, lr}", 14) == "push {list,lr}");

    cpu_selftests(check);
    recompiler_selftests(check);
    system_selftests(check);
    video_selftests(check);
    setup_selftests(check);
    usage_selftests(check);
    // The generated records in knowledge/ hold what their readers will find: valid JSON, no key twice. (Absent when the tool runs elsewhere.)
    std::error_code absent;
    for (const auto& entry : fs::directory_iterator("knowledge", absent)) {
        if (entry.path().extension() != ".json") continue;
        std::string why;
        try {
            const std::vector<u8> bytes = read_file(entry.path());
            parse_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        } catch (const Failure& f) {
            why = std::format(" ({})", f.what());
        }
        check(std::format("{} is valid JSON{}", display(entry.path()), why), why.empty());
    }
#ifdef NDOGS_HAVE_GUEST
    {
        // The generated tables: every table sorted by address with no duplicates, and every entry a function.
        tables_install(&guest_tables());
        const GuestTables& t = guest_tables();
        auto sorted = [](const DispatchTable& table) {
            for (u32 i = 0; i < table.count; ++i) {
                if (!table.entries[i].fn) return false;
                if (i && table.entries[i - 1].address >= table.entries[i].address) return false;
            }
            return true;
        };
        bool all = sorted(t.arm9) && sorted(t.arm7);
        u64 entries = static_cast<u64>(t.arm9.count) + t.arm7.count;
        for (const DispatchTable& o : t.overlays) {
            all = all && sorted(o);
            entries += o.count;
        }
        check(std::format("generated dispatch tables are sorted and complete ({} functions)", entries), all && entries > 0);
        // A generated routine runs natively: 0x02000900 fills r2 bytes at r1 with the word in r0 (MI_CpuFill32-like: ADD, CMP, STMLT, BLT, BX LR).
        bool ran = false, correct = false;
        try {
            arena_reserve(Cpu::arm9);
            arena_commit_defaults(Cpu::arm9);
            if (const GuestFn fn = dispatch_lookup(t.arm9, 0x02000900)) {
                Context c;
                context_init(c, 9);
                c.r[0] = 0xDEADBEEF;
                c.r[1] = 0x02001000;
                c.r[2] = 16;
                c.r[14] = 0x02000004;
                const u32 returned = fn(c);
                u32 words[5];
                std::memcpy(words, arena_ptr(Cpu::arm9, 0x02001000), sizeof words);
                ran = true;
                correct = returned == 0x02000004 && words[0] == 0xDEADBEEF && words[3] == 0xDEADBEEF && words[4] == 0 && c.r[1] == 0x02001010;
            }
            arena_release(Cpu::arm9);
        } catch (const Failure&) {
        }
        check("generated code runs natively: the word-fill routine at 0x02000900 fills four words, advances r1 and returns to LR", ran && correct);
        tables_install(nullptr);
    }
#endif
    result.end_array();
    result.field("ok", failures == 0).field("failures", failures);
    std::println(stderr, "selftest: {}", failures ? std::format("{} failed", failures) : std::string("all passed"));
    return failures ? 1 : 0;
}

struct InspectOptions {
    std::string cpu, address;
    std::string mode;
    int count = 8, overlay = -1;
};

struct RecompileArgs {
    RecompileOptions options;
};
CpuOptions g_cpu_options;
RunOptions g_run_options;
GxOptions g_gx_options;
ReplayOptions g_replay_options;
CompareOptions g_compare_options;
FrameOptions g_frame_options;
bool g_boot_plan = false;
bool g_touch_sweep = false;
SoundOptions g_sound_options;
AudioOptions g_audio_options;

int command_inspect(const InstallPaths& paths, const InspectOptions& o, JsonWriter& result) {
    const Cpu cpu = o.cpu == "arm7" ? Cpu::arm7 : Cpu::arm9;
    const u32 address = option_number<u32>("inspect's address", o.address.starts_with("0x") ? o.address : "0x" + o.address, 0, ~0u);
    result.field("cpu", cpu_name(cpu)).field("address", std::format("0x{:08x}", address)).field("region", memory_region(cpu, address));
    if (memory_region(cpu, address) == "I/O" || memory_region(cpu, address) == "wireless") {
        result.field("register", io_register_label(cpu, address)).field("ok", true);
        return 0;
    }
    const ImageSet set = load_images(paths.local);
    std::vector<int> holders;
    for (size_t i = 0; i < set.images.size(); ++i) {
        const Image& image = set.images[i];
        if (image.cpu != cpu || !image.contains(address)) continue;
        if (o.overlay >= 0 && image.overlay >= 0 && image.overlay != o.overlay) continue;
        holders.push_back(static_cast<int>(i));
    }
    result.key("images").begin_array();
    for (const int h : holders) {
        const Image& image = set.images[h];
        result.begin_object().field("image", image.label()).field("offset", address - image.base);
        const Mode mode = o.mode == "thumb" ? Mode::thumb : o.mode == "arm" ? Mode::arm : (address & 1) ? Mode::thumb : Mode::arm;
        const Disassembler d(image.isa(), mode);
        result.field("mode", mode_name(mode));
        result.key("instructions").begin_array();
        u32 at = address & ~(mode == Mode::arm ? 3u : 1u);
        std::string text;
        for (int k = 0; k < o.count && image.contains(at); ++k) {
            const auto bytes = std::span(image.bytes).subspan(at - image.base);
            const size_t size = d.disassemble(bytes, at, text);
            const size_t shown = size ? size : (mode == Mode::arm ? 4 : 2);
            result.value(std::format("{:08x}  {:<9} {}", at, hex(bytes.first(std::min(shown, bytes.size()))), size ? text : std::string("(undecodable)")));
            at += static_cast<u32>(shown);
        }
        result.end_array().end_object();
    }
    result.end_array();
    result.field("ok", !holders.empty());
    if (holders.empty()) std::println(stderr, "no {} image holds 0x{:08x}", cpu_name(cpu), address);
    return holders.empty() ? 1 : 0;
}

// Reads the words after the command into the options above; a UsageError says what is wrong with them.
void parse_arguments(const std::string& command, const std::vector<std::string>& words, InstallPaths& paths, InspectOptions& inspect, RecompileArgs& recompile) {
    std::vector<std::string> positional;
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& arg = words[i];
        if (!arg.starts_with("--")) {
            positional.emplace_back(arg);
            continue;
        }
        if (arg == "--smoke") {
            g_cpu_options.smoke = true;
            continue;
        }
        if (arg == "--unicorn") {
            g_cpu_options.unicorn = true;
            continue;
        }
        if (arg == "--unicorn-functions") {
            g_cpu_options.unicorn_functions = true;
            continue;
        }
        if (arg == "--survey") {
            g_run_options.survey = true;
            continue;
        }
        if (arg == "--plan") {
            g_boot_plan = true;
            continue;
        }
        if (arg == "--mic") {
            g_audio_options.mic = true;
            continue;
        }
        if (arg == "--melonds-rules") {
            g_sound_options.melonds_rules = true;
            continue;
        }
        if (arg == "--sweep") {
            g_touch_sweep = true;
            continue;
        }
        if (arg == "--state-hashes") {
            g_run_options.state_hashes = true;
            continue;
        }
        if (arg == "--render") {
            g_run_options.render = true;
            continue;
        }
        if (arg == "--reference") {
            g_run_options.reference = true;
            continue;
        }
        if (arg == "--vram-hashes") {
            if (i + 1 >= words.size()) fail_usage("--vram-hashes needs a value");
            g_run_options.vram_hashes = words[++i];
            continue;
        }
        if (arg == "--no-render") {
            g_run_options.no_render = true;
            continue;
        }
        if (arg == "--reference-frames") {
            g_compare_options.reference_frames = true;
            continue;
        }
        if (arg == "--polygons") {
            g_frame_options.polygons = true;
            continue;
        }
        if (arg == "--lines") {
            g_frame_options.lines = true;
            continue;
        }
        if (arg == "--eager-capture") {
            g_run_options.eager_capture = true;
            continue;
        }
        if (arg == "--check-video") {
            g_run_options.check_video = true;
            continue;
        }
        if (arg == "--vk-validation") {
            g_run_options.vk_validation = true;
            g_gx_options.vk_validation = true;
            g_replay_options.vk_validation = true;
            continue;
        }
        if (arg == "--geometry") {
            g_gx_options.geometry = true;
            continue;
        }
        if (arg == "--bench-dirty") {
            g_gx_options.bench_dirty = true;
            continue;
        }
        if (arg == "--check") {
            g_gx_options.check = g_sound_options.check = true;
            continue;
        }
        if (arg == "--profile") {
            g_run_options.profile = true;
            continue;
        }
        if (i + 1 >= words.size()) fail_usage("{} needs a value", arg);
        const std::string value = words[++i];
        // The numbers in full or not at all (common/option_value.h); names from their list.
        auto number = [&]<class T>(T lo, T hi) { return option_number<T>(arg, value, lo, hi); };
        auto one_of = [&](std::initializer_list<std::string_view> names) {
            std::string list;
            for (const std::string_view name : names) {
                if (value == name) return value;
                list += std::format("{}{}", list.empty() ? "" : ", ", name);
            }
            fail_usage("{} is one of {}, not '{}'", arg, list, value);
        };
        if (arg == "--rom") paths.rom = utf8_path(value);
        else if (arg == "--game") paths.game = utf8_path(value);
        else if (arg == "--mode") inspect.mode = one_of({"arm", "thumb"});
        else if (arg == "--count") inspect.count = number(1, 1 << 20);
        else if (arg == "--overlay") inspect.overlay = number(0, layout::kOverlayCount - 1);
        else if (arg == "--stage") recompile.options.stage = one_of({"analysis", "generate", "tests", "all"});
        else if (arg == "--rtc") g_run_options.rtc = value;
        else if (arg == "--save") g_run_options.save = value;
        else if (arg == "--scale") g_run_options.render_scale = number(1u, 4u);
        else if (arg == "--touch-trace") g_run_options.touch_trace = value;
        else if (arg == "--audio-wav") g_run_options.audio_wav = value;
        else if (arg == "--mic-wav") g_run_options.mic_wav = value;
        else if (arg == "--sound-log") g_run_options.sound_log = value;
        else if (arg == "--touch-trace-frames") g_run_options.touch_trace_frames = value;
        else if (arg == "--snapshot") g_run_options.snapshot = value;
        else if (arg == "--screenshots") g_run_options.screenshots = value;
        else if (arg == "--screenshot-dir") g_run_options.screenshot_dir = value;
        else if (arg == "--capture") g_run_options.capture = value;
        else if (arg == "--frame-hashes") g_run_options.frame_hashes = value;
        else if (arg == "--ram-dump") g_run_options.ram_dump = value;
        else if (arg == "--script") g_run_options.script = g_compare_options.script = value;
        else if (arg == "--refs") g_compare_options.refs = value;
        else if (arg == "--pixel") g_frame_options.pixel = value;
        else if (arg == "--ours") g_compare_options.ours = value;
        else if (arg == "--scene") g_compare_options.scenes = value;
        else if (arg == "--tolerance") g_compare_options.tolerance = number(0, 255);
        else if (arg == "--rect") g_compare_options.rect = value;
        else if (arg == "--sheet") g_compare_options.sheet = value;
        else if (arg == "--frames" && command == "compare") g_compare_options.frames = value;
        else if (arg == "--cols") g_compare_options.cols = number(1, 1000);
        else if (arg == "--out") g_compare_options.out = g_audio_options.out = value;
        else if (arg == "--snapshot-dir") g_gx_options.snapshots.push_back(value);
        else if (arg == "--renderer") g_replay_options.renderer = one_of({"gpu", "reference"});
        else if (arg == "--screen") g_replay_options.screen = one_of({"both", "top", "bottom", "a", "b"});
        else if (arg == "--layer") g_replay_options.layer = one_of({"all", "bg0", "bg1", "bg2", "bg3", "obj", "backdrop"});
        else if (arg == "--frames") g_run_options.frames = g_gx_options.frames = g_sound_options.frames = number(u64{0}, u64{100'000'000});   // as far as an input script counts
        else if (arg == "--watchdog-ms") g_run_options.watchdog_ms = number(0u, ~0u);
        else if (arg == "--make-clip") g_audio_options.make_clip = value;
        else if (arg == "--kind") g_audio_options.kind = one_of({"a", "b", "c", "tone", "noise", "blow"});
        else if (arg == "--seconds") g_audio_options.seconds = number(0.0, 10000.0);
        else if (arg == "--hz") g_audio_options.hz = number(0.0, 8000.0);   // half the clips' rate
        else if (arg == "--level") g_audio_options.level = number(0.0, 1.0);
        else if (arg == "--analyse") g_audio_options.analyse = value;
        else if (arg == "--log") g_sound_options.log = value;
        else if (arg == "--scenario") g_sound_options.scenario_steps = number(1u, ~0u);
        else if (arg == "--seed") g_sound_options.seed = number(u64{0}, ~u64{0});
        else if (arg == "--theirs") g_sound_options.theirs = value;
        else if (arg == "--their-writes") g_sound_options.their_writes = value;
        else if (arg == "--only") g_cpu_options.only = value;
        else if (arg == "--cases") g_cpu_options.cases = number(1u, ~0u);
        else if (arg == "--functions") g_cpu_options.functions = number(1u, ~0u);
        else if (arg == "--shard-window") recompile.options.shard_window = number(1u, ~0u);
        else fail_usage("unknown option {}", arg);
    }
    if (command == "inspect") {
        if (positional.size() != 2 || (positional[0] != "arm9" && positional[0] != "arm7")) fail_usage("inspect needs <arm9|arm7> <address-hex>");
        inspect.cpu = positional[0];
        inspect.address = positional[1];
    } else if (command == "frame") {
        if (positional.size() != 1) fail_usage("frame needs a capture directory");
        g_frame_options.directory = positional[0];
    } else if (command == "compare") {
        g_compare_options.images = positional;
        const CompareOptions& o = g_compare_options;
        if (!o.images.empty() && o.images.size() != 2) fail_usage("compare takes two images");
        if (!o.sheet.empty() && (o.frames.empty() || o.out.empty())) fail_usage("compare --sheet needs --frames and --out");
        if (o.images.empty() && o.sheet.empty() && !o.reference_frames && o.ours.empty()) fail_usage("compare needs two images, --refs with --ours, --reference-frames or --sheet");
    } else if (command == "replay") {
        if (positional.size() != 1) fail_usage("replay needs a snapshot directory");
        g_replay_options.directory = positional[0];
    } else if (!positional.empty()) {
        fail_usage("unexpected argument {}", positional[0]);
    }
    if (command == "gx" && !g_gx_options.check && !g_gx_options.geometry && !g_gx_options.bench_dirty) fail_usage("gx needs --check, --geometry or --bench-dirty");
    if (command == "sound" && !g_sound_options.check && !g_sound_options.scenario_steps) fail_usage("sound needs --check or --scenario n");
    if (command == "touch" && !g_touch_sweep) fail_usage("touch needs --sweep");
    if (command == "boot" && !g_boot_plan) fail_usage("boot needs --plan");
    if (command == "cpu" && !g_cpu_options.smoke && !g_cpu_options.unicorn && !g_cpu_options.unicorn_functions) fail_usage("cpu needs --smoke, --unicorn or --unicorn-functions");
}

// Command lines with a mistake in them are usage errors: none may run as something else.
void usage_selftests(const CheckFn& check) {
    InstallPaths paths;
    InspectOptions inspect;
    RecompileArgs recompile;
    auto refused = [&](const std::string& line) {
        g_cpu_options = {}, g_run_options = {}, g_gx_options = {}, g_replay_options = {}, g_compare_options = {}, g_frame_options = {}, g_sound_options = {}, g_audio_options = {};
        g_boot_plan = g_touch_sweep = false;
        std::istringstream text(line);
        std::vector<std::string> words;
        for (std::string w; text >> w;) words.push_back(w);
        const std::string command = words.front();
        words.erase(words.begin());
        try {
            parse_arguments(command, words, paths, inspect, recompile);
        } catch (const UsageError&) {
            return true;
        }
        return false;
    };
    for (const char* line : {"inspect arm9 2000000 --overlay foo", "inspect arm9 2000000 --overlay 30", "inspect arm9 2000000 --overlay -1", "inspect arm9 2000000 --mode Thumb", "inspect arm9 2000000 --count abc",
                             "inspect arm9 2000000 --count 0", "inspect arm8 2000000", "run --frames 5x", "run --frames", "run --frames -1", "run --frames 1.5", "run --scale 2x", "run --scale 5", "run --watchdog-ms 1s",
                             "run --watchdog-ms 4294967296", "run extra", "run --unknown 1", "compare a.png b.png --tolerance 3O", "compare a.png b.png --tolerance 256", "compare a.png", "compare", "compare --sheet dir --frames 1",
                             "audio --make-clip a.wav --seconds x", "audio --make-clip a.wav --hz 440Hz", "audio --make-clip a.wav --level nan", "audio --make-clip a.wav --kind d", "sound --check --seed 0x", "sound", "sound --scenario 0",
                             "recompile --stage some", "recompile --shard-window 0", "cpu --smoke --cases 1k", "replay dir --layer bg4", "replay dir --renderer cpu", "replay dir --screen left", "replay", "frame", "gx", "touch", "boot", "cpu"})
        check(std::format("usage: '{}' is refused", line), refused(line));
    check("usage: numbers are decimal or hexadecimal", !refused("run --frames 0x10") && g_run_options.frames == 16 && !refused("run --frames 010") && g_run_options.frames == 10 && !refused("inspect arm9 2000000 --overlay 29") && inspect.overlay == 29);
    check("usage: audio --out names the file the audio command writes", !refused("audio --frames 1 --out mine.wav") && g_audio_options.out == "mine.wav");
    bool list = false;
    try {
        parse_frame_list("1-5x", "--screenshots");
    } catch (const UsageError&) {
        list = true;
    }
    check("usage: a bad frame list is a usage error", list);
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** wargv) {
    std::vector<std::string> storage;
    for (int i = 0; i < argc; ++i) storage.push_back(display(fs::path(wargv[i])));
    std::vector<char*> pointers;
    for (auto& s : storage) pointers.push_back(s.data());
    char** argv = pointers.data();
#else
int main(int argc, char** argv) {
#endif
    if (argc < 2 || std::string_view(argv[1]) == "help" || std::string_view(argv[1]) == "--help") {
        std::print("{}", kUsage);
        return argc < 2 ? 2 : 0;
    }
    const std::string command = argv[1];
    InstallPaths paths{fs::path(std::string(kGameFolder)), {}, "data/local", "knowledge"};
    InspectOptions inspect;
    RecompileArgs recompile;
    try {
        parse_arguments(command, std::vector<std::string>(argv + 2, argv + argc), paths, inspect, recompile);
    } catch (const Failure& f) {
        std::print(stderr, "{}\nnintendogs-tool --help lists the commands and their options.\n", f.what());
        return 2;
    }

    JsonWriter result;
    result.begin_object().field("command", command);
    int code = 0;
    try {
        if (command == "selftest") code = command_selftest(result);
        else if (command == "verify") code = command_verify(paths, result);
        else if (command == "extract") code = command_extract(paths, result);
        else if (command == "census") code = command_census(paths, result);
        else if (command == "inspect") code = command_inspect(paths, inspect, result);
        else if (command == "recompile") code = command_recompile(paths, recompile.options, result);
        else if (command == "run") {
#ifdef NDOGS_HAVE_GUEST
            tables_install(&guest_tables());
            code = command_run(paths, g_run_options, result);
#else
            fail("this nintendogs-tool was built without the translated game: run recompile --stage all, then build again");
#endif
        }
        else if (command == "gx") {
            std::function<int(u64, bool, JsonWriter&)> live;
#ifdef NDOGS_HAVE_GUEST
            live = [&](u64 frames, bool validation, JsonWriter& out) {
                tables_install(&guest_tables());
                RunOptions o;
                o.frames = frames;
                o.check_video = true;
                o.vk_validation = validation;
                return command_run(paths, o, out);
            };
#endif
            code = command_gx(paths, g_gx_options, live, result);
        }
        else if (command == "replay") code = command_replay(paths, g_replay_options, result);
        else if (command == "compare") code = command_compare(paths, g_compare_options, result);
        else if (command == "frame") code = command_frame(paths, g_frame_options, result);
        else if (command == "sound") code = command_sound(paths, g_sound_options, result);
        else if (command == "audio") {
#ifdef NDOGS_HAVE_GUEST
            tables_install(&guest_tables());
#endif
            g_audio_options.seed = g_sound_options.seed;
            code = command_audio(paths, g_audio_options, g_run_options, result);
        }
        else if (command == "touch") {
#ifdef NDOGS_HAVE_GUEST
            tables_install(&guest_tables());
            code = command_touch_sweep(paths, result);
#else
            fail("this nintendogs-tool was built without the translated game: run recompile --stage all, then build again");
#endif
        }
        else if (command == "boot") code = command_boot_plan(paths, result);
        else if (command == "cpu") {
#ifdef NDOGS_HAVE_GUEST_TESTS
            g_cpu_options.tests = &guest_test_tables();
#endif
#ifdef NDOGS_HAVE_GUEST
            g_cpu_options.game = &guest_tables();
#endif
            code = command_cpu(paths, g_cpu_options, result);
        }
        else {
            std::print(stderr, "unknown command {}\n{}", command, kUsage);
            return 2;
        }
    } catch (const Failure& f) {
        result = JsonWriter();  // the partial result may be mid-object
        result.begin_object().field("command", command).field("ok", false).field("error", f.what());
        std::println(stderr, "error: {}", f.what());
        code = dynamic_cast<const UsageError*>(&f) ? 2 : 1;
    } catch (const std::exception& e) {
        result = JsonWriter();
        result.begin_object().field("command", command).field("ok", false).field("error", std::string("internal error: ") + e.what());
        std::println(stderr, "internal error: {}", e.what());
        code = 3;
    }
    result.end_object();
    std::print("{}", result.text());
    try {
        write_text(paths.local / "reports" / (command + ".json"), result.text());
    } catch (const std::exception&) {
        // The report on stdout is authoritative; a missing copy is not an error.
    }
    return code;
}
