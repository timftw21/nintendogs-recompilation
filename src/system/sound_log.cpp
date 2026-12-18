#include "system/sound_log.h"

#include <cstring>

#include "common/file.h"

namespace ndogs {

void write_sound_log(const fs::path& file, const std::vector<SoundLogRecord>& records, u32 flags) {
    if (records.size() > UINT32_MAX) fail("too many sound log records");
    std::array<u8, 16> out;
    std::memcpy(out.data(), "NSLG", 4);
    const u32 version = 1, count = static_cast<u32>(records.size());
    std::memcpy(out.data() + 4, &version, 4);
    std::memcpy(out.data() + 8, &count, 4);
    std::memcpy(out.data() + 12, &flags, 4);
    OutputFile log(file);
    log.write(out);
    if (!records.empty()) log.write({reinterpret_cast<const u8*>(records.data()), records.size() * sizeof(SoundLogRecord)});
    log.close();
}

std::vector<SoundLogRecord> read_sound_log(const fs::path& file, u32* flags) {
    InputFile log(file);
    u8 header[16];
    if (log.size() < sizeof header) fail("{} has a truncated sound log header", display(file));
    log.read(0, header);
    const u32 count = load<u32>(header + 8), mode = load<u32>(header + 12);
    if (std::memcmp(header, "NSLG", 4) || load<u32>(header + 4) != 1 || mode > 2) fail("{} has an unsupported sound log format", display(file));
    const size_t bytes = static_cast<size_t>(count) * sizeof(SoundLogRecord);
    if (log.size() != sizeof header + bytes || bytes >= (1ull << 30)) fail("{} has an invalid sound log size", display(file));
    std::vector<SoundLogRecord> r(count);
    if (bytes) log.read(sizeof header, {reinterpret_cast<u8*>(r.data()), bytes});
    u64 next = 1;
    for (const auto& rec : r) {
        if (rec.kind() > kLogAccess || ((rec.kind() == kLogWrite || rec.kind() == kLogAccess) &&
            rec.width() != 1 && rec.width() != 2 && rec.width() != 4)) fail("invalid sound log record at step {}", rec.step);
        if (rec.kind() == kLogOutput && (rec.step != next++ || rec.a > 1023 || rec.b > 1023)) fail("invalid sound output at step {}", rec.step);
    }
    if (flags) *flags = mode;
    return r;
}

}  // namespace ndogs
