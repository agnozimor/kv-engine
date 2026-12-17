#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>

#include "kv/log_format.h"

namespace kv {

struct RecoveryStats {
    std::uint64_t records_applied = 0;
    std::uint64_t bytes_kept = 0;       // file size after recovery
    std::uint64_t bytes_truncated = 0;  // torn/corrupt tail that was cut off
    std::chrono::microseconds duration{0};
};

// Replays the log at `path`, passing each record to `apply` in file order. Stops at the first
// record that is short or fails its CRC, and truncates the file to the end of
// the last good record (then fsyncs it), so new appends follow valid data.
// A missing file counts as empty. Throws std::system_error on I/O errors.
RecoveryStats recover(const std::filesystem::path& path,
                      const std::function<void(Record&&)>& apply);

}  // namespace kv
