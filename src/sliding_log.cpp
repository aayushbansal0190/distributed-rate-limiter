#include "sliding_log.h"

#include "state_codec.h"

SlidingWindowLogLimiter::SlidingWindowLogLimiter(IStorage& storage, Clock& clock,
                                                 long long limit, long long window_ms)
    : storage_(storage), clock_(clock), limit_(limit), window_ms_(window_ms) {}

Decision SlidingWindowLogLimiter::allow(const std::string& key) {
    Decision d;
    bool ok = storage_.update(key, [&](const std::string& old, bool exists) {
        long long now = clock_.now_ms();

        std::vector<long long> log;
        if (!exists || !parse_ll_fields(old, log)) log.clear();

        // Prune everything that has slid out of the trailing window. A
        // timestamp at exactly now - window_ms is OUT: the window is
        // half-open (now - window_ms, now], so an admission "expires" the
        // moment a full window has passed since it.
        std::vector<long long> live;
        live.reserve(log.size());
        for (long long t : log) {
            if (t > now - window_ms_) live.push_back(t);
        }

        if ((long long)live.size() < limit_) {
            live.push_back(now);
            d.allowed = true;
            d.remaining = limit_ - (long long)live.size();
        } else {
            d.allowed = false;
            d.remaining = 0;
            // A slot opens when the OLDEST live admission slides out. The log
            // is kept ascending, so that's live.front(). Never report 0 —
            // "retry now" on a DENY is a contradiction.
            long long wait = live.front() + window_ms_ - now;
            d.retry_after_ms = wait > 0 ? wait : 1;
        }
        return join_ll_fields(live);
    });
    if (!ok) d = Decision{false, 0, 0, /*backend_ok=*/false};
    return d;
}
