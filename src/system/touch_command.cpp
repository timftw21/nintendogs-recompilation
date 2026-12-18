#include "system/touch_command.h"

#include <chrono>
#include <cstring>
#include <format>
#include <print>

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/runtime.h"
#include "system/boot.h"
#include "system/devices.h"
#include "system/hints.h"
#include "system/machine.h"
#include "system/save_file.h"

namespace ndogs {

namespace {

// The SDK's touch panel library in the ARM9 static image: the addresses are rows of knowledge/hints/sdk_functions.tsv (kinds tp_*), each with its disassembly evidence; read at run time.
u32 kGetCalibratedPoint = 0;   // TP_GetCalibratedPoint(TPData* disp, const TPData* raw)
u32 kTpState = 0;              // the library's globals: +4 latest raw x, y, touch, validity (halfwords); +0x30 the calibration is set (halfword)
u32 kTpCalibration = 0;        // the derived calibration (x0 and the reciprocal dot sizes): state + 0x18
constexpr u32 kScratch = 0x02300000;   // main RAM the sweep borrows (saved and put back around each call)

void load_addresses(const InstallPaths& paths) {
    const Tsv t = read_tsv(paths.knowledge / "hints" / "sdk_functions.tsv");
    const int kind = t.column("kind"), address = t.column("address");
    if (kind < 0 || address < 0) fail("sdk_functions.tsv needs kind and address columns");
    kGetCalibratedPoint = kTpState = 0;
    for (const auto& row : t.rows) {
        if (row.size() <= static_cast<size_t>(std::max(kind, address))) fail("sdk_functions.tsv: incomplete row");
        if (row[kind] == "tp_get_calibrated_point") kGetCalibratedPoint = static_cast<u32>(parse_number(row[address]));
        if (row[kind] == "tp_state") kTpState = static_cast<u32>(parse_number(row[address]));
    }
    if (!kGetCalibratedPoint || !kTpState) fail("touch --sweep: knowledge/hints/sdk_functions.tsv has no tp_get_calibrated_point and tp_state rows");
    kTpCalibration = kTpState + 0x18;
}

template <class T>
T& guest_at(u32 address) {
    return *reinterpret_cast<T*>(arena_ptr(Cpu::arm9, address));
}

struct Point {
    u16 x = 0, y = 0, touch = 0, validity = 0;
};

// TP_GetCalibratedPoint on the ARM9's context, with the raw point in guest memory and the result read back.
Point calibrate(const Point& raw) {
    const GuestFn fn = dispatch_find(Cpu::arm9, kGetCalibratedPoint);
    if (!fn) fail("touch --sweep: the ARM9 has no translated function at 0x{:08x}", kGetCalibratedPoint);
    constexpr u32 kWindow = 0x200;   // 0x00 the raw point, 0x10 the result, the stack below 0x200
    u8 saved[kWindow];
    std::memcpy(saved, &guest_at<u8>(kScratch), sizeof saved);   // the scratch bytes are the game's RAM: put back as they were
    guest_at<Point>(kScratch) = raw;                // the raw point
    guest_at<Point>(kScratch + 16) = Point{0xDEAD, 0xBEEF, 0, 0};   // the result, poisoned
    Context c;
    context_init(c, 9);
    c.r[13] = kScratch + kWindow;
    c.r[0] = kScratch + 16;
    c.r[1] = kScratch;
    c.r[14] = 0x0B000000;
    const u32 back = fn(c);
    if (back != 0x0B000000) fail("touch --sweep: TP_GetCalibratedPoint returned to 0x{:08x}, not to its caller", back);
    const Point result = guest_at<Point>(kScratch + 16);
    std::memcpy(&guest_at<u8>(kScratch), saved, sizeof saved);
    return result;
}

}  // namespace

int command_touch_sweep(const InstallPaths& paths, JsonWriter& result) {
    const auto start = std::chrono::steady_clock::now();
    load_addresses(paths);
    MachineOptions mo;
    mo.max_frames = 200;
    mo.video_gpu = false;   // nothing is drawn before the game sets its calibration
    mo.rtc_start_seconds = 0;
    mo.save_image.assign(kSaveBytes, 0xFF);
    mo.report_dir = paths.local / "reports";
    mo.watch_file = paths.knowledge / "hints" / "watch.tsv";
    mo.snapshot_dir = paths.local / "snapshots";
    mo.screenshot_dir = paths.local / "screenshots";
    mo.host_memory_limit = 1ull << 30;
    BootData data;
    std::unique_ptr<Machine> machine = boot_machine(paths, mo, data);
    Machine& m = *machine;
    std::println(stderr, "touch: booted; running until the game has set its touch panel calibration");
    // The game sets the calibration during its start-up: run frames until it has (at most 600).
    bool configured = false;
    u64 frames_to_configure = 0;
    for (u32 round = 0; round < 6 && !configured; ++round) {
        m.options.max_frames = m.frames + 100;
        m.stop_requested = false;
        const Machine::Exit why = m.run();
        if (why != Machine::Exit::FramesDone) fail("touch --sweep: the machine stopped before the game configured the touch panel");
        configured = guest_at<u16>(kTpState + 0x30) != 0;
        frames_to_configure = m.frames;
    }
    result.key("sweep").begin_object();
    result.field("function", std::format("arm9 0x{:08x} (TP_GetCalibratedPoint)", kGetCalibratedPoint));
    result.field("calibration_configured_by_frame", frames_to_configure);
    if (!configured) {
        result.field("error", "the game did not configure its touch panel calibration (the halfword at 0x0214CCF4 is still zero)").field("ok", false).end_object().field("ok", false);
        return 1;
    }
    result.key("game_calibration").begin_object();
    for (u32 i = 0; i < 6; ++i) result.field(std::format("word_{}", i), std::format("0x{:08x}", guest_at<u32>(kTpCalibration + i * 4)));
    result.end_object();

    // 1. Every pixel through the controller's SPI and the game's conversion, at four positions inside the pixel.
    u64 checked = 0, bad = 0;
    std::string first_bad;
    const float offsets[] = {0.0f, 0.25f, 0.5f, 0.9999f};
    for (u32 y = 0; y < 192; ++y)
        for (u32 x = 0; x < 256; ++x)
            for (float ox : offsets) {
                const float oy = offsets[(x + y) & 3];
                touch_set_position(m, true, static_cast<float>(x) + ox, static_cast<float>(y) + oy);
                Point raw;
                raw.x = touch_convert_channel(m, 5);   // X position
                raw.y = touch_convert_channel(m, 1);   // Y position
                raw.touch = 1;
                raw.validity = 0;
                const Point out = calibrate(raw);
                ++checked;
                if (out.x != x || out.y != y) {
                    ++bad;
                    if (first_bad.empty()) first_bad = std::format("stylus at ({}+{}, {}+{}): readings {} and {}, the game's TP_GetCalibratedPoint gave ({}, {})", x, ox, y, oy, raw.x, raw.y, out.x, out.y);
                }
            }
    touch_set_position(m, false, 0, 0);
    result.field("pixels", 256 * 192).field("positions_checked", checked).field("mismatches", bad);
    if (bad) result.field("first_mismatch", first_bad);

    // The controls: the sweep's check can fail. A reading one pixel's worth (16 counts) further gives the next pixel, and a reading that is not a touch's (validity bits) is not changed by the conversion of the position.
    u32 control_ok = 0;
    for (u32 x = 0; x < 255; x += 17) {
        Point raw;
        raw.x = static_cast<u16>(16 * (x + 1) + 3), raw.y = 16 * 50 + 3, raw.touch = 1;
        const Point out = calibrate(raw);
        control_ok += out.x == x + 1 && out.y == 50;
    }
    result.field("controls", static_cast<u64>(control_ok)).field("controls_expected", 15);
    const bool ok = bad == 0 && control_ok == 15;
    result.field("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    result.field("ok", ok).end_object().field("ok", ok);
    std::println(stderr, "touch --sweep: {} positions on {} pixels, {} mismatches", checked, 256 * 192, bad);
    return ok ? 0 : 1;
}

}  // namespace ndogs
