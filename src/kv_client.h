#pragma once

#include <cstddef>
#include <string>
#include <vector>

// RESP2 CLIENT — the mirror image of kvstore's server-side protocol code.
// The server parses *commands* (always arrays of bulk strings) and serializes
// *replies*; the client serializes commands and parses replies. Replies are
// the harder direction: five types, one of which (arrays) nests.

// A parsed RESP2 reply. One tagged struct instead of a class hierarchy:
// replies are transient values inspected once at a call site, not an
// extensible family of behaviors — a variant-style bag is the honest shape.
struct KvReply {
    enum class Type { Simple, Error, Integer, Bulk, Nil, Array };
    Type type = Type::Nil;
    std::string text;              // Simple / Error / Bulk payload
    long long integer = 0;         // Integer payload
    std::vector<KvReply> elements; // Array payload (may nest, e.g. SCAN)

    bool is_error() const { return type == Type::Error; }
};

// Same three-way result contract as kvstore's command parser: Incomplete
// means "keep the buffer, read more bytes, re-parse" — the parser is
// stateless, and re-scan cost is bounded by one reply's size.
enum class ReplyParse { Complete, Incomplete, Error };

// Tries to parse ONE reply starting at buf[start]. On Complete, `consumed`
// is the ABSOLUTE end index of the reply (cursor convention shared with the
// server-side parser, so pipelined replies are walked with a moving cursor).
// Exposed outside KvClient purely so the parser is unit-testable byte-by-byte.
ReplyParse parse_resp_reply(const std::string& buf, size_t start, size_t& consumed,
                            KvReply& out, std::string& err);

// Encodes args as a RESP command (*N + bulk strings) — byte-identical to the
// server's resp_command(), reimplemented here so the client has no source
// dependency on the kvstore repo.
std::string encode_resp_command(const std::vector<std::string>& args);

// A blocking TCP client for kvstore. One connection, one outstanding
// pipeline at a time — the limiter's request path is call-and-response, so
// async machinery would be complexity without a customer.
class KvClient {
public:
    KvClient() = default;
    ~KvClient();

    // fd is an owned resource; copying would double-close.
    KvClient(const KvClient&) = delete;
    KvClient& operator=(const KvClient&) = delete;

    // timeout_ms > 0 bounds the connect AND every later send/recv (Phase 5:
    // a slow kvstore must not stall the request path indefinitely).
    // timeout_ms <= 0 means block forever.
    bool connect_to(const std::string& host, int port, int timeout_ms = 0);
    void close_conn();
    bool connected() const { return fd_ >= 0; }

    // Last transport/protocol failure, for logs and tests. Cleared on success.
    const std::string& last_error() const { return err_; }

    // Sends one command, waits for its reply. false = transport or protocol
    // failure (the connection is closed: after a framing error or timeout the
    // stream position is unknowable, so the only safe recovery is reconnect).
    // A RESP -ERR reply is a SUCCESSFUL round trip — reply.is_error(), not false.
    bool command(const std::vector<std::string>& args, KvReply& reply);

    // Pipelining: writes all commands, then reads all replies. One syscall
    // batch instead of N round trips — same win the kvstore benchmarks showed
    // from the server side.
    bool pipeline(const std::vector<std::vector<std::string>>& cmds,
                  std::vector<KvReply>& replies);

    // Convenience wrappers for the Phase 0 exit test and the naive storage.
    bool set(const std::string& key, const std::string& value);
    bool get(const std::string& key, std::string& out, bool& found);
    bool del(const std::string& key);

private:
    bool send_all(const std::string& data);
    bool read_reply(KvReply& out);

    int fd_ = -1;
    std::string rbuf_;  // bytes received but not yet parsed
    std::string err_;
};
