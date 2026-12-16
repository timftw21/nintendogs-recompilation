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

class SaveWriter {
public:
    explicit SaveWriter(std::filesystem::path file);
    ~SaveWriter();   // writes what is pending, then ends the thread
    SaveWriter(const SaveWriter&) = delete;
    SaveWriter& operator=(const SaveWriter&) = delete;
    // Hands over a copy of the image to write (the newest pending one wins: writing more often than the disk keeps up with loses nothing that matters). Returns at once.
    void request(const std::vector<u8>& image);
    // The emulation thread's check, at each VBlank: when the game has finished a write or erase sequence since the last handover, hands the image over.
    void poll(Machine& m);
    struct Stats {
        u64 requests = 0, writes = 0, failures = 0;
        std::string last_error;
    };
    Stats stats() const;

private:
    void run();
    std::filesystem::path file_;
    mutable std::mutex lock_;
    std::condition_variable cv_;
    std::vector<u8> pending_, spare_;   // both reserved up front: a handover on the emulation thread allocates nothing
    bool have_pending_ = false, stop_ = false;
    Stats stats_;
    std::thread thread_;
};

}  // namespace ndogs
