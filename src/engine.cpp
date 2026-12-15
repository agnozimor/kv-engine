#include "kv/engine.h"

namespace kv {

void Engine::put(std::string_view key, std::string_view value) {
    map_.insert_or_assign(std::string(key), std::string(value));
}

std::optional<std::string> Engine::get(std::string_view key) const {
    // Temporary std::string for lookup; Day 2's HashTable will look up by view.
    auto it = map_.find(std::string(key));
    if (it == map_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool Engine::remove(std::string_view key) { return map_.erase(std::string(key)) > 0; }

std::size_t Engine::size() const noexcept { return map_.size(); }

}  // namespace kv
