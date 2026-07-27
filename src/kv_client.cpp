#include "kv_client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cctype>
#include <climits>
#include <cstring>

// Same sanity limits as the server side (values copied, not #included — the
// client must stand alone): a hostile or corrupt length prefix is rejected
// while parsing, never honored with a giant allocation.
static constexpr long long MAX_MULTIBULK = 1024 * 1024;
static constexpr long long MAX_BULK = 512ll * 1024 * 1024;

// ---- reply parser ------------------------------------------------------

// Finds the CRLF-terminated line starting at pos. line excludes the CRLF;
// next is the index just past it.
static ReplyParse read_line(const std::string& buf, size_t pos, std::string& line,
                            size_t& next) {
    size_t crlf = buf.find("\r\n", pos);
    if (crlf == std::string::npos) return ReplyParse::Incomplete;
    line = buf.substr(pos, crlf - pos);
    next = crlf + 2;
    return ReplyParse::Complete;
}

// Strict signed integer parse (whole string, one optional '-', overflow
// checked) — a malformed length like "12x" is a protocol error, not 12.
static bool parse_ll(const std::string& s, long long& out) {
    if (s.empty()) return false;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') {
        neg = true;
        if (++i >= s.size()) return false;
    }
    long long v = 0;
    for (; i < s.size(); i++) {
        if (!isdigit((unsigned char)s[i])) return false;
        int d = s[i] - '0';
        if (v > (LLONG_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    out = neg ? -v : v;
    return true;
}

ReplyParse parse_resp_reply(const std::string& buf, size_t start, size_t& consumed,
                            KvReply& out, std::string& err) {
    if (start >= buf.size()) return ReplyParse::Incomplete;

    char type = buf[start];
    std::string line;
    size_t pos;
    // Every reply type begins with one type byte and a CRLF line.
    if (read_line(buf, start + 1, line, pos) == ReplyParse::Incomplete) {
        return ReplyParse::Incomplete;
    }

    switch (type) {
        case '+':
            out = KvReply{};
            out.type = KvReply::Type::Simple;
            out.text = line;
            consumed = pos;
            return ReplyParse::Complete;
        case '-':
            out = KvReply{};
            out.type = KvReply::Type::Error;
            out.text = line;
            consumed = pos;
            return ReplyParse::Complete;
        case ':': {
            long long v;
            if (!parse_ll(line, v)) {
                err = "bad integer reply: '" + line + "'";
                return ReplyParse::Error;
            }
            out = KvReply{};
            out.type = KvReply::Type::Integer;
            out.integer = v;
            consumed = pos;
            return ReplyParse::Complete;
        }
        case '$': {
            long long len;
            if (!parse_ll(line, len) || len < -1 || len > MAX_BULK) {
                err = "bad bulk length: '" + line + "'";
                return ReplyParse::Error;
            }
            if (len == -1) {  // $-1: the typed nil (GET miss)
                out = KvReply{};
                out.type = KvReply::Type::Nil;
                consumed = pos;
                return ReplyParse::Complete;
            }
            if (buf.size() < pos + (size_t)len + 2) return ReplyParse::Incomplete;
            if (buf[pos + len] != '\r' || buf[pos + len + 1] != '\n') {
                err = "bulk payload not CRLF-terminated";
                return ReplyParse::Error;
            }
            out = KvReply{};
            out.type = KvReply::Type::Bulk;
            out.text = buf.substr(pos, len);
            consumed = pos + len + 2;
            return ReplyParse::Complete;
        }
        case '*': {
            long long n;
            if (!parse_ll(line, n) || n < -1 || n > MAX_MULTIBULK) {
                err = "bad array length: '" + line + "'";
                return ReplyParse::Error;
            }
            if (n == -1) {  // *-1: null array — collapse into Nil, same meaning
                out = KvReply{};
                out.type = KvReply::Type::Nil;
                consumed = pos;
                return ReplyParse::Complete;
            }
            KvReply arr;
            arr.type = KvReply::Type::Array;
            arr.elements.reserve((size_t)n);
            // Recurse per element: arrays nest (SCAN's reply holds an array),
            // and recursion depth equals nesting depth — tiny in practice.
            for (long long i = 0; i < n; i++) {
                KvReply elem;
                ReplyParse r = parse_resp_reply(buf, pos, pos, elem, err);
                if (r != ReplyParse::Complete) return r;
                arr.elements.push_back(std::move(elem));
            }
            out = std::move(arr);
            consumed = pos;
            return ReplyParse::Complete;
        }
        default:
            err = std::string("unknown reply type byte '") + type + "'";
            return ReplyParse::Error;
    }
}

std::string encode_resp_command(const std::vector<std::string>& args) {
    std::string out = "*" + std::to_string(args.size()) + "\r\n";
    for (const std::string& a : args) {
        out += "$" + std::to_string(a.size()) + "\r\n";
        out += a;
        out += "\r\n";
    }
    return out;
}

// ---- KvClient ----------------------------------------------------------

KvClient::~KvClient() { close_conn(); }

void KvClient::close_conn() {
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    rbuf_.clear();
}

bool KvClient::connect_to(const std::string& host, int port, int timeout_ms) {
    close_conn();
    fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) {
        err_ = std::string("socket: ") + strerror(errno);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        err_ = "bad address: " + host;
        close_conn();
        return false;
    }

    if (timeout_ms > 0) {
        // Bounded connect: go non-blocking, start the connect, poll for
        // writability, then check SO_ERROR — the portable POSIX dance.
        // A plain blocking connect() can hang for the kernel's own timeout
        // (minutes), which Phase 5's "slow backend must not stall the
        // request path" rules out.
        int flags = fcntl(fd_, F_GETFL, 0);
        fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd_, (sockaddr*)&addr, sizeof(addr));
        if (rc < 0) {
            if (errno != EINPROGRESS) {
                err_ = std::string("connect: ") + strerror(errno);
                close_conn();
                return false;
            }
            pollfd pfd{fd_, POLLOUT, 0};
            rc = poll(&pfd, 1, timeout_ms);
            if (rc <= 0) {
                err_ = rc == 0 ? "connect timed out" : std::string("poll: ") + strerror(errno);
                close_conn();
                return false;
            }
            int soerr = 0;
            socklen_t len = sizeof(soerr);
            getsockopt(fd_, SOL_SOCKET, SO_ERROR, &soerr, &len);
            if (soerr != 0) {
                err_ = std::string("connect: ") + strerror(soerr);
                close_conn();
                return false;
            }
        }
        fcntl(fd_, F_SETFL, flags);  // back to blocking; timeouts below bound I/O

        // Every later send/recv inherits the same bound — one knob, whole
        // call path covered.
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    } else {
        if (connect(fd_, (sockaddr*)&addr, sizeof(addr)) < 0) {
            err_ = std::string("connect: ") + strerror(errno);
            close_conn();
            return false;
        }
    }

    // The request path is one small command per decision — Nagle's 40ms
    // coalescing delay would dwarf the actual work.
    int one = 1;
    setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    err_.clear();
    return true;
}

