#include "fixed_window.h"

#include "state_codec.h"

FixedWindowLimiter::FixedWindowLimiter(IStorage& storage, Clock& clock,
                                       long long limit, long long window_ms)
    : storage_(storage), clock_(clock), limit_(limit), window_ms_(window_ms) {}

Decision FixedWindowLimiter::allow(const std::string& key) {
    Decision d;
    bool ok = storage_.update(key, [&](const std::string& old, bool exists) {
        long long now = clock_.now_ms();
        long long ws = now - now % window_ms_;  // aligned window identity

        long long count = 0;
        std::vector<long long> f;
        if (exists && parse_ll_fields(old, f) && f.size() == 2 && f[0] == ws) {
            count = f[1];  // same window: keep counting. Any other window
                           // (older OR newer) simply starts fresh at ws.
        }

        if (count < limit_) {
            count++;
            d.allowed = true;
            d.remaining = limit_ - count;
        } else {
            d.allowed = false;
            d.remaining = 0;
            d.retry_after_ms = ws + window_ms_ - now;  // the reset is a hard edge
        }
        return join_ll_fields({ws, count});
    });
    if (!ok) d = Decision{false, 0, 0, /*backend_ok=*/false};
    return d;
}
