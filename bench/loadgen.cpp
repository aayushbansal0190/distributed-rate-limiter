// loadgen — load generator CLIENT for limiterd (standalone: own main, no
// limiter sources, threads allowed). Fires ALLOW requests at one or more
// limiter nodes, spreads clients round-robin across them, and reports the
// three numbers Phase 4 exists to produce:
//   (a) sustained decisions/sec across the cluster,
//   (b) added latency per allow() call (p50/p99),
//   (c) correctness — total ADMITTED vs the configured limit.
//
// Flags:
//   --ports 7401,7402,7403   limiter nodes (host shared via --host)
//   --host 127.0.0.1
//   --clients 12             concurrent connections, round-robin over ports
//   --requests 30000         total across all clients
//   --user u1                one shared user => one shared global key
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

struct Conn {
    int fd = -1;
    std::string buf;

    bool connect_to(const std::string& host, int port) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
        if (connect(fd, (sockaddr*)&addr, sizeof addr) < 0) {
            close(fd);
            fd = -1;
            return false;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        return true;
    }

    bool roundtrip(const std::string& line, std::string& reply) {
        size_t sent = 0;
        while (sent < line.size()) {
            ssize_t n = send(fd, line.data() + sent, line.size() - sent, 0);
            if (n <= 0) return false;
            sent += (size_t)n;
        }
        size_t nl;
        while ((nl = buf.find('\n')) == std::string::npos) {
            char chunk[4096];
            ssize_t n = recv(fd, chunk, sizeof chunk, 0);
            if (n <= 0) return false;
            buf.append(chunk, (size_t)n);
        }
        reply = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        return true;
    }

    ~Conn() {
        if (fd >= 0) close(fd);
    }
};

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    std::vector<int> ports;
    long long requests = 10000;
    int clients = 8;
    std::string user = "u1";

    for (int i = 1; i < argc; i++) {
        std::string flag = argv[i];
        if (i + 1 >= argc) {
            fprintf(stderr, "loadgen: missing value for %s\n", flag.c_str());
            return 1;
        }
        std::string v = argv[++i];
        if (flag == "--host") {
            host = v;
        } else if (flag == "--ports") {
            size_t pos = 0;
            while (pos < v.size()) {
                size_t comma = v.find(',', pos);
                if (comma == std::string::npos) comma = v.size();
                ports.push_back(atoi(v.substr(pos, comma - pos).c_str()));
                pos = comma + 1;
            }
        } else if (flag == "--requests") {
            requests = atoll(v.c_str());
        } else if (flag == "--clients") {
            clients = atoi(v.c_str());
        } else if (flag == "--user") {
            user = v;
        } else {
            fprintf(stderr, "loadgen: unknown flag %s\n", flag.c_str());
            return 1;
        }
    }
    if (ports.empty()) ports.push_back(7400);

    std::atomic<long long> allowed{0}, denied{0}, errors{0};
    // Latencies in µs, one vector per client — merged after the run (no
    // shared hot-path state beyond the three counters).
    std::vector<std::vector<long long>> lat_per_client(clients);
    const long long per_client = requests / clients;
    const std::string line = "ALLOW " + user + "\n";

    signal(SIGPIPE, SIG_IGN);
    auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    for (int c = 0; c < clients; c++) {
        threads.emplace_back([&, c] {
            Conn conn;
            if (!conn.connect_to(host, ports[c % ports.size()])) {
                errors += per_client;
                return;
            }
            auto& lats = lat_per_client[c];
            lats.reserve(per_client);
            std::string reply;
            for (long long i = 0; i < per_client; i++) {
                auto s = std::chrono::steady_clock::now();
                if (!conn.roundtrip(line, reply)) {
                    errors++;
                    return;
                }
                auto e = std::chrono::steady_clock::now();
                lats.push_back(
                    std::chrono::duration_cast<std::chrono::microseconds>(e - s)
                        .count());
                if (reply.rfind("ALLOW", 0) == 0) allowed++;
                else if (reply.rfind("DENY", 0) == 0) denied++;
                else errors++;
            }
        });
    }
    for (auto& t : threads) t.join();
    auto t1 = std::chrono::steady_clock::now();

    double secs = std::chrono::duration<double>(t1 - t0).count();
    std::vector<long long> lats;
    for (auto& v : lat_per_client) lats.insert(lats.end(), v.begin(), v.end());
    std::sort(lats.begin(), lats.end());
    auto pct = [&](double p) -> long long {
        if (lats.empty()) return 0;
        size_t idx = (size_t)(p * (double)(lats.size() - 1));
        return lats[idx];
    };

    long long total = allowed + denied + errors;
    // Human line + machine line (the demo script scrapes the second).
    printf("%lld decisions in %.2fs across %zu node(s): %lld allowed, %lld denied, "
           "%lld errors\n",
           total, secs, ports.size(), allowed.load(), denied.load(), errors.load());
    printf("RESULT throughput=%.0f allowed=%lld denied=%lld errors=%lld "
           "p50us=%lld p99us=%lld\n",
           (double)total / secs, allowed.load(), denied.load(), errors.load(),
           pct(0.50), pct(0.99));
    return errors == 0 ? 0 : 2;
}
