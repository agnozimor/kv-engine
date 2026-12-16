#include "kv/recovery.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <system_error>

#include "kv/log_format.h"

namespace kv {
namespace {

[[noreturn]] void throw_errno(int err, const char* what) {
    throw std::system_error(err, std::generic_category(), what);
}

// Owns a file descriptor so every early return/throw closes it.
struct Fd {
    int fd;
    ~Fd() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
};

std::string read_all(int fd) {
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        throw_errno(errno, "kv: stat log");
    }
    std::string buf(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t off = 0;
    while (off < buf.size()) {
        const ssize_t n = ::read(fd, buf.data() + off, buf.size() - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw_errno(errno, "kv: read log");
        }
        if (n == 0) {
            break;  // file shrank while reading; treat the rest as missing
        }
        off += static_cast<std::size_t>(n);
    }
    buf.resize(off);
    return buf;
}

}  // namespace

RecoveryStats recover(const std::filesystem::path& path, HashTable& table) {
    const auto start = std::chrono::steady_clock::now();
    RecoveryStats stats;

    Fd f{::open(path.c_str(), O_RDWR | O_CLOEXEC)};
    if (f.fd < 0) {
        if (errno == ENOENT) {
            return stats;  // first open: LogWriter will create the file
        }
        throw_errno(errno, "kv: open log for recovery");
    }

    // The whole log is read into memory: simple, and fine at this project's
    // sizes (1M records ~ 120 MB). A larger engine would stream it.
    const std::string data = read_all(f.fd);
    const std::string_view rest(data);
    std::size_t off = 0;
    while (off < rest.size()) {
        auto rec = decode(rest.substr(off));
        if (!rec) {
            break;  // torn or corrupt: nothing after this point is trusted
        }
        // Measure before applying: the value is moved into the table below.
        const std::size_t rec_size = encoded_size(*rec);
        if (rec->type == RecordType::Put) {
            table.put(rec->key, std::move(rec->value));
        } else {
            table.erase(rec->key);
        }
        off += rec_size;
        ++stats.records_applied;
    }

    stats.bytes_kept = off;
    stats.bytes_truncated = data.size() - off;
    if (stats.bytes_truncated > 0) {
        // Cut the bad tail off and make the cut durable, so a later crash
        // can't resurrect it and new records are never appended after junk.
        if (::ftruncate(f.fd, static_cast<off_t>(off)) != 0) {
            throw_errno(errno, "kv: truncate log");
        }
        if (::fsync(f.fd) != 0) {
            throw_errno(errno, "kv: fsync log");
        }
    }
    stats.duration = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);
    return stats;
}

}  // namespace kv
