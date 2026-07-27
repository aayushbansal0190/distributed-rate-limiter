#pragma once

#include <functional>
#include <string>

// Where limiter STATE lives — the seam that Phase 2 swaps from a local hash
// map to kvstore. State is an opaque string; each algorithm owns its own
// serialization (the storage layer must not know what a token bucket is).
//
// The load-bearing method is update(): an atomic read-modify-write of one
// key's state, because every algorithm's hot path is exactly that shape
// (read state, decide, write state). HOW atomic it really is depends on the
// implementation — and that gap is this project's central story:
//   - InMemoryStorage runs fn under a mutex: atomic across every thread in
//     THIS process. A single-node limit holds exactly.
//   - KvstoreStorage (naive, Phase 2) does GET / fn / SET over the network:
//     two nodes can interleave and lose updates. The limit leaks — measured,
//     then fixed by moving the read-modify-write INTO kvstore (Phase 3).
class IStorage {
public:
    virtual ~IStorage() = default;

    // fn maps (old_state, exists) -> new_state. Called exactly once.
    // Returns false only on backend failure (network down); fn's result is
    // then NOT stored and the caller must apply its failure policy.
    using UpdateFn = std::function<std::string(const std::string& old_state, bool exists)>;
    virtual bool update(const std::string& key, const UpdateFn& fn) = 0;

    // Read-only peek, for tests and introspection. false = backend failure;
    // an absent key is success with found=false.
    virtual bool get(const std::string& key, std::string& out, bool& found) = 0;
};
