#pragma once

#include <mutex>
#include <string>
#include <unordered_map>

#include "storage.h"

// Hash map + mutex — the portfolio's first DELIBERATE shared-mutable-state
// multithreading. One coarse mutex over the whole map, not per-key locks:
// limiterd's hot path holds the lock for a handful of arithmetic ops, so
// contention is microscopic, and one lock is provably deadlock-free. (If
// profiling ever disagrees: shard the map by key hash, N mutexes — same
// interface, invisible to every algorithm.)
class InMemoryStorage : public IStorage {
public:
    bool update(const std::string& key, const UpdateFn& fn) override;
    bool get(const std::string& key, std::string& out, bool& found) override;

private:
    std::mutex mu_;
    std::unordered_map<std::string, std::string> map_;
};
