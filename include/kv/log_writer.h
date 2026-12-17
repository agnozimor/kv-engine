#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "kv/log_format.h"

namespace kv {

// When an append reaches the disk:
//   None   bytes stay in this process's buffer until it fills (or flush()/
//          sync()/destruction). Lost if the process is killed.
//   Flush  each append is write()n to the OS: it sits in the kernel page
//          cache, so it survives the process being killed, not a power cut.
//   Fsync  each append is write()n and then fdatasync()ed: survives power loss.
enum class FlushPolicy { None, Flush, Fsync };

// fsyncs the directory containing `path`. Creating or renaming a file changes
// the directory, which is a separate thing to make durable: fsyncing only the
// file can leave it without a name after power loss.
void sync_parent_directory(const std::filesystem::path& path);

// Appends encoded records to a log file. Not thread-safe: the engine
// serializes calls with its log mutex.
// I/O errors throw std::system_error carrying errno.
class LogWriter {
public:
    // Opens (creating if needed) `path` for appending. Existing contents are kept.
    LogWriter(const std::filesystem::path& path, FlushPolicy policy);
    ~LogWriter();  // flushes the buffer; errors are swallowed (call sync() to see them)

    LogWriter(const LogWriter&) = delete;
    LogWriter& operator=(const LogWriter&) = delete;
    LogWriter(LogWriter&& other) noexcept;
    LogWriter& operator=(LogWriter&& other) noexcept;

    void append(RecordType type, std::string_view key, std::string_view value);

    // Hands buffered bytes to the OS (write()).
    void flush();
    // flush() plus fdatasync(): everything appended so far survives power loss.
    void sync();

    // fdatasync() only: makes durable what flush() already handed to the OS.
    // Unlike the other members it may run concurrently with append() on
    // another thread, since it only reads the descriptor (which never changes
    // while the writer is alive). Lets the Periodic flusher sync without
    // holding the log lock.
    void sync_written() const;

    // Bytes appended over the file's lifetime, buffered ones included.
    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }
    [[nodiscard]] FlushPolicy policy() const noexcept { return policy_; }
    // Applies from the next append on.
    void set_policy(FlushPolicy policy) noexcept { policy_ = policy; }

private:
    static constexpr std::size_t kBufferLimit = 64 * 1024;

    void close() noexcept;

    int fd_ = -1;
    FlushPolicy policy_;
    std::string buf_;
    std::uint64_t size_ = 0;
};

}  // namespace kv
