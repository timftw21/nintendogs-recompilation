#pragma once
// The backup save (DESIGN.txt section 3): the raw 256 KiB flash image in data/user/save/, compatible with flash-cart and emulator .sav files. It loads at start; it is written whenever
// the game finishes a write or erase sequence, never in the middle of one, and never on the emulation thread: the emulation thread hands a copy of the image to this writer, which writes a
// temporary file beside the save and moves it over the save (atomically), so a crash or a power cut leaves the old or the new image whole.

#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

class Machine;

inline constexpr u32 kSaveBytes = 256 * 1024;

// Reads a .sav and checks it is a backup image of this game's flash (exactly 256 KiB); fails naming what is wrong. A missing file gives an erased chip (all FFh).
std::vector<u8> save_load(const std::filesystem::path& file, bool must_exist);
// Writes `image` to `file` atomically (a temporary file in the same folder, flushed, then moved over `file`).
void save_write_atomic(const std::filesystem::path& file, const std::vector<u8>& image);
// The overlay's import (run after the game has stopped and its writer has finished): `from` is checked as save_load does, the save in use is copied to a backup beside it, and `from` replaces it
// atomically. Returns the backup: `to`.bak, or `to`.<date>-<time>.bak when that exists, because it can be the only copy of a save an earlier import replaced (empty when there was no save to keep).
// Fails naming what is wrong, leaving `to` and every backup as they were.
std::filesystem::path save_import(const std::filesystem::path& from, const std::filesystem::path& to);

// One running game to a save: each writes its whole image, so a second one would undo the first's progress. The lock is a file beside the save (<save>.lock) that is open without sharing for as long
// as the game runs; the system closes and removes it however the process ends. It is taken before the save is read.
class SaveLock {
public:
    explicit SaveLock(const std::filesystem::path& save);   // a Failure for the player when a running game holds it; where no such file can be made (a read-only folder) the game plays without
    ~SaveLock() { release(); }
    SaveLock(const SaveLock&) = delete;
    SaveLock& operator=(const SaveLock&) = delete;
    void release();
    bool held() const { return handle_ != kNone; }

private:
    static constexpr s64 kNone = -1;   // INVALID_HANDLE_VALUE, or no file descriptor
    s64 handle_ = kNone;
    std::filesystem::path file_;
};

class SaveWriter {
public:
    // `first_backoff_ms`: after a failed write the next attempt comes this long after, then twice as long each time up to `max_backoff_ms`. When the writer ends, a write that fails is tried
    // again for `finish_ms` more: long enough for a virus scanner or a backup program to let go of the file, short enough for a game that is closing.
    explicit SaveWriter(std::filesystem::path file, u32 first_backoff_ms = 500, u32 max_backoff_ms = 10000, u32 finish_ms = 3000);
    ~SaveWriter();   // writes what is pending, then ends the thread
    SaveWriter(const SaveWriter&) = delete;
    SaveWriter& operator=(const SaveWriter&) = delete;
    // Hands over a copy of the image to write (the newest pending one wins: writing more often than the disk keeps up with loses nothing that matters). Returns at once.
    void request(const std::vector<u8>& image);
    // The emulation thread's check, at each VBlank: when the game has finished a write or erase sequence since the last handover, hands the image over.
    void poll(Machine& m, bool final = false);
    struct Stats {
        u64 requests = 0, writes = 0, failures = 0, retries = 0;
        bool failing = false;   // the newest image is not on disk: the last attempt failed and a retry is waiting
        std::string last_error;
        std::filesystem::path kept_as;   // the writer ended with the image unwritten: the copy of it that it left beside the save (empty: not even that could be written)
    };
    Stats stats() const;
    // For the player: empty while the save is fine, else a sentence naming the file and the error (shown in the window until a write succeeds).
    std::string failure_text() const;
    // Ends the writer and joins its thread: what is pending (or a failed image) is written, and when that cannot be done in time it is left beside the save under another name. Returns the
    // final stats. The destructor does the same.
    Stats finish();

private:
    void run();
    void keep_unwritten(const std::vector<u8>& image, const std::string& why);
    std::filesystem::path file_;
    mutable std::mutex lock_;
    std::condition_variable cv_;
    std::vector<u8> pending_, spare_;   // both reserved up front: a handover on the emulation thread allocates nothing
    bool have_pending_ = false, stop_ = false, have_retry_ = false;   // have_retry_: spare_ holds an image whose write failed
    u32 first_backoff_ms_ = 500, max_backoff_ms_ = 10000, finish_ms_ = 3000;
    Stats stats_;
    std::thread thread_;
};

}  // namespace ndogs
