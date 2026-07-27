// Phase 0 exit test: KvClient against a LIVE kvstore — fork the real server
// binary, run SET/GET/DEL/TTL round trips and a pipeline through it, kill it.
#include "../src/kv_client.h"

#include <unistd.h>

#include "kv_test_util.h"
#include "test.h"

static const int PORT = 7501;  // clear of kvstore's own test ports (79xx)

static void test_basic_roundtrips(KvClient& c) {
    // SET / GET hit.
    CHECK(c.set("name", "aayush"));
    std::string v;
    bool found = false;
    CHECK(c.get("name", v, found));
    CHECK(found);
    CHECK_EQ(v, "aayush");

    // GET miss is a clean nil, not an error.
    CHECK(c.get("nope", v, found));
    CHECK(!found);

    // DEL, then the key is really gone.
    CHECK(c.del("name"));
    CHECK(c.get("name", v, found));
    CHECK(!found);

    // Binary-safe value survives the round trip byte-for-byte.
    const std::string gnarly("a\r\nb\0c", 6);
    CHECK(c.set("bin", gnarly));
    CHECK(c.get("bin", v, found));
    CHECK(found);
    CHECK_EQ(v, gnarly);

    // An -ERR reply is a successful round trip that reports an error.
    KvReply r;
    CHECK(c.command({"NOSUCHCMD"}, r));
    CHECK(r.is_error());

    // TTL plumbing the limiter will lean on: SET PX + TTL.
    CHECK(c.command({"SET", "tmp", "1", "PX", "60000"}, r));
    CHECK(c.command({"TTL", "tmp"}, r));
    CHECK(r.type == KvReply::Type::Integer);
    CHECK(r.integer >= 59 && r.integer <= 60);
}

static void test_pipeline(KvClient& c) {
    // One write, three replies — order preserved.
    std::vector<KvReply> replies;
    CHECK(c.pipeline({{"SET", "p1", "x"}, {"GET", "p1"}, {"DEL", "p1"}}, replies));
    CHECK_EQ(replies.size(), 3u);
    CHECK(replies[0].type == KvReply::Type::Simple);
    CHECK_EQ(replies[1].text, "x");
    CHECK_EQ(replies[2].integer, 1);
}

static void test_connect_failure() {
    // Nothing listens here: connect must fail fast and say why, not hang.
    KvClient c;
    CHECK(!c.connect_to("127.0.0.1", 7599, 250));
    CHECK(!c.last_error().empty());
}

int main() {
    pid_t server = start_kvstore(PORT);
    if (!wait_kvstore_ready(PORT)) {
        fprintf(stderr, "kvstore did not come up on port %d\n", PORT);
        stop_process(server);
        return 1;
    }

    KvClient c;
    CHECK(c.connect_to("127.0.0.1", PORT, 1000));
    test_basic_roundtrips(c);
    test_pipeline(c);
    test_connect_failure();

    stop_process(server);
    return test_summary("test_kv_client");
}
