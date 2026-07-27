#include "memory_storage.h"

bool InMemoryStorage::update(const std::string& key, const UpdateFn& fn) {
    // The whole read-modify-write happens under the lock — this is the
    // atomicity every algorithm leans on for its exactness guarantee.
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(key);
    bool exists = it != map_.end();
    std::string next = fn(exists ? it->second : std::string(), exists);
    map_[key] = std::move(next);
    return true;  // local memory cannot "fail" the way a network backend can
}

bool InMemoryStorage::get(const std::string& key, std::string& out, bool& found) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(key);
    found = it != map_.end();
    if (found) out = it->second;
    return true;
}
