#include "system/save_file.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <print>

#include "common/file.h"
#include "common/local_time.h"
#include "system/devices.h"
#include "system/machine.h"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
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

namespace {

// A free name for a copy beside a save: `base` and `ending`, with the date and time between them when that is taken.
fs::path free_name(const fs::path& base, const std::string& ending) {
    const CivilTime t = civil_from_seconds_since_2000(host_local_seconds_since_2000());
    const std::string date = std::format(".{:04}{:02}{:02}-{:02}{:02}{:02}", t.year, t.month, t.day, t.hour, t.minute, t.second);
    for (int n = 0;; ++n) {
        const fs::path name = fs::path(base).concat((n == 0 ? std::string() : n == 1 ? date : std::format("{}-{}", date, n)) + ending);
        std::error_code ec;
        if (!fs::exists(name, ec) && !ec) return name;
        if (ec) fail("cannot check {}: {}", display(name), ec.message());
    }
}

void write_atomic(const fs::path& file, const std::vector<u8>& bytes);

}  // namespace

fs::path save_import(const fs::path& from, const fs::path& to) {
    const std::vector<u8> image = save_load(from, true);
    std::error_code ec;
    const bool exists = fs::exists(to, ec);
    if (ec) fail("cannot check the current save {}: {}", display(to), ec.message());
    fs::path backup;
    if (exists) {
        backup = free_name(to, ".bak");   // the copy of the save that the import replaces
        write_atomic(backup, read_file(to));   // on the disk before the save is touched
    }
    save_write_atomic(to, image);
    return backup;
}

SaveLock::SaveLock(const fs::path& save) : file_(fs::path(save).concat(".lock")) {
    std::error_code ec;
    if (save.has_parent_path()) fs::create_directories(save.parent_path(), ec);
    // A second is allowed for: a virus scanner may look at the file for a moment, and a game that restarts itself has only just let go of it.
    for (int tries = 0; tries < 10; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(100));
#ifdef _WIN32
        handle_ = reinterpret_cast<s64>(CreateFileW(file_.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (held() || GetLastError() != ERROR_SHARING_VIOLATION) return;
#else
        const int file = ::open(file_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file < 0) return;
        if (::flock(file, LOCK_EX | LOCK_NB) == 0) {
            handle_ = file;
            return;
        }
        const bool taken = errno == EWOULDBLOCK;
        ::close(file);
        if (!taken) return;
#endif
    }
    fail("the game is already running with this save ({}). Two games at a time would undo each other's progress: close the other one first (it may be minimised or paused).", display(save));
}

void SaveLock::release() {
    if (!held()) return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(handle_));   // which removes the file
#else
    ::unlink(file_.c_str());
    ::close(static_cast<int>(handle_));
#endif
    handle_ = kNone;
}

void save_write_atomic(const fs::path& file, const std::vector<u8>& image) {
    if (image.size() != kSaveBytes) fail("cannot replace {} with a {}-byte save", display(file), image.size());
    write_atomic(file, image);
}

namespace {

void write_atomic(const fs::path& file, const std::vector<u8>& bytes) {
    std::error_code ec;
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
        bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() && std::fflush(f) == 0;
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

}  // namespace

SaveWriter::SaveWriter(fs::path file, u32 first_backoff_ms, u32 max_backoff_ms, u32 finish_ms)
    : file_(std::move(file)), first_backoff_ms_(first_backoff_ms), max_backoff_ms_(max_backoff_ms), finish_ms_(finish_ms) {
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

// The writer's thread: writes each image handed over; a failed write is kept and tried again after a backoff (500 ms, 1 s, 2 s ... 10 s) until it works, and a newer image replaces it. Once the
// writer is told to end, the retries come quickly and for finish_ms_ only; an image that is still not written then goes to a file of its own. The messages go to stderr from this thread (never the
// emulation thread's), and failure_text() lets the window show the failure until a write succeeds.
void SaveWriter::run() {
    using Clock = std::chrono::steady_clock;
    constexpr u32 kEndingBackoffMs = 100;
    u32 backoff = first_backoff_ms_;
    bool ending = false;
    Clock::time_point give_up;
    for (;;) {
        {
            std::unique_lock lock(lock_);
            if (!have_retry_) cv_.wait(lock, [&] { return have_pending_ || stop_; });
            else cv_.wait_for(lock, std::chrono::milliseconds(ending ? kEndingBackoffMs : backoff), [&] { return have_pending_ || (stop_ && !ending); });
            if (stop_ && !ending) ending = true, give_up = Clock::now() + std::chrono::milliseconds(finish_ms_);
            if (have_pending_) {
                std::swap(pending_, spare_);   // a newer image replaces one that failed
                have_pending_ = false;
                have_retry_ = false;
            } else if (!have_retry_) {
                return;   // ending, nothing left to write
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
            const std::string text = e.what();
            const bool last = ending && Clock::now() >= give_up;
            u32 next = 0;
            {
                std::lock_guard lock(lock_);
                ++stats_.failures;
                stats_.failing = true;
                stats_.last_error = text;
                have_retry_ = !last;
                next = stop_ ? kEndingBackoffMs : backoff;
            }
            if (last) return keep_unwritten(image, text);
            std::println(stderr, "save: NOT written: {} (trying again in {} ms)", text, next);
            backoff = std::min(backoff * 2, max_backoff_ms_);
        }
    }
}

// The save cannot be written and the game is over: its last image goes beside it under a name of its own (x.unsaved.sav for x.sav), where the player can import it from.
void SaveWriter::keep_unwritten(const std::vector<u8>& image, const std::string& why) {
    try {
        fs::path copy = file_;
        copy = free_name(copy.replace_extension(), ".unsaved" + file_.extension().string());
        save_write_atomic(copy, image);
        std::println(stderr, "save: NOT written: {}; what the game saved last is in {}", why, display(copy));
        std::lock_guard lock(lock_);
        stats_.kept_as = copy;
    } catch (const std::exception& e) {
        std::println(stderr, "save: NOT written: {}; and no copy of it could be kept: {}", why, e.what());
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
