#include "kv/engine.h"

#include <utility>

namespace kv {

void Engine::put(std::string_view key, std::string_view value) {
    // Build the owned copy before taking the lock, so the allocation and
    // memcpy don't lengthen the critical section; the table then moves it in.
    std::string owned(value);
    std::lock_guard lock(mu_);
    table_.put(key, std::move(owned));
}

std::optional<std::string> Engine::get(std::string_view key) const {
    std::lock_guard lock(mu_);
    if (const std::string* v = table_.get(key)) {
        return *v;  // copy while locked; the pointer is unsafe once we unlock
    }
    return std::nullopt;
}

bool Engine::remove(std::string_view key) {
    std::lock_guard lock(mu_);
    return table_.erase(key);
}

std::size_t Engine::size() const {
    std::lock_guard lock(mu_);
    return table_.size();
}

}  // namespace kv
