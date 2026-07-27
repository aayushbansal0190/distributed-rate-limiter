#pragma once

#include <string>

// What a request "is", as far as limiting cares: who sent it, from where.
// The service's wire protocol fills this in; tests build it directly.
struct Request {
    std::string user;
    std::string ip;
};

// Request -> limiter key. Its own class (not an inline ternary in the
// service loop) because the key IS the policy: per-user means one user can't
// starve another, per-IP means one NAT'd office shares a bucket, composite
// means "this user from this address" — and the choice must be swappable by
// config without touching any algorithm. Prefixes keep the modes from
// colliding in shared storage ("u:alice" can never equal "ip:alice").
class KeyExtractor {
public:
    enum class Mode { PerUser, PerIp, Composite };

    explicit KeyExtractor(Mode mode) : mode_(mode) {}

    std::string key(const Request& r) const {
        switch (mode_) {
            case Mode::PerUser:  return "u:" + r.user;
            case Mode::PerIp:    return "ip:" + r.ip;
            case Mode::Composite:
            default:             return "u:" + r.user + ":ip:" + r.ip;
        }
    }

private:
    Mode mode_;
};
