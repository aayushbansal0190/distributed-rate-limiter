#include "sliding_counter.h"

#include "state_codec.h"

SlidingWindowCounterLimiter::SlidingWindowCounterLimiter(IStorage& storage,
                                                         Clock& clock,
                                                         long long limit,
                                                         long long window_ms)
    : storage_(storage), clock_(clock), limit_(limit), window_ms_(window_ms) {}

Decision SlidingWindowCounterLimiter::allow(const std::string& key) {
    Decision d;
    bool ok = storage_.update(key, [&](const std::string& old, bool exists) {
        long long now = clock_.now_ms();
        long long ws = now - now % window_ms_;  // same aligned identity as fixed window

        long long cur = 0, prev = 0;
        std::vector<long long> f;
        if (exists && parse_ll_fields(old, f) && f.size() == 3) {
            if (f[0] == ws) {
                cur = f[1];
                prev = f[2];
            } else if (f[0] == ws - window_ms_) {
                prev = f[1];  // one window rolled by: current becomes previous
            }
            // Older than one window: both counters are stale — start cold.
        }

        // Weighted estimate, in integer MILLI-counts to stay float-free (the
        // same dodge as the token bucket): the trailing window still overlaps
        // the previous fixed window for (window_ms - elapsed) of its span.
        long long elapsed = now - ws;
        long long weighted_milli =
            prev * 1000 * (window_ms_ - elapsed) / window_ms_ + cur * 1000;

        if (weighted_milli + 1000 <= limit_ * 1000) {  // would this request still fit?
            cur++;
            d.allowed = true;
            long long left = (limit_ * 1000 - weighted_milli) / 1000 - 1;
            d.remaining = left > 0 ? left : 0;
        } else {
            d.allowed = false;
            d.remaining = 0;
            // How long until the previous window's weight decays enough to
            // fit one request? Solve for elapsed' in the estimate, cap at
            // the window edge (where prev's influence hits zero).
            long long wait;
            if (prev > 0) {
                // need: prev*(window - e')/window + cur + 1 <= limit
                long long need = (limit_ - cur - 1);
                if (need < 0) need = 0;
                long long e_needed = window_ms_ - need * window_ms_ / prev;
                wait = e_needed - elapsed;
                long long to_edge = window_ms_ - elapsed;
                if (wait > to_edge) wait = to_edge;
            } else {
                wait = window_ms_ - elapsed;  // cur alone is over: next window
            }
            d.retry_after_ms = wait > 0 ? wait : 1;
        }
        return join_ll_fields({ws, cur, prev});
    });
    if (!ok) d = Decision{false, 0, 0, /*backend_ok=*/false};
    return d;
}
