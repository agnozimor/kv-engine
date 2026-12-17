#include "kv/log_writer.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <utility>

namespace kv {
namespace {

[[noreturn]] void throw_errno(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}

}  // namespace

void sync_parent_directory(const std::filesystem::path& path) {
    const std::filesystem::path parent = path.parent_path();
    const int fd =
        ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        throw_errno("kv: open log directory");
    }
    const int err = ::fsync(fd) != 0 ? errno : 0;
    ::close(fd);
    if (err != 0) {
        throw std::system_error(err, std::generic_category(), "kv: fsync log directory");
    }
}

LogWriter::LogWriter(const std::filesystem::path& path, FlushPolicy policy) : policy_(policy) {
    // O_APPEND: every write() goes to the current end of file.
    // O_CLOEXEC: a fork+exec'd child does not inherit the descriptor.
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd_ < 0) {
        throw_errno("kv: open log");
    }
    struct stat st{};
    if (::fstat(fd_, &st) != 0) {
        const int err = errno;
        close();
        throw std::system_error(err, std::generic_category(), "kv: stat log");
    }
    size_ = static_cast<std::uint64_t>(st.st_size);
}

LogWriter::~LogWriter() {
    try {
        flush();
    } catch (...) {  // NOLINT(bugprone-empty-catch): destructors must not throw
    }
    close();
}

LogWriter::LogWriter(LogWriter&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      policy_(other.policy_),
      buf_(std::move(other.buf_)),
      size_(other.size_) {}

LogWriter& LogWriter::operator=(LogWriter&& other) noexcept {
    if (this != &other) {
        try {
            flush();
        } catch (...) {  // NOLINT(bugprone-empty-catch)
        }
        close();
        fd_ = std::exchange(other.fd_, -1);
        policy_ = other.policy_;
        buf_ = std::move(other.buf_);
        size_ = other.size_;
    }
    return *this;
}

void LogWriter::append(RecordType type, std::string_view key, std::string_view value) {
    const std::size_t before = buf_.size();
    encode_into(buf_, type, key, value);
    size_ += buf_.size() - before;
    switch (policy_) {
        case FlushPolicy::None:
            if (buf_.size() >= kBufferLimit) {
                flush();
            }
            break;
        case FlushPolicy::Flush:
            flush();
            break;
        case FlushPolicy::Fsync:
            sync();
            break;
    }
}

void LogWriter::flush() {
    // write() may write fewer bytes than asked (a "short write") or be
    // interrupted by a signal (EINTR); loop until the buffer is drained.
    std::size_t off = 0;
    while (off < buf_.size()) {
        const ssize_t n = ::write(fd_, buf_.data() + off, buf_.size() - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            buf_.erase(0, off);  // keep what wasn't written, so a retry is possible
            throw_errno("kv: write log");
        }
        off += static_cast<std::size_t>(n);
    }
    buf_.clear();
}

void LogWriter::sync() {
    flush();
    sync_written();
}

void LogWriter::sync_written() const {
    // fdatasync skips metadata that isn't needed to read the data back
    // (such as mtime), but does persist a size change from appending.
    if (::fdatasync(fd_) != 0) {
        throw_errno("kv: fdatasync log");
    }
}

void LogWriter::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

}  // namespace kv
