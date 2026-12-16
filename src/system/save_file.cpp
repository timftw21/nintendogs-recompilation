#include "system/save_file.h"

#include <format>

#include "common/file.h"
#include "system/devices.h"
#include "system/machine.h"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#endif

namespace ndogs {

std::vector<u8> save_load(const fs::path& file, bool must_exist) {
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        if (must_exist) fail("the save {} does not exist", display(file));
        return std::vector<u8>(kSaveBytes, 0xFF);
    }
    std::vector<u8> bytes = read_file(file);
    if (bytes.size() != kSaveBytes)
        fail("{} is {} bytes: this game's backup chip is a 2 Mbit flash, a raw .sav of exactly {} bytes (flash cart and emulator .sav files are that; a file with a header or footer, as some emulators' own formats have, is not)", display(file), bytes.size(), kSaveBytes);
    return bytes;
}

void save_write_atomic(const fs::path& file, const std::vector<u8>& image) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = fs::path(file).concat(".tmp");
    {
        FILE* f = nullptr;
#ifdef _WIN32
        f = _wfopen(temp.c_str(), L"wb");
#else
        f = std::fopen(temp.c_str(), "wb");
#endif
        if (!f) fail("cannot write {}", display(temp));
        const size_t n = std::fwrite(image.data(), 1, image.size(), f);
        std::fflush(f);
#ifdef _WIN32
        FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))));
#endif
        std::fclose(f);
        if (n != image.size()) fail("short write to {}", display(temp));
    }
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) fail("cannot move {} over {} (error {})", display(temp), display(file), GetLastError());
#else
    fs::rename(temp, file);
#endif
}

SaveWriter::SaveWriter(fs::path file) : file_(std::move(file)) {
    pending_.reserve(kSaveBytes);
    spare_.reserve(kSaveBytes);
    thread_ = std::thread([this] { run(); });
}

SaveWriter::~SaveWriter() {
    {
        std::lock_guard lock(lock_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SaveWriter::request(const std::vector<u8>& image) {
    {
        std::lock_guard lock(lock_);
        pending_ = image;
        have_pending_ = true;
        ++stats_.requests;
    }
    cv_.notify_all();
}

void SaveWriter::poll(Machine& m) {
    CardState& c = *m.card;
    // Only between sequences: a page program or an erase takes effect when the chip is deselected, and the state is idle again then.
    if (c.save_dirty && c.flash == CardState::Flash::idle) {
        request(c.save);
        c.save_dirty = false;
    }
}

void SaveWriter::run() {
    for (;;) {
        {
            std::unique_lock lock(lock_);
            cv_.wait(lock, [&] { return have_pending_ || stop_; });
            if (!have_pending_) return;   // stopping, nothing left to write
            std::swap(pending_, spare_);
            have_pending_ = false;
        }
        const std::vector<u8>& image = spare_;   // only this thread touches the spare buffer

        try {
            save_write_atomic(file_, image);
            std::lock_guard lock(lock_);
            ++stats_.writes;
        } catch (const std::exception& e) {
            std::lock_guard lock(lock_);
            ++stats_.failures;
            stats_.last_error = e.what();
        }
    }
}

SaveWriter::Stats SaveWriter::stats() const {
    std::lock_guard lock(lock_);
    return stats_;
}

}  // namespace ndogs
