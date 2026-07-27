#pragma once

#include <cctype>
#include <climits>
#include <string>
#include <vector>

// Every algorithm's state serializes to space-separated integers ("tokens
// last_ms", "window_start count", a timestamp log...). One shared codec,
// strict like kvstore's parse_int_arg: garbage state (a key someone SET by
// hand, a partial write) must be DETECTED, not read as zeros — algorithms
// treat a failed parse as "state absent" and start that key fresh, which is
// the only self-healing option an opaque-string contract allows.

inline bool parse_ll_fields(const std::string& s, std::vector<long long>& out) {
    out.clear();
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') i++;
        if (i >= s.size()) break;
        bool neg = false;
        if (s[i] == '-') {
            neg = true;
            if (++i >= s.size()) return false;
        }
        if (!isdigit((unsigned char)s[i])) return false;
        long long v = 0;
        for (; i < s.size() && s[i] != ' '; i++) {
            if (!isdigit((unsigned char)s[i])) return false;
            int d = s[i] - '0';
            if (v > (LLONG_MAX - d) / 10) return false;
            v = v * 10 + d;
        }
        out.push_back(neg ? -v : v);
    }
    return !out.empty();
}

inline std::string join_ll_fields(const std::vector<long long>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) out += ' ';
        out += std::to_string(v[i]);
    }
    return out;
}
