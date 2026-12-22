#include "recompiler/gaps.h"

namespace ndogs {

namespace {

bool printable(u8 b) { return (b >= 0x20 && b < 0x7F) || b == '\t' || b == '\n' || b == '\r'; }

}  // namespace

std::string gap_table(const ImageSet& set, const Explored& x, GapSummary& summary) {
    summary = {};
    std::string out = "cpu\timage\tstart\tsize\tkind\tdetail\n";
    std::set<std::pair<int, u32>> entries;
    for (const FunctionEntry& f : x.functions) entries.insert({f.image, f.address});
    const IsEntry is_entry = [&](int image, u32 address) { return entries.contains({image, address}); };
    for (size_t index = 0; index < set.images.size(); ++index) {
        const Image& img = set.images[index];
        if (!img.code()) continue;
        const auto& marks = x.marks[index];
        const size_t n = marks.size();
        for (size_t h = 0; h < n;) {
            if (marks[h] != 0) {
                ++h;
                continue;
            }
            size_t end = h;
            while (end < n && marks[end] == 0) ++end;
            const u32 begin = static_cast<u32>(h) * 2, stop = std::min<u32>(static_cast<u32>(end) * 2, img.size);
            h = end;
            if (stop <= begin) continue;
            const std::span<const u8> bytes = std::span(img.bytes).subspan(begin, stop - begin);
            u64 zeros = 0, text = 0, text_run = 0, longest_text = 0;
            for (const u8 b : bytes) {
                zeros += b == 0;
                if (printable(b)) {
                    ++text;
                    longest_text = std::max(longest_text, ++text_run);
                } else {
                    text_run = 0;
                }
            }
            u64 words = 0, pointers = 0, small = 0;
            for (size_t o = (4 - ((img.base + begin) & 3)) & 3; o + 4 <= bytes.size(); o += 4) {
                const u32 w = load<u32>(bytes.data() + o);
                ++words;
                if ((w >= 0x01FF8000 && w < 0x02400000) || (w >= 0x027C0000 && w < 0x02800000) || (w >= 0x037F8000 && w < 0x03810000) || (w >= 0x02800000 && w < 0x03000000)) ++pointers;
                if (w < 0x10000) ++small;
            }
            std::string kind, detail;
            if (zeros == bytes.size()) {
                kind = "zero";
            } else if (longest_text >= 4 && (text + zeros) * 10 >= bytes.size() * 9 && text * 2 >= bytes.size()) {
                kind = "string";
            } else if (words >= 2 && pointers * 10 >= words * 6) {
                kind = "pointer table";
                detail = std::format("{} of {} words point into memory", pointers, words);
            } else {
                // Code the exploration could not prove: the first aligned address, or the words after a return inside the run.
                std::string reason;
                u32 best = 0;
                for (u32 a = (img.base + begin + 3) & ~3u; a + 4 <= img.base + stop; a += 4) {
                    // Candidates: the first word, a push of LR, and the word after a return or a branch.
                    bool candidate = a == ((img.base + begin + 3) & ~3u);
                    if (!candidate) {
                        const u32 word = load<u32>(img.bytes.data() + (a - img.base));
                        candidate = (word & 0xFFFF4000) == 0xE92D4000 || word == 0xE52DE004;
                    }
                    if (!candidate && a - 4 >= img.base + begin) {
                        try {
                            const Insn before = decode(img.bytes, img.base, a - 4, Mode::arm, img.isa());
                            candidate = before.cond == 14 && (before.flow == Flow::ret || before.flow == Flow::exception_return || before.flow == Flow::branch || before.flow == Flow::indirect_branch);
                        } catch (const Failure&) {
                        }
                    }
                    if (!candidate) continue;
                    const GapVerdict v = judge_gap_code(set, x.marks, is_entry, static_cast<int>(index), a);
                    const bool soft = v.reason == "call to something that is not a known function" || v.reason == "branch to no known function" || v.reason == "too many conditional instructions for compiler output" || v.reason == "a conditional instruction before any sets the flags";
                    if (v.ok || (soft && v.instructions >= 4 && v.conditional * 2 <= v.instructions)) {
                        reason = v.ok ? "accepted by the rules but not yet entered" : v.reason;
                        best = a;
                        break;
                    }
                }
                // Nothing but instructions, between two instructions of known code: a literal pool there would be marked by the load that reads it.
                if (const u32 first = img.base + begin; !best && !(first & 3) && !(bytes.size() & 3) && begin && marks[begin / 2 - 1] == 1 /* ARM */ && end < n && marks[end] == 1) {
                    bool instructions = true;
                    for (u32 a = first; instructions && a < first + bytes.size(); a += 4) {
                        const Insn i = decode(img.bytes, img.base, a, Mode::arm, img.isa());
                        instructions = i.flow != Flow::undefined && !i.unusual;
                    }
                    if (instructions) best = first, reason = judge_gap_code(set, x.marks, is_entry, static_cast<int>(index), first).reason;
                }
                if (best) {
                    kind = "code-like, unproven";
                    detail = std::format("at 0x{:08x}: {}", best, reason);
                } else if (words && small * 10 >= words * 7) {
                    kind = "small words";
                } else {
                    kind = "data";
                }
            }
            out += std::format("{}\t{}\t0x{:08x}\t{}\t{}\t{}\n", cpu_name(img.cpu), img.name, img.base + begin, stop - begin, kind, detail);
            auto& c = summary.by_kind[kind];
            ++c.runs;
            c.bytes += stop - begin;
            ++summary.runs;
            summary.bytes += stop - begin;
        }
    }
    return out;
}

}  // namespace ndogs
