// limiterd — the rate limiter as a standalone TCP service.
//
// One operation, a line protocol simple enough for netcat:
//   ALLOW <user> [ip]\n   ->  ALLOW <remaining>\n  |  DENY <retry_after_ms>\n
//   PING\n                ->  PONG\n
//   anything else         ->  ERR <why>\n
//
// Threading model: thread per connection, blocking I/O — the OPPOSITE of
// kvstore's single-threaded epoll loop, deliberately. The server side of
// this project already demonstrates the event-loop discipline; the limiter
// is a CLIENT-side service whose per-request work is one blocking kvstore
// round trip, which an event loop would only complicate. Every connection
// owns its whole limiter stack (KvClient included), so connection threads
// share nothing but the process-wide InMemoryStorage — which is mutex-guarded
// and IS the shared state for --backend memory and the local fallback.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "factory.h"
#include "failover.h"
#include "key_extractor.h"
#include "kv_backend.h"
#include "memory_storage.h"

// Process-wide pieces shared by all connection threads.
static LimiterConfig g_cfg;
static SystemClock g_clock;
static InMemoryStorage g_local_storage;  // memory backend + local fallback state

// Builds the limiter stack for ONE connection.
static std::unique_ptr<IRateLimiter> build_conn_limiter() {
    if (g_cfg.backend == Backend::Memory) {
        // Shared storage, per-connection limiter object: the limit is
        // node-wide (the objects are stateless between calls; the state is
        // in g_local_storage).
        return make_limiter(g_cfg, g_local_storage, g_clock);
    }

    auto backend = std::make_unique<KvBackendLimiter>(g_cfg, g_clock);

    // Local fallback at limit/N: if kvstore is out and traffic is spread
    // over N nodes, per-node limit/N approximates the global limit.
    std::unique_ptr<IRateLimiter> fallback;
    if (g_cfg.fallback_nodes > 0) {
        LimiterConfig fcfg = g_cfg;
        fcfg.limit = g_cfg.limit / g_cfg.fallback_nodes;
        if (fcfg.limit < 1) fcfg.limit = 1;
        fcfg.refill_per_sec = g_cfg.refill_per_sec / g_cfg.fallback_nodes;
        fallback = make_limiter(fcfg, g_local_storage, g_clock);
    }
    return std::make_unique<FailoverLimiter>(std::move(backend), g_cfg.fail_policy,
                                             g_clock, std::move(fallback));
}

// Splits a protocol line on single spaces (the protocol has no quoting —
// user ids and IPs don't contain spaces).
static std::vector<std::string> split_line(const std::string& line) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && line[i] == ' ') i++;
        size_t start = i;
        while (i < line.size() && line[i] != ' ') i++;
        if (i > start) out.push_back(line.substr(start, i - start));
    }
    return out;
}

static bool send_all(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static void serve_connection(int fd) {
    std::unique_ptr<IRateLimiter> limiter = build_conn_limiter();
    KeyExtractor extractor(g_cfg.key_mode);

    std::string buf;
    char chunk[4096];
    while (true) {
        // Drain complete lines before reading more — clients may pipeline.
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();

            auto args = split_line(line);
            std::string reply;
            if (args.empty()) {
                continue;  // blank line: a keep-alive courtesy, not an error
            } else if (args[0] == "PING") {
                reply = "PONG\n";
            } else if (args[0] == "ALLOW" && (args.size() == 2 || args.size() == 3)) {
                Request req{args[1], args.size() == 3 ? args[2] : ""};
                Decision d = limiter->allow(extractor.key(req));
                reply = d.allowed
                            ? "ALLOW " + std::to_string(d.remaining) + "\n"
                            : "DENY " + std::to_string(d.retry_after_ms) + "\n";
            } else {
                reply = "ERR usage: ALLOW <user> [ip] | PING\n";
            }
            if (!send_all(fd, reply)) {
                close(fd);
                return;
            }
        }
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {  // disconnect (or error): this thread's work is done
            close(fd);
            return;
        }
        buf.append(chunk, (size_t)n);
    }
}

int main(int argc, char** argv) {
    std::string err;
    if (!parse_limiter_config(argc, argv, g_cfg, err)) {
        fprintf(stderr, "limiterd: %s\n", err.c_str());
        return 1;
    }
    // A client vanishing mid-reply must be an EPIPE errno, not a process kill.
    signal(SIGPIPE, SIG_IGN);

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)g_cfg.port);
    if (bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(listen_fd, 128) < 0) {
        perror("listen");
        return 1;
    }

    // One parseable line, then flush: the demo script and tests wait on this.
    printf("limiterd listening on port %d (algorithm=%s backend=%s limit=%lld "
           "window_ms=%lld fail=%s)\n",
           g_cfg.port, algorithm_name(g_cfg.algorithm), backend_name(g_cfg.backend),
           g_cfg.limit, g_cfg.window_ms,
           g_cfg.fail_policy == FailPolicy::Open ? "open" : "closed");
    fflush(stdout);

    while (true) {
        int fd = accept(listen_fd, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            return 1;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        std::thread(serve_connection, fd).detach();
    }
}
