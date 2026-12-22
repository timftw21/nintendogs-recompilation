// nintendogs-tool cpu --unicorn-functions: whole game functions whose bodies need no SWI, CP15 or call outside the set
// (insn_tests.h: FunctionTest), run on random arguments by the translated code and by Unicorn executing the original code from
// the same memory. Registers of every mode, the flags, the returned address, the scratch window, every store into the
// images and every I/O access are compared.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <set>

#include "cpu/arena.h"
#include "cpu/cpu_cases.h"
#include "cpu/cpu_checks.h"
#include "cpu/cpu_exceptions.h"
#include "cpu/cpu_guard.h"
#include "cpu/dispatch.h"
#include "cpu/layout.h"
#include "cpu/runtime.h"
#include "cpu/unicorn_oracle.h"

namespace ndogs {

namespace {

constexpr u32 kFnWindowBase = 0x0A000000, kFnWindowSize = 0x10000;
constexpr u32 kLowMemory = 0x10000;
constexpr u32 kSharedPage = 0x027FF000;
constexpr u32 kSentinel = 0x0B000000;
constexpr u64 kInstructionLimit = 300000;
constexpr u32 kDefaultCases = 40;
// What a full run must reach. The inputs are deterministic, so these numbers move only with the emitter, the function map or this harness: a harness that no longer maps what
// the functions read would skip nearly every case and still find no mismatch. Measured: 286 functions without a case, 143,730 cases.
constexpr u64 kMostNeverCompared = 350, kFewestCases = 130000;

struct Run {
    u32 base = 0, size = 0;
    std::vector<u8> pristine;
};

// One CPU's guest memory as the function checks use it: the committed runs (images, their bss, the plain regions), the same
// bytes in the oracle, and the overlay region's content for the ARM9.
struct World {
    Cpu cpu = Cpu::arm9;
    u32 id = 9;
    std::unique_ptr<Oracle> oracle;
    std::vector<Run> runs;
    int overlay = -2;  // the overlay currently in the shared region (-1: none yet)

