// nintendogs-tool cpu --smoke: the SDK's copy and fill routines (knowledge/hints/sdk_functions.tsv), translated, against the
// host's own memcpy and memset on random sizes and alignments. A routine must write exactly the bytes it is given: the bytes
// around the destination are checked too.

#include <chrono>
#include <cstring>
#include <map>

#include "cpu/arena.h"
#include "cpu/cpu_cases.h"
#include "cpu/cpu_checks.h"
#include "cpu/cpu_guard.h"
#include "cpu/dispatch.h"
#include "cpu/runtime.h"

namespace ndogs {

namespace {

enum class Routine_kind { fill32, copy32, copy16, copy8, fill8 };

struct Routine {
    u32 address;
    const char* name;
    Routine_kind kind;
};

constexpr Routine kRoutines[] = {
    {0x0206CBF8, "word fill (value, destination, bytes)", Routine_kind::fill32},
    {0x02000900, "word fill, the copy in the static start-up code", Routine_kind::fill32},
    {0x0206CC0C, "word copy (source, destination, bytes)", Routine_kind::copy32},
    {0x0206CBDC, "halfword copy (source, destination, bytes)", Routine_kind::copy16},
    {0x0206CDC0, "byte copy through halfword accesses (source, destination, bytes)", Routine_kind::copy8},
    {0x0206CD2C, "byte fill through halfword accesses (destination, value, bytes)", Routine_kind::fill8},
};

constexpr u32 kBase = kWindowBase;  // guest addresses of the two buffers
constexpr u32 kSourceAt = kBase + 0x0200, kDestinationAt = kBase + 0x2400;
constexpr u32 kGuard = 64;

}  // namespace

bool run_smoke_checks(const ImageSet&, const GuestTables* game, const CheckFilter& filter, JsonWriter& result) {
    const auto start = std::chrono::steady_clock::now();
    if (!game) {
        result.key("smoke").begin_object().field("ok", false).field("error", "the game's generated code is not built: run recompile --stage all and rebuild").end_object();
        return false;
    }
    tables_install(game);
    arena_reserve(Cpu::arm9);
    arena_commit(Cpu::arm9, kBase, 0x6000);
    u8* const memory = arena_ptr(Cpu::arm9, kBase);
    const u32 cases_each = filter.cases ? filter.cases : 3000;
    u64 total = 0, bad = 0;
    result.key("smoke").begin_object();
    result.key("routines").begin_array();
    for (const Routine& routine : kRoutines) {
        if (!filter.selects(std::format("0x{:08x} {}", routine.address, routine.name))) continue;
        const GuestFn fn = dispatch_find(Cpu::arm9, routine.address);
        u64 cases = 0, mismatches = 0;
        std::string first;
        Rng rng;
        rng.state = 0x9E3779B97F4A7C15ull ^ (u64{routine.address} << 16);
        for (u32 n = 0; fn && n < cases_each; ++n) {
            watchdog_tick();
            check_progress_set(std::format("smoke 0x{:08x} case {}", routine.address, n));
            // Sizes: mostly short, sometimes long; alignments the routine accepts (copy8 and fill8 take any).
            const u32 pick = rng.below(100);
            u32 size = pick < 15 ? rng.below(8) : pick < 80 ? rng.below(100) : pick < 97 ? rng.below(700) : rng.below(4096);
            u32 align = 0, source_offset = 0, destination_offset = 0;
            switch (routine.kind) {
                case Routine_kind::fill32: case Routine_kind::copy32: size &= ~3u; align = 4; break;
                case Routine_kind::copy16: size &= ~1u; align = 2; break;
                case Routine_kind::copy8: case Routine_kind::fill8: align = 1; break;
            }
            source_offset = align == 1 ? rng.below(5) : (rng.below(4) * align) & 3u & ~(align - 1);
            destination_offset = align == 1 ? rng.below(5) : (rng.below(4) * align) & 3u & ~(align - 1);
            const u32 source = kSourceAt + source_offset, destination = kDestinationAt + destination_offset;
            // Fill both buffers with noise, remember the destination as the host would leave it.
            std::vector<u8> source_bytes(0x2000), before(0x2000 + 2 * kGuard), expected;
            for (u8& b : source_bytes) b = static_cast<u8>(rng.word());
            std::memcpy(memory + (kSourceAt - kBase), source_bytes.data(), source_bytes.size());
            for (u32 i = 0; i < before.size(); ++i) before[i] = static_cast<u8>(rng.word());
            std::memcpy(memory + (kDestinationAt - kBase) - kGuard, before.data(), before.size());
            expected = before;
            u8* const e = expected.data() + kGuard + destination_offset;
            Context c;
            context_init(c, 9);
            c.r[14] = 0x0B000000;
            u32 value = 0;
            switch (routine.kind) {
                case Routine_kind::fill32:
                    value = rng.chance(30) ? 0x01010101u * (rng.word() & 0xFF) : random_word(rng);
                    c.r[0] = value, c.r[1] = destination, c.r[2] = size;
                    for (u32 k = 0; k < size; k += 4) std::memcpy(e + k, &value, 4);
                    break;
                case Routine_kind::fill8:
                    value = rng.word() & 0xFF;
                    c.r[0] = destination, c.r[1] = value, c.r[2] = size;
                    std::memset(e, static_cast<int>(value), size);
                    break;
                default:
                    c.r[0] = source, c.r[1] = destination, c.r[2] = size;
                    std::memcpy(e, source_bytes.data() + source_offset, size);
                    break;
            }
            const GuardOutcome out = guarded_call(fn, c);
            ++cases;
            std::string why;
            if (out.kind != GuardOutcome::Kind::returned) why = "the routine faulted or stopped";
            else if (out.returned != 0x0B000000) why = std::format("returned to 0x{:08x} instead of LR", out.returned);
            else if (std::memcmp(memory + (kDestinationAt - kBase) - kGuard, expected.data(), expected.size()) != 0) {
                u32 at = 0;
                while (memory[(kDestinationAt - kBase) - kGuard + at] == expected[at]) ++at;
                why = std::format("byte {} of the destination (offset {} from the aligned start): host 0x{:02x} translated 0x{:02x}", static_cast<s32>(at) - static_cast<s32>(kGuard + destination_offset), destination_offset, expected[at],
                                  memory[(kDestinationAt - kBase) - kGuard + at]);
            } else if (std::memcmp(memory + (kSourceAt - kBase), source_bytes.data(), source_bytes.size()) != 0 && routine.kind != Routine_kind::fill32 && routine.kind != Routine_kind::fill8) {
                why = "the source changed";
            }
            if (!why.empty()) {
                ++mismatches;
                if (first.empty()) first = std::format("size {} source offset {} destination offset {}: {}", size, source_offset, destination_offset, why);
            }
        }
        total += cases;
        bad += mismatches + (fn ? 0 : 1);
        result.begin_object().field("address", std::format("0x{:08x}", routine.address)).field("routine", routine.name).field("found_in_the_generated_code", fn != nullptr).field("cases", cases).field("mismatches", mismatches);
        if (!first.empty()) result.field("first_mismatch", first);
        result.end_object();
    }
    result.end_array();
    result.field("cases", total).field("mismatches", bad);
    result.field("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    const bool ok = bad == 0 && total > 0;
    result.field("ok", ok);
    result.end_object();
    return ok;
}

}  // namespace ndogs
