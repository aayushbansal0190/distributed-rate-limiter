#include "kvstore_storage.h"

bool KvstoreStorage::update(const std::string& key, const UpdateFn& fn) {
    // GET ... compute ... SET. The gap between the two round trips is the
    // race window: another node's GET can land inside it and neither node
    // sees the other's increment. Kept exactly this readable — this function
    // is the "before" picture in the before/after measurement.
    std::string old;
    bool exists = false;
    if (!client_.get(key, old, exists)) return false;
    std::string next = fn(old, exists);
    return client_.set(key, next);
}

bool KvstoreStorage::get(const std::string& key, std::string& out, bool& found) {
    return client_.get(key, out, found);
}