    Run* run_at(u32 address) {
        for (Run& r : runs)
            if (address >= r.base && address - r.base < r.size) return &r;
        return nullptr;
    }
};

void commit_run(World& w, u32 base, u32 size) {
    // Merge into the page runs already there.
    if (!size) return;
    const u64 last = static_cast<u64>(base) + size;
    if (last > layout::kSpace) fail("CPU check range at 0x{:08x} exceeds guest memory", base);
    for (u64 at = base & ~0xFFFu; at < last; at += 0x1000) {
        const u32 page = static_cast<u32>(at);
        if (!w.run_at(page)) {
            Run r;
            r.base = page;
            r.size = 0x1000;
            r.pristine.assign(0x1000, 0);
            if (!w.runs.empty() && w.runs.back().base + w.runs.back().size == page) {
                w.runs.back().size += 0x1000;
                w.runs.back().pristine.resize(w.runs.back().size, 0);
            } else {
                w.runs.push_back(std::move(r));
            }
        }
    }
}

void load_image(World& w, const Image& image) {
    // Zero the span (bss and what a previous overlay left), then write the bytes, on all three sides.
    const u32 span = image.size + image.bss;
    std::vector<u8> bytes(span, 0);
    std::memcpy(bytes.data(), image.bytes.data(), image.size);
    for (u32 done = 0; done < span;) {
        Run* r = w.run_at(image.base + done);
        if (!r) fail("CPU check has no memory for {} at 0x{:08x}", image.name, image.base + done);
        const u32 n = std::min(span - done, r->size - (image.base + done - r->base));
        std::memcpy(r->pristine.data() + (image.base + done - r->base), bytes.data() + done, n);
        done += n;
    }
    w.oracle->write(image.base, bytes.data(), span);
    std::memcpy(arena_ptr(w.cpu, image.base), bytes.data(), span);
}

void build_world(World& w, const ImageSet& images, const fs::path& library) {
    w.id = w.cpu == Cpu::arm9 ? 9 : 7;
    w.oracle = std::make_unique<Oracle>(library, w.id);
    arena_reserve(w.cpu);
    std::vector<std::pair<u32, u32>> spans;
    for (const layout::Region& r : layout::kRegions)
        if (r.cpu == static_cast<int>(w.id)) spans.emplace_back(r.base, r.size);
    u32 overlay_span = 0;
    for (const Image& im : images.images) {
        if (im.cpu != w.cpu) continue;
        if (im.overlay >= 0) overlay_span = std::max(overlay_span, im.size + im.bss);
        else spans.emplace_back(im.base, im.size + im.bss);
    }
    if (w.cpu == Cpu::arm9) spans.emplace_back(images.overlay_base, overlay_span);
    // Zeroed memory at the bottom of the address space: a null object pointer plus a field offset reads zeros on both sides, so the
    // function goes on instead of ending the case.
    spans.emplace_back(0u, kLowMemory);
    // The last page of main RAM's mirror, where the SDK keeps what both CPUs share. Plain memory on both sides: the mirror itself is not modelled.
    spans.emplace_back(kSharedPage, 0x1000);
    spans.emplace_back(kSentinel, 0x1000);  // stores through LR must also be checked and reversed
    std::sort(spans.begin(), spans.end());
    for (const auto& [base, size] : spans) commit_run(w, base, size);
    for (const Run& r : w.runs) {
        arena_commit(w.cpu, r.base, r.size);
        std::memset(arena_ptr(w.cpu, r.base), 0, r.size);  // what an earlier check left in the address space is not part of this world
        w.oracle->map(r.base, r.size);
    }
    arena_commit(w.cpu, kFnWindowBase, kFnWindowSize);
    w.oracle->map(kFnWindowBase, kFnWindowSize);
    for (const Image& im : images.images)
        if (im.cpu == w.cpu && im.overlay < 0) load_image(w, im);
}

void select_overlay(World& w, const ImageSet& images, int overlay) {
    if (w.overlay == overlay) return;
    for (const Image& im : images.images)
        if (im.cpu == Cpu::arm9 && im.overlay == overlay) {
            // The whole shared span: what the previous overlay left must go.
            u32 span = 0;
            for (const Image& other : images.images)
                if (other.overlay >= 0) span = std::max(span, other.size + other.bss);
            Image blank = im;
            blank.bytes.assign(span, 0);
            blank.size = span;
            blank.bss = 0;
            load_image(w, blank);
            load_image(w, im);
            w.oracle->flush_translations();  // the reference must not run the previous overlay's code from its cache
            set_resident_overlay(static_cast<u32>(overlay));
            w.overlay = overlay;
            return;
        }
    fail("the CPU checks refer to missing ARM9 overlay {}", overlay);
}

// The I/O registers of both sides: made-up values, the same for the same access number, and a list of what was asked.
struct IoTrace : IoHandler {
    struct Access {
        u32 address, width, value;
        bool write;
        bool operator==(const Access&) const = default;
    };
    u64 seed = 0;
    std::vector<Access> accesses;

