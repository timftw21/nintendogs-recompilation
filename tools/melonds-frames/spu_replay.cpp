// melonds-frames --spu-replay LOG --spu-out FILE: melonDS 1.1's SPU driven directly by the register writes of a nintendogs sound log (src/system/sound_log.h), with no CPU, no cartridge and no
// firmware. Before each mixer step the writes the log has for it are applied to the SPU (Write8/16/32), the words the recorded run's mixer read at that step are put into the ARM7's memory, the
// step is run (SPU::Mix(512), which is what melonDS's scheduler calls every 1024 cycles) and the 10-bit output is written: one u32 a step, left | right << 16. The capture units' words are checked
// against the log as they appear in melonDS's memory. Compared sample for sample by `nintendogs-tool sound --check --theirs FILE`.
//
// The SPU's last output is private: this file alone is built with the access keywords opened (the harness is a throwaway reference, never part of the game).
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

#define private public
#include "Args.h"
#include "NDS.h"
#include "SPU.h"
#undef private

namespace fs = std::filesystem;
using namespace melonDS;

namespace {
struct Record {
    std::uint32_t kind_width, step, a, b;
    int kind() const { return static_cast<int>(kind_width & 0xFF); }
    int width() const { return static_cast<int>((kind_width >> 8) & 0xFF); }
};
}  // namespace

int spu_replay(const std::string& log_file, const std::string& out_file, bool verbose) {
    std::ifstream in(fs::path(log_file), std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "melonds-frames: cannot read %s\n", log_file.c_str());
        return 2;
    }
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 16 || std::memcmp(bytes.data(), "NSLG", 4)) {
        std::fprintf(stderr, "melonds-frames: %s is not a sound log\n", log_file.c_str());
        return 2;
    }
    std::uint32_t count;
    std::memcpy(&count, bytes.data() + 8, 4);
    std::vector<Record> log(count);
    std::memcpy(log.data(), bytes.data() + 16, static_cast<std::size_t>(count) * sizeof(Record));
    std::uint32_t last_step = 0;
    for (const Record& r : log)
        if (r.kind() == 4) last_step = std::max(last_step, r.step);

    NDSArgs args;
    args.JIT = std::nullopt;
    auto owner = std::make_unique<NDS>(std::move(args), static_cast<void*>(nullptr));
    NDS& nds = *owner;
    nds.Reset();
    SPU& spu = nds.SPU;
    spu.SetDegrade10Bit(AudioBitDepth::_10Bit);   // the DS's 10-bit DAC
    spu.SetApplyBias(true);
    spu.SetPowerCnt(1);
    spu.Write16(0x04000504, 0x200);   // the BIOS leaves the bias at 200h

    std::vector<std::uint32_t> out(last_step, 0);
    std::uint64_t capture_words = 0, capture_wrong = 0;
    std::size_t at = 0;
    for (std::uint32_t step = 1; step <= last_step; ++step) {
        std::size_t first_after = at;
        std::vector<const Record*> captured;
        for (; at < log.size() && log[at].step <= step; ++at) {
            const Record& r = log[at];
            switch (r.kind()) {
                case 0:
                    if (r.width() == 1) spu.Write8(r.a, static_cast<std::uint8_t>(r.b));
                    else if (r.width() == 2) spu.Write16(r.a, static_cast<std::uint16_t>(r.b));
                    else spu.Write32(r.a, r.b);
                    break;
                case 1: nds.ARM7Write32(r.a, r.b); break;   // the word the recorded run's mixer read at this step
                case 2: captured.push_back(&r); break;
                case 3: spu.SetPowerCnt(r.b & 1); break;
                default: break;
            }
            if (r.kind() == 4 && r.step == step) {
                ++at;
                break;
            }
        }
        (void)first_after;
        spu.Mix(512);
        // 10-bit: the SPU's 16-bit output has its low 6 bits dropped; the bias 200h is the middle
        const int l = (spu.OutputLastSamples[0] >> 6) + 0x200, rr = (spu.OutputLastSamples[1] >> 6) + 0x200;
        out[step - 1] = static_cast<std::uint32_t>(l) | (static_cast<std::uint32_t>(rr) << 16);
        for (const Record* r : captured) {
            ++capture_words;
            if (nds.ARM7Read32(r->a) != r->b) ++capture_wrong;
        }
        if (verbose && step % 200000 == 0) std::fprintf(stderr, "step %u of %u\n", step, last_step);
    }
    std::ofstream o(fs::path(out_file), std::ios::binary);
    o.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * 4));
    std::fprintf(stderr, "melonds-frames: %u steps through melonDS's SPU; %llu capture words checked against the log, %llu different\n", last_step, static_cast<unsigned long long>(capture_words),
                 static_cast<unsigned long long>(capture_wrong));
    return 0;
}
