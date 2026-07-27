#pragma once

#include "kv_client.h"
#include "storage.h"

// The NAIVE distributed backend — Phase 2's deliberate mistake, kept forever.
//
// It "implements" IStorage's atomic read-modify-write as GET / fn / SET over
// the network. Within one node that's fine (each node serializes its own
// calls); across nodes it is a textbook lost update: nodes A and B both GET
// count=9, both decide 9 < 10, both SET 10 — the limit admitted 11. No
// crash, no error, just a limit that leaks under exactly the load a rate
// limiter exists for. test_race_naive reproduces this on a real kvstore and
// MEASURES the over-admission; Phase 3 fixes it by moving the
// read-modify-write inside kvstore, where the single-threaded event loop
// makes it atomic for free.
class KvstoreStorage : public IStorage {
public:
    // Non-owning: the client's connection lifetime (and reconnect policy)
    // belongs to whoever built the object graph.
    explicit KvstoreStorage(KvClient& client) : client_(client) {}

    bool update(const std::string& key, const UpdateFn& fn) override;
    bool get(const std::string& key, std::string& out, bool& found) override;

private:
    KvClient& client_;
};
