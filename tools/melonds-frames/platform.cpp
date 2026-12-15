// The platform layer melonDS's core calls out to (src/Platform.h in melonDS 1.1): files, threads, time and logging are real; everything else (wireless, camera, microphone, AAC, add-ons,
// dynamic libraries) is absent, which a headless DS-mode run of a retail cartridge never needs. The microphone delivers nothing: a scene that needs it is not part of the reference set.
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <thread>

#include "Platform.h"

namespace melonDS::Platform {

struct FileHandle {
    FILE* file = nullptr;
};

struct Thread {
    std::thread thread;
};

struct Semaphore {
    std::mutex mutex;
    std::condition_variable condition;
    int count = 0;
};

struct Mutex {
    std::mutex mutex;
};

static bool g_verbose = false;
static StopReason g_stop = StopReason::Unknown;
static bool g_stopped = false;

void set_verbose(bool verbose) { g_verbose = verbose; }
bool stop_requested(StopReason& reason) {
    reason = g_stop;
    return g_stopped;
}

void SignalStop(StopReason reason, void*) {
    g_stopped = true;
    g_stop = reason;
}

std::string GetLocalFilePath(const std::string& filename) { return filename; }

static const char* mode_string(FileMode mode) {
    const bool read = (mode & FileMode::Read) != 0, write = (mode & FileMode::Write) != 0;
    if (mode & FileMode::Append) return "ab";
    if (write && read) return (mode & FileMode::Preserve) ? "r+b" : "w+b";
    if (write) return (mode & FileMode::Preserve) ? "r+b" : "wb";
    return "rb";
}

FileHandle* OpenFile(const std::string& path, FileMode mode) {
    FILE* f = std::fopen(path.c_str(), mode_string(mode));
    if (!f) return nullptr;
    return new FileHandle{f};
}
FileHandle* OpenLocalFile(const std::string& path, FileMode mode) { return OpenFile(path, mode); }
bool FileExists(const std::string& name) { return std::filesystem::exists(name); }
bool LocalFileExists(const std::string& name) { return FileExists(name); }
bool CheckFileWritable(const std::string&) { return true; }
bool CheckLocalFileWritable(const std::string&) { return true; }
bool CloseFile(FileHandle* file) {
    if (!file) return false;
    std::fclose(file->file);
    delete file;
    return true;
}
bool IsEndOfFile(FileHandle* file) { return std::feof(file->file) != 0; }
bool FileReadLine(char* str, int count, FileHandle* file) { return std::fgets(str, count, file->file) != nullptr; }
u64 FilePosition(FileHandle* file) { return static_cast<u64>(std::ftell(file->file)); }
bool FileSeek(FileHandle* file, s64 offset, FileSeekOrigin origin) {
    const int whence = origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END;
    return std::fseek(file->file, static_cast<long>(offset), whence) == 0;
}
void FileRewind(FileHandle* file) { std::rewind(file->file); }
u64 FileRead(void* data, u64 size, u64 count, FileHandle* file) { return std::fread(data, size, count, file->file); }
bool FileFlush(FileHandle* file) { return std::fflush(file->file) == 0; }
u64 FileWrite(const void* data, u64 size, u64 count, FileHandle* file) { return std::fwrite(data, size, count, file->file); }
u64 FileWriteFormatted(FileHandle* file, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int n = std::vfprintf(file->file, fmt, args);
    va_end(args);
    return n < 0 ? 0 : static_cast<u64>(n);
}
u64 FileLength(FileHandle* file) {
    const long here = std::ftell(file->file);
    std::fseek(file->file, 0, SEEK_END);
    const long end = std::ftell(file->file);
    std::fseek(file->file, here, SEEK_SET);
    return static_cast<u64>(end);
}

void Log(LogLevel level, const char* fmt, ...) {
    if (level < LogLevel::Warn && !g_verbose) return;
    va_list args;
    va_start(args, fmt);
    std::fputs(level == LogLevel::Error ? "melonDS error: " : level == LogLevel::Warn ? "melonDS warning: " : "melonDS: ", stderr);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
}

Thread* Thread_Create(std::function<void()> func) { return new Thread{std::thread(std::move(func))}; }
void Thread_Free(Thread* thread) {
    if (thread->thread.joinable()) thread->thread.join();
    delete thread;
}
void Thread_Wait(Thread* thread) {
    if (thread->thread.joinable()) thread->thread.join();
}

Semaphore* Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore* sema) { delete sema; }
void Semaphore_Reset(Semaphore* sema) {
    std::lock_guard lock(sema->mutex);
    sema->count = 0;
}
void Semaphore_Wait(Semaphore* sema) {
    std::unique_lock lock(sema->mutex);
    sema->condition.wait(lock, [&] { return sema->count > 0; });
    --sema->count;
}
bool Semaphore_TryWait(Semaphore* sema, int timeout_ms) {
    std::unique_lock lock(sema->mutex);
    if (!sema->condition.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return sema->count > 0; })) return false;
    --sema->count;
    return true;
}
void Semaphore_Post(Semaphore* sema, int count) {
    {
        std::lock_guard lock(sema->mutex);
        sema->count += count;
    }
    sema->condition.notify_all();
}

Mutex* Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex* mutex) { delete mutex; }
void Mutex_Lock(Mutex* mutex) { mutex->mutex.lock(); }
void Mutex_Unlock(Mutex* mutex) { mutex->mutex.unlock(); }
bool Mutex_TryLock(Mutex* mutex) { return mutex->mutex.try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }
u64 GetMSCount() { return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
u64 GetUSCount() { return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

// The save and the firmware are never written back: the harness runs from a blank save and a synthesised firmware every time.
void WriteNDSSave(const u8*, u32, u32, u32, void*) {}
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}
void WriteDateTime(int, int, int, int, int, int, void*) {}

// Wireless: an empty radio environment.
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }

// DSi-only hardware and add-ons: none.
void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32*, int, int, bool, void*) {}
void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16*, int, void*) { return 0; }
AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }
bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0.0f; }
DynamicLibrary* DynamicLibrary_Load(const char*) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary*) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary*, const char*) { return nullptr; }

}  // namespace melonDS::Platform
