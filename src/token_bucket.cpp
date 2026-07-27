#include "token_bucket.h"

#include "state_codec.h"

TokenBucketLimiter::TokenBucketLimiter(IStorage& storage, Clock& clock,
                                       long long capacity, long long refill_per_sec)
    : storage_(storage), clock_(clock), capacity_(capacity),
      refill_per_sec_(refill_per_sec) {}

Decision TokenBucketLimiter::allow(const std::string& key) {
    Decision d;
    bool ok = storage_.update(key, [&](const std::string& old, bool exists) {
        long long now = clock_.now_ms();
        long long milli = capacity_ * 1000;  // a new key starts with a full bucket
        long long last = now;

        std::vector<long long> f;
        if (exists && parse_ll_fields(old, f) && f.size() == 2) {
            milli = f[0];
            last = f[1];
        }

        // Lazy refill. refill_per_sec tokens/sec == refill_per_sec
        // milli-tokens/ms, so the arithmetic is exact integer math.
        long long elapsed = now - last;
        if (elapsed < 0) elapsed = 0;  // wall clock jumped back (NTP): don't
                                       // mint negative refill, just hold still
        milli += elapsed * refill_per_sec_;
        if (milli > capacity_ * 1000) milli = capacity_ * 1000;  // bucket never overfills

        if (milli >= 1000) {
            milli -= 1000;
            d.allowed = true;
        } else {
            d.allowed = false;
            // Time until the missing fraction of a token exists, rounded UP —
            // "retry this early" must never be a lie.
            d.retry_after_ms = refill_per_sec_ > 0
                                   ? (1000 - milli + refill_per_sec_ - 1) / refill_per_sec_
                                   : -1;  // never refills: no honest retry hint
        }
        d.remaining = milli / 1000;
        return join_ll_fields({milli, now});
    });
    if (!ok) d = Decision{false, 0, 0, /*backend_ok=*/false};
    return d;
}
