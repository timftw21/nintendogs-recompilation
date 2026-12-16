#include "system/sound_log.h"

#include <cstring>

#include "common/file.h"

namespace ndogs {

void write_sound_log(const fs::path& file, const std::vector<SoundLogRecord>& records, u32 flags) {
    std::vector<u8> out(16 + records.size() * sizeof(SoundLogRecord));
    std::memcpy(out.data(), "NSLG", 4);
    const u32 version = 1, count = static_cast<u32>(records.size());
    std::memcpy(out.data() + 4, &version, 4);
    std::memcpy(out.data() + 8, &count, 4);
    std::memcpy(out.data() + 12, &flags, 4);
    std::memcpy(out.data() + 16, records.data(), records.size() * sizeof(SoundLogRecord));
    write_file(file, out);
}

std::vector<SoundLogRecord> read_sound_log(const fs::path& file, u32* flags) {
    const std::vector<u8> b = read_file(file);
    if (b.size() < 16 || std::memcmp(b.data(), "NSLG", 4)) fail("{} is not a sound log", display(file));
    u32 count;
    std::memcpy(&count, b.data() + 8, 4);
    if (flags) std::memcpy(flags, b.data() + 12, 4);
    if (b.size() < 16 + static_cast<size_t>(count) * sizeof(SoundLogRecord)) fail("{} is truncated", display(file));
    std::vector<SoundLogRecord> r(count);
    std::memcpy(r.data(), b.data() + 16, static_cast<size_t>(count) * sizeof(SoundLogRecord));
    return r;
}

}  // namespace ndogs