    void begin(u64 case_seed) {
        seed = case_seed;
        accesses.clear();
    }
    static u32 mask(u32 width) { return width >= 4 ? 0xFFFFFFFFu : (1u << (8 * width)) - 1; }
    u32 read(u32 address, u32 width) override {
        Rng rng;
        rng.state = (seed ^ (accesses.size() + 1) * 0xBF58476D1CE4E5B9ull) | 1;
        // Often all zeros or all ones: the loops that wait for a bit end.
        const u32 pick = rng.below(4), v = rng.word();
        const u32 value = (pick == 0 ? 0u : pick == 1 ? 0xFFFFFFFFu : pick == 2 ? v & 0x80008001u : v) & mask(width);
        accesses.push_back({address, width, value, false});
        return value;
    }
    void write(u32 address, u32 width, u32 value) override { accesses.push_back({address, width, value & mask(width), true}); }
};

std::string describe_access(const std::vector<IoTrace::Access>& all, size_t at) {
    if (at >= all.size()) return "none";
    const IoTrace::Access& a = all[at];
    return std::format("{} 0x{:08x} width {} value 0x{:x}", a.write ? "store" : "load", a.address, a.width, a.value);
}

struct Example {
    std::string kind;
    std::string input;
    std::vector<std::string> differences;
};

struct FunctionStats {
    std::string name;
    u64 cases = 0, mismatches = 0, skipped = 0;
    std::vector<Example> examples;
};

// A pointer into the window, now and then to an I/O register (the emitter tests for the I/O range wherever it cannot prove the address).
u32 pointer_like(Rng& rng) {
    if (rng.chance(5)) return layout::kIoBegin + (rng.word() & 0x1FFC);
    return kFnWindowBase + (rng.word() & (kFnWindowSize - 4) & ~3u);
}

u32 argument_word(Rng& rng) {
    const u32 pick = rng.below(100);
    if (pick < 40) return pointer_like(rng);
    if (pick < 55) return rng.word() & 0xFF;
    return random_word(rng);
}

}  // namespace

bool jump_index_wraps(u32 index) { return index >= 0x40000000u; }

bool function_checks_pass(const FunctionTotals& t) {
    return t.mismatches == 0 && t.functions_run > 0 && (!t.full || (t.never_compared <= kMostNeverCompared && t.cases >= kFewestCases));
}

bool run_function_checks(const ImageSet& images, const fs::path& library, const GuestTestTables& tests, const GuestTables* game, const CheckFilter& filter, JsonWriter& result) {
    const auto start = std::chrono::steady_clock::now();
    if (!game) {
        result.key("functions").begin_object().field("ok", false).field("error", "the game's generated code is not built: run recompile --stage all and rebuild").end_object();
        return false;
    }
    tables_install(game);
    IoTrace reference_io, translated_io;
    io_set_handler(&translated_io);
    struct HandlerReset {
        ~HandlerReset() { io_set_handler(nullptr); }
    } handler_reset;
    World worlds[2];
    worlds[0].cpu = Cpu::arm9;
    worlds[1].cpu = Cpu::arm7;
    bool built[2] = {false, false};
    std::string versions;

    // The sample: a deterministic order (a hash of the function), every function unless the filter limits it.
    std::vector<const FunctionTest*> order;
    u64 not_comparable = 0;
    for (size_t i = 0; i < tests.function_count; ++i) {
        const FunctionTest& f = tests.functions[i];
        const std::string name = std::format("arm{} {}0x{:08x}{}", f.cpu, f.overlay >= 0 ? std::format("overlay {} ", f.overlay) : std::string(), f.address, f.thumb ? " thumb" : "");
        if (!filter.selects(name)) continue;
        if (f.model_differs) {
            ++not_comparable;
            continue;
        }
        order.push_back(&f);
    }
    auto key = [](const FunctionTest* f) {
        u64 h = (u64{f->address} << 8 | u64(f->cpu)) * 0x9E3779B97F4A7C15ull ^ (u64(static_cast<u32>(f->overlay + 1)) * 0xBF58476D1CE4E5B9ull);
        h ^= h >> 29;
        return h;
    };
    std::sort(order.begin(), order.end(), [&](const FunctionTest* a, const FunctionTest* b) { return key(a) < key(b); });
    if (filter.functions && order.size() > filter.functions) order.resize(filter.functions);
    // Run in memory order so an overlay is loaded once.
    std::sort(order.begin(), order.end(), [](const FunctionTest* a, const FunctionTest* b) { return std::tuple(a->cpu == 9 ? 0 : 1, a->overlay, a->address) < std::tuple(b->cpu == 9 ? 0 : 1, b->overlay, b->address); });

    std::map<std::string, u64> skipped_by, translated_stop_reasons;
    u64 cases = 0, mismatches = 0, skipped = 0, functions_run = 0, functions_with_mismatch = 0;
    std::map<std::string, std::array<u64, 4>> by_group;  // functions, functions run, cases, mismatches
    std::vector<FunctionStats> failing;
    std::vector<std::string> never_compared;
    std::set<std::string> invalid_msr;  // the functions that stopped at an MSR to a mode no core defines
    u64 io_accesses = 0, functions_with_io = 0;
    std::vector<u8> ref_window(kFnWindowSize);
    std::vector<Oracle::Range> stores;

    for (const FunctionTest* f : order) {
        const int w = f->cpu == 9 ? 0 : 1;
        World& world = worlds[w];
        if (!built[w]) {
            build_world(world, images, library);
            world.oracle->map_io(layout::kIoBegin, layout::kIoEnd - layout::kIoBegin, reference_io);
            built[w] = true;
            if (versions.empty()) versions = world.oracle->version_text();
        }
        Oracle& oracle = *world.oracle;
        const std::string group = f->cpu == 9 ? (f->overlay >= 0 ? "arm9 overlays" : "arm9 static and ITCM") : "arm7";
        auto& g = by_group[group];
        ++g[0];
        if (f->overlay >= 0) select_overlay(world, images, f->overlay);
        const GuestFn fn = dispatch_find(world.cpu, f->address | (f->thumb ? 1u : 0u));
        FunctionStats stats;
        stats.name = std::format("arm{} {}0x{:08x}{}", f->cpu, f->overlay >= 0 ? std::format("overlay {} ", f->overlay) : std::string(), f->address, f->thumb ? " thumb" : "");
        check_progress_set(std::format("function {}", stats.name));
        if (!fn) fail("CPU check has no generated function at {}. Regenerate the game and CPU tests and rebuild", stats.name);
        Rng rng;
        rng.state = (u64{f->address} * 0xBF58476D1CE4E5B9ull) ^ (u64(f->cpu) << 56) ^ (u64(static_cast<u32>(f->overlay + 1)) << 40) ^ 0x9E3779B97F4A7C15ull;
        if (!rng.state) rng.state = 1;
        const u32 count = filter.cases ? filter.cases : kDefaultCases;
        u64 ran = 0, io_before = io_accesses;
        for (u32 n = 0; n < count; ++n) {
            watchdog_tick();
            // The input: the arguments, the stack in the window's top, LR at the sentinel, pointer-like words in memory.
            ArchState in;
            for (u32& v : in.r) v = random_word(rng);
            for (u32& v : in.usr_r8_12) v = random_word(rng);
            for (u32& v : in.fiq_r8_12) v = random_word(rng);
            for (int b = 0; b < kBankCount; ++b) {
                in.sp[b] = (kFnWindowBase + kFnWindowSize - 0x1000 - (rng.word() & 0x3F0)) & ~7u;
                in.lr[b] = kSentinel | (f->thumb ? 1u : 0u);
                in.spsr[b] = 0;
            }
            for (int i = 0; i < 4; ++i) in.r[i] = argument_word(rng);
            for (int i = 4; i < 13; ++i)
                if (rng.chance(30)) arch_set_reg(in, i, pointer_like(rng));
            static constexpr u32 kModes[] = {kModeSys, kModeSys, kModeSvc, kModeSvc, kModeIrq, kModeUsr};
            const u32 mode = kModes[rng.below(6)];
            in.cpsr = (rng.word() & (f->cpu == 9 ? 0xF8000000u : 0xF0000000u)) | mode | (rng.chance(50) ? kCpsrI : 0) | (f->thumb ? kCpsrT : 0);
            in.pc = f->address;
            // Words that look like pointers into the window, small numbers and hard values.
            std::vector<u8> window(kFnWindowSize);
            for (u32 i = 0; i < kFnWindowSize; i += 4) {
                const u32 pick = rng.below(100);
                const u32 v = pick < 45 ? pointer_like(rng) : pick < 70 ? rng.word() & 0xFF : random_word(rng);
                std::memcpy(window.data() + i, &v, 4);
            }
            // The reference.
            const u64 io_seed = rng.next();
            reference_io.begin(io_seed);
            translated_io.begin(io_seed);
            stores.clear();
            bool unaligned = false;
            oracle.watch_accesses(&stores, &unaligned);
            oracle.write_state(in, true);
            oracle.write(kFnWindowBase, window.data(), kFnWindowSize);
            const int error = oracle.run(f->address, f->thumb != 0, kSentinel, kInstructionLimit);
            oracle.watch_accesses(nullptr, nullptr);
            // The window is compared and refilled whole, and the I/O accesses have their own list.
            auto elsewhere = [](const Oracle::Range& r) { return !(r.address >= kFnWindowBase && r.address < kFnWindowBase + kFnWindowSize) && !layout::is_io(r.address); };
            auto restore_reference = [&]() {
                for (const Oracle::Range& r : stores) {
                    if (!elsewhere(r)) continue;
                    // A hook can fire even for a store that faulted partway through.
                    for (u32 done = 0; done < r.size;) {
                        const u32 address = r.address + done;
                        const Run* run = world.run_at(address);
                        if (!run) {
                            ++done;
                            continue;
                        }
                        const u32 offset = address - run->base;
                        const u32 n = std::min(r.size - done, run->size - offset);
                        oracle.write(address, run->pristine.data() + offset, n);
                        done += n;
                    }
                }
            };
            if (error != uc::kErrOk) {
                restore_reference();
                ++skipped, ++stats.skipped;
                ++skipped_by[oracle.error_text(error)];
                continue;
            }
            if (unaligned) {
                // The model does not follow the cores' rules for an unaligned load or store (the instruction checks cover them): no reference.
                restore_reference();
                ++skipped, ++stats.skipped;
                ++skipped_by["an unaligned load or store (the model differs from the cores there)"];
                continue;
            }
            ArchState ref;
            oracle.read_state(ref, true);
            if ((ref.pc & ~1u) != kSentinel) {
                restore_reference();
                ++skipped, ++stats.skipped;
                ++skipped_by["the reference did not return within the instruction limit"];
                continue;
            }
            oracle.read(kFnWindowBase, ref_window.data(), kFnWindowSize);
            // The translated code.
            Context c;
            arch_to_context(in, c, f->cpu);
            // Every other case takes each interrupt safe point (irq_service does nothing without a machine): a register the write-back or the reload there misses goes wrong.
            c.pending = n & 1;
            std::memcpy(arena_ptr(world.cpu, kFnWindowBase), window.data(), kFnWindowSize);
            const GuardOutcome out = guarded_call(fn, c);
            std::vector<std::string> differences;
            ArchState got;
            const bool wrapped_index = out.kind == GuardOutcome::Kind::stopped && out.reason == StopReason::JumpTableRange && jump_index_wraps(stop_info().detail.value);
            if (wrapped_index || (out.kind == GuardOutcome::Kind::stopped && out.reason == StopReason::InvalidMsrMode)) {
                // No game value: the hardware runs into whatever code the address wraps to, or into a mode it does not have. Not a case to compare.
                if (!wrapped_index) invalid_msr.insert(stats.name);
                restore_reference();
                for (Run& run : world.runs)
                    if (std::memcmp(arena_ptr(world.cpu, run.base), run.pristine.data(), run.size) != 0) std::memcpy(arena_ptr(world.cpu, run.base), run.pristine.data(), run.size);
                ++skipped, ++stats.skipped;
                ++skipped_by[wrapped_index ? "a jump table index that LSL #2 wraps back into the code" : "MSR to a mode no core defines (the translated code stops by design)"];
                continue;
            }
            ++cases, ++stats.cases, ++ran;
            io_accesses += reference_io.accesses.size();
            Example example{"difference", {}, {}};
            if (out.kind == GuardOutcome::Kind::faulted) {
                differences.push_back(std::format("the translated code faulted (host exception 0x{:08x} at 0x{:x})", out.fault_code, out.fault_address));
                example.kind = "fault";
            } else if (out.kind == GuardOutcome::Kind::stopped) {
                const std::string reason = stop_reason_name(out.reason);
                ++translated_stop_reasons[reason];
                differences.push_back(std::format("the translated code stopped: {} at 0x{:08x} (address 0x{:08x})", reason, stop_info().detail.pc, stop_info().detail.address));
                example.kind = "stop";
            } else {
                got = arch_from_context(c, out.returned);
                arch_compare(ref, got, true, f->cpu, differences);
                if (std::memcmp(arena_ptr(world.cpu, kFnWindowBase), ref_window.data(), kFnWindowSize) != 0) {
                    u32 at = 0;
                    while (arena_ptr(world.cpu, kFnWindowBase)[at] == ref_window[at]) ++at;
                    differences.push_back(std::format("window+0x{:x}: reference 0x{:02x} translated 0x{:02x}", at, ref_window[at], arena_ptr(world.cpu, kFnWindowBase)[at]));
                }
                // Stores into the images: every byte the reference stored must be the same, and the translated code must store nothing else.
                std::sort(stores.begin(), stores.end(), [](const Oracle::Range& a, const Oracle::Range& b) { return a.address < b.address; });
                std::vector<u8> bytes;
                for (const Oracle::Range& r : stores) {
                    if (!elsewhere(r)) continue;
                    bytes.resize(r.size);
                    oracle.read(r.address, bytes.data(), r.size);
                    if (std::memcmp(bytes.data(), arena_ptr(world.cpu, r.address), r.size) != 0 && differences.size() < 12) differences.push_back(std::format("memory at 0x{:08x}: reference and translated differ", r.address));
                }
                for (Run& run : world.runs) {
                    const u8* now = arena_ptr(world.cpu, run.base);
                    if (std::memcmp(now, run.pristine.data(), run.size) == 0) continue;
                    for (u32 at = 0; at < run.size && differences.size() < 12; ++at) {
                        if (now[at] == run.pristine[at]) continue;
                        const u32 address = run.base + at;
                        bool covered = false;
                        for (const Oracle::Range& r : stores) covered |= address >= r.address && address - r.address < r.size;
                        if (!covered) differences.push_back(std::format("the translated code stored at 0x{:08x}, the reference did not", address));
                    }
                }
            }
            if (out.kind == GuardOutcome::Kind::returned && reference_io.accesses != translated_io.accesses) {
                size_t at = 0;
                while (at < reference_io.accesses.size() && at < translated_io.accesses.size() && reference_io.accesses[at] == translated_io.accesses[at]) ++at;
                differences.push_back(std::format("I/O access {}: reference {}, translated {}", at, describe_access(reference_io.accesses, at), describe_access(translated_io.accesses, at)));
            }
            // Put the images back on both sides.
            for (Run& run : world.runs) {
                u8* now = arena_ptr(world.cpu, run.base);
                if (std::memcmp(now, run.pristine.data(), run.size) != 0) std::memcpy(now, run.pristine.data(), run.size);
            }
            restore_reference();
            if (differences.empty()) continue;
            ++mismatches, ++stats.mismatches;
            if (stats.examples.size() < 3) {
                example.input = arch_describe(in, false) + " || the reference ends with " + arch_describe(ref, false);
                example.differences = differences;
                if (example.differences.size() > 8) {
                    example.differences.resize(8);
                    example.differences.push_back("...");
                }
                stats.examples.push_back(std::move(example));
            }
        }
        if (ran) {
            ++functions_run;
            ++g[1];
            g[2] += ran;
            g[3] += stats.mismatches;
            functions_with_io += io_accesses != io_before;
        } else {
            never_compared.push_back(stats.name);
        }
        if (stats.mismatches) {
            ++functions_with_mismatch;
            failing.push_back(std::move(stats));
        }
    }
    watchdog_tick();

    const bool ok = function_checks_pass({mismatches, functions_run, never_compared.size(), cases, !filter.narrowed()});
    result.key("functions").begin_object();
    result.field("narrowed", filter.narrowed()).field("unicorn", versions);
    result.field("functions_fit_for_the_check", tests.function_count).field("functions_not_comparable_model_differs", not_comparable).field("functions_selected", order.size()).field("functions_run", functions_run).field("cases", cases);
    result.field("cases_per_function", filter.cases ? filter.cases : kDefaultCases).field("mismatches", mismatches).field("functions_with_a_mismatch", functions_with_mismatch).field("skipped_cases", skipped);
    result.field("functions_never_compared", never_compared.size()).field("functions_with_an_io_access", functions_with_io).field("io_accesses_compared", io_accesses);
    result.key("full_run_needs").begin_object().field("functions_never_compared_at_most", kMostNeverCompared).field("cases_at_least", kFewestCases).end_object();
    result.key("skipped_by").begin_object();
    for (const auto& [why, n] : skipped_by) result.field(why, n);
    result.end_object();
    result.key("translated_stop_reasons").begin_object();
    for (const auto& [why, n] : translated_stop_reasons) result.field(why, n);
    result.end_object();
    result.key("by_group").begin_object();
    for (const auto& [name, c] : by_group) result.key(name).begin_object().field("selected", c[0]).field("run", c[1]).field("cases", c[2]).field("mismatches", c[3]).end_object();
    result.end_object();
    result.key("never_compared").begin_array();
    for (const std::string& name : never_compared) result.value(name);
    result.end_array().key("stopped_at_an_invalid_msr").begin_array();
    for (const std::string& name : invalid_msr) result.value(name);
    result.end_array();
    result.key("failing").begin_array();
    for (const FunctionStats& f : failing) {
        result.begin_object().field("function", f.name).field("cases", f.cases).field("mismatches", f.mismatches).key("examples").begin_array();
        for (const Example& e : f.examples) {
            result.begin_object().field("kind", e.kind).field("input", e.input).key("differences").begin_array();
            for (const std::string& d : e.differences) result.value(d);
            result.end_array().end_object();
        }
        result.end_array().end_object();
    }
    result.end_array();
    result.field("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    result.field("ok", ok);
    result.end_object();
    return ok;
}

}  // namespace ndogs