bool KvClient::send_all(const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd_, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            err_ = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                       ? "send timed out"
                       : std::string("send: ") + strerror(errno);
            close_conn();  // stream position unknown — reconnect is the only recovery
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

bool KvClient::read_reply(KvReply& out) {
    // Parse-then-read loop, the inverse of the server's read-then-parse:
    // rbuf_ may already hold this reply (pipelining), so always try first.
    while (true) {
        size_t consumed = 0;
        std::string perr;
        ReplyParse r = parse_resp_reply(rbuf_, 0, consumed, out, perr);
        if (r == ReplyParse::Complete) {
            rbuf_.erase(0, consumed);
            return true;
        }
        if (r == ReplyParse::Error) {
            err_ = "protocol error: " + perr;
            close_conn();  // framing lost — no way to find the next reply
            return false;
        }
        char chunk[4096];
        ssize_t n = recv(fd_, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            if (n == 0) {
                err_ = "connection closed by server";
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                err_ = "recv timed out";
            } else {
                err_ = std::string("recv: ") + strerror(errno);
            }
            close_conn();
            return false;
        }
        rbuf_.append(chunk, (size_t)n);
    }
}

bool KvClient::command(const std::vector<std::string>& args, KvReply& reply) {
    if (fd_ < 0) {
        err_ = "not connected";
        return false;
    }
    if (!send_all(encode_resp_command(args))) return false;
    return read_reply(reply);
}

bool KvClient::pipeline(const std::vector<std::vector<std::string>>& cmds,
                        std::vector<KvReply>& replies) {
    if (fd_ < 0) {
        err_ = "not connected";
        return false;
    }
    std::string batch;
    for (const auto& c : cmds) batch += encode_resp_command(c);
    if (!send_all(batch)) return false;
    replies.clear();
    replies.resize(cmds.size());
    for (KvReply& r : replies) {
        if (!read_reply(r)) return false;
    }
    return true;
}

bool KvClient::set(const std::string& key, const std::string& value) {
    KvReply r;
    return command({"SET", key, value}, r) && r.type == KvReply::Type::Simple;
}

bool KvClient::get(const std::string& key, std::string& out, bool& found) {
    KvReply r;
    if (!command({"GET", key}, r)) return false;
    if (r.type == KvReply::Type::Bulk) {
        out = r.text;
        found = true;
        return true;
    }
    if (r.type == KvReply::Type::Nil) {
        found = false;
        return true;
    }
    err_ = "unexpected GET reply type";
    return false;
}

bool KvClient::del(const std::string& key) {
    KvReply r;
    return command({"DEL", key}, r) && r.type == KvReply::Type::Integer;
}
