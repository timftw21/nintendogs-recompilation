#include "system/save_file.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <print>

#include "common/file.h"
#include "system/devices.h"
#include "system/machine.h"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ndogs {

std::vector<u8> save_load(const fs::path& file, bool must_exist) {
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        if (ec) fail("cannot check the save {}: {}", display(file), ec.message());
        if (must_exist) fail("the save {} does not exist", display(file));
        return std::vector<u8>(kSaveBytes, 0xFF);
    }
    const InputFile input(file);
    if (input.size() != kSaveBytes)
        fail("{} is {} bytes: this game's backup chip is a 2 Mbit flash, a raw .sav of exactly {} bytes (flash cart and emulator .sav files are that; a file with a header or footer, as some emulators' own formats have, is not)", display(file), input.size(), kSaveBytes);
    std::vector<u8> bytes(kSaveBytes);
    input.read(0, bytes);
    return bytes;
}

void save_import(const fs::path& from, const fs::path& to) {
    const std::vector<u8> image = save_load(from, true);
    std::error_code ec;
    const bool exists = fs::exists(to, ec);
    if (ec) fail("cannot check the current save {}: {}", display(to), ec.message());
    if (exists) {
        fs::copy_file(to, fs::path(to).concat(".bak"), fs::copy_options::overwrite_existing, ec);
        if (ec) fail("the save in use ({}) could not be kept as .bak: {}", display(to), ec.message());
    }
    save_write_atomic(to, image);
}

void save_write_atomic(const fs::path& file, const std::vector<u8>& image) {
    std::error_code ec;
    if (image.size() != kSaveBytes) fail("cannot replace {} with a {}-byte save", display(file), image.size());
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    if (ec) fail("cannot create the save folder for {}: {}", display(file), ec.message());
    const fs::path temp = fs::path(file).concat(".tmp");
    {
        FILE* f = nullptr;
#ifdef _WIN32
        f = _wfopen(temp.c_str(), L"wb");
#else
        f = std::fopen(temp.c_str(), "wb");
#endif
        if (!f) fail("cannot write {}", display(temp));
        bool ok = std::fwrite(image.data(), 1, image.size(), f) == image.size() && std::fflush(f) == 0;
#ifdef _WIN32
        if (ok) ok = FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)))) != 0;
#else
        if (ok) ok = fsync(fileno(f)) == 0;
#endif
        if (std::fclose(f) != 0 || !ok) {
            fs::remove(temp, ec);
            fail("cannot write and flush {}", display(temp));
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
#else
    fs::rename(temp, file, ec);
#endif
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        fail("cannot replace {}: {}", display(file), ec.message());
    }
}

SaveWriter::SaveWriter(fs::path file, u32 first_backoff_ms, u32 max_backoff_ms) : file_(std::move(file)), first_backoff_ms_(first_backoff_ms), max_backoff_ms_(max_backoff_ms) {
    pending_.reserve(kSaveBytes);
    spare_.reserve(kSaveBytes);
    thread_ = std::thread([this] { run(); });
}

SaveWriter::~SaveWriter() { finish(); }

SaveWriter::Stats SaveWriter::finish() {
    {
        std::lock_guard lock(lock_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    return stats();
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

void SaveWriter::poll(Machine& m, bool final) {
    CardState& c = *m.card;
    // Only between sequences: a page program or an erase takes effect when the chip is deselected, and the state is idle again then.
    // At shutdown only committed changes live in save. Any unfinished command is still in the page buffer.
    if (c.save_dirty && (final || c.flash == CardState::Flash::idle)) {
        request(c.save);
        c.save_dirty = false;
    }
}

// The writer's thread: writes each image handed over; a failed write is kept and tried again after a backoff (500 ms, 1 s, 2 s ... 10 s) until it works, and a newer image replaces it. The message
// goes to stderr from this thread (never the emulation thread's), and failure_text() lets the window show it until a write succeeds.
void SaveWriter::run() {
    u32 backoff = first_backoff_ms_;
    for (;;) {
        bool final_attempt = false;
        {
            std::unique_lock lock(lock_);
            if (have_retry_ && !have_pending_ && !stop_) {
                cv_.wait_for(lock, std::chrono::milliseconds(backoff), [&] { return have_pending_ || stop_; });
            } else {
                cv_.wait(lock, [&] { return have_pending_ || stop_ || have_retry_; });
            }
            if (have_pending_) {
                std::swap(pending_, spare_);   // a newer image replaces one that failed
                have_pending_ = false;
                have_retry_ = false;
            } else if (!have_retry_) {
                return;   // stopping, nothing left to write
            } else if (stop_) {
                final_attempt = true;   // stopping with an unwritten image: one last try
            } else {
                ++stats_.retries;
            }
        }
        const std::vector<u8>& image = spare_;   // only this thread touches the spare buffer
        try {
            save_write_atomic(file_, image);
            std::lock_guard lock(lock_);
            ++stats_.writes;
            const bool recovered = stats_.failing;
            stats_.failing = false;
            stats_.last_error.clear();
            have_retry_ = false;
            backoff = first_backoff_ms_;
            if (recovered) std::println(stderr, "save: written to {} after the earlier failures", display(file_));
        } catch (const std::exception& e) {
            std::string text;
            {
                std::lock_guard lock(lock_);
                ++stats_.failures;
                stats_.failing = true;
                stats_.last_error = e.what();
                have_retry_ = !final_attempt && !stop_;
                text = e.what();
            }
            if (final_attempt) std::println(stderr, "save: NOT written: {}", text);
            else std::println(stderr, "save: NOT written: {} (trying again in {} ms)", text, backoff);
            backoff = std::min(backoff * 2, max_backoff_ms_);
            if (final_attempt) return;
        }
    }
}

SaveWriter::Stats SaveWriter::stats() const {
    std::lock_guard lock(lock_);
    return stats_;
}

std::string SaveWriter::failure_text() const {
    std::lock_guard lock(lock_);
    if (!stats_.failing) return {};
    return std::format("THE SAVE IS NOT WRITTEN: {} (trying again)", stats_.last_error);
}

}  // namespace ndogs
