// Unit tests for the client-side RESP2 pieces: the reply parser (all five
// types, nesting, incompleteness at every byte, malformed framing) and the
// command encoder. Same style as kvstore's server-side parser tests — the
// two parsers are mirror images and so are their suites.
#include "../src/kv_client.h"

#include "test.h"

// Convenience: parse from offset 0, expect Complete, return the reply.
static KvReply must_parse(const std::string& buf, size_t expect_consumed) {
    KvReply out;
    size_t consumed = 0;
    std::string err;
    ReplyParse r = parse_resp_reply(buf, 0, consumed, out, err);
    CHECK(r == ReplyParse::Complete);
    CHECK_EQ(consumed, expect_consumed);
    return out;
}

static void test_simple_types() {
    KvReply r = must_parse("+OK\r\n", 5);
    CHECK(r.type == KvReply::Type::Simple);
    CHECK_EQ(r.text, "OK");

    r = must_parse("-ERR unknown command 'FOO'\r\n", 28);
    CHECK(r.is_error());
    CHECK_EQ(r.text, "ERR unknown command 'FOO'");

    r = must_parse(":42\r\n", 5);
    CHECK(r.type == KvReply::Type::Integer);
    CHECK_EQ(r.integer, 42);

    r = must_parse(":-7\r\n", 5);
    CHECK_EQ(r.integer, -7);
}

static void test_bulk_and_nil() {
    KvReply r = must_parse("$6\r\naayush\r\n", 12);
    CHECK(r.type == KvReply::Type::Bulk);
    CHECK_EQ(r.text, "aayush");

    // Binary safety: the payload may contain \r\n — the length prefix, not a
    // delimiter scan, decides where it ends.
    r = must_parse("$4\r\na\r\nb\r\n", 10);
    CHECK_EQ(r.text, "a\r\nb");

    // Empty bulk string is a value; nil is an absence. Distinct types.
    r = must_parse("$0\r\n\r\n", 6);
    CHECK(r.type == KvReply::Type::Bulk);
    CHECK_EQ(r.text, "");

    r = must_parse("$-1\r\n", 5);
    CHECK(r.type == KvReply::Type::Nil);
}

static void test_arrays() {
    // KEYS-style: array of bulk strings.
    KvReply r = must_parse("*2\r\n$1\r\na\r\n$1\r\nb\r\n", 18);
    CHECK(r.type == KvReply::Type::Array);
    CHECK_EQ(r.elements.size(), 2u);
    CHECK_EQ(r.elements[0].text, "a");
    CHECK_EQ(r.elements[1].text, "b");

    // RATELIMIT-style: array of integers.
    r = must_parse("*3\r\n:1\r\n:99\r\n:0\r\n", 17);
    CHECK_EQ(r.elements.size(), 3u);
    CHECK_EQ(r.elements[0].integer, 1);
    CHECK_EQ(r.elements[1].integer, 99);

    // SCAN-style nesting: [cursor, [keys...]].
    r = must_parse("*2\r\n$1\r\n0\r\n*1\r\n$3\r\nfoo\r\n", 24);
    CHECK(r.elements[1].type == KvReply::Type::Array);
    CHECK_EQ(r.elements[1].elements[0].text, "foo");

    // Empty array and null array.
    r = must_parse("*0\r\n", 4);
    CHECK(r.type == KvReply::Type::Array);
    CHECK_EQ(r.elements.size(), 0u);
    r = must_parse("*-1\r\n", 5);
    CHECK(r.type == KvReply::Type::Nil);
}

static void test_incomplete_at_every_prefix() {
    // The stateless-reparse contract: EVERY strict prefix of a valid reply
    // must come back Incomplete — never Error, never a bogus Complete.
    const std::string wire = "*2\r\n:5\r\n$3\r\nfoo\r\n";
    for (size_t cut = 0; cut < wire.size(); cut++) {
        KvReply out;
        size_t consumed = 0;
        std::string err;
        CHECK(parse_resp_reply(wire.substr(0, cut), 0, consumed, out, err) ==
              ReplyParse::Incomplete);
    }
}

static void test_protocol_errors() {
    struct Case {
        const char* wire;
    } bad[] = {
        {"?huh\r\n"},           // unknown type byte
        {":12x\r\n"},           // non-numeric integer
        {"$abc\r\n"},           // non-numeric bulk length
        {"$-2\r\n"},            // negative length other than -1
        {"$3\r\nfooX\n"},       // payload not CRLF-terminated
        {"$99999999999999\r\n"}, // hostile length above the cap
        {"*99999999999999\r\n"}, // hostile element count
    };
    for (const Case& c : bad) {
        KvReply out;
        size_t consumed = 0;
        std::string err;
        CHECK(parse_resp_reply(c.wire, 0, consumed, out, err) == ReplyParse::Error);
        CHECK(!err.empty());
    }
}

static void test_cursor_walk() {
    // Pipelined replies are consumed with a moving cursor, mirroring the
    // server-side parser's absolute-index convention.
    const std::string wire = "+OK\r\n:3\r\n$1\r\nz\r\n";
    size_t pos = 0;
    std::string err;
    KvReply a, b, c;
    CHECK(parse_resp_reply(wire, pos, pos, a, err) == ReplyParse::Complete);
    CHECK(parse_resp_reply(wire, pos, pos, b, err) == ReplyParse::Complete);
    CHECK(parse_resp_reply(wire, pos, pos, c, err) == ReplyParse::Complete);
    CHECK_EQ(pos, wire.size());
    CHECK_EQ(a.text, "OK");
    CHECK_EQ(b.integer, 3);
    CHECK_EQ(c.text, "z");
}

static void test_command_encoding() {
    // Byte-exact against the RESP spec (and therefore against the server's
    // own resp_command — same bytes, independent implementations).
    CHECK_EQ(encode_resp_command({"SET", "name", "aayush"}),
             "*3\r\n$3\r\nSET\r\n$4\r\nname\r\n$6\r\naayush\r\n");
    CHECK_EQ(encode_resp_command({"PING"}), "*1\r\n$4\r\nPING\r\n");
    // Binary-safe argument: \r\n inside a value is framed, not escaped.
    CHECK_EQ(encode_resp_command({"SET", "k", "a\r\nb"}),
             "*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$4\r\na\r\nb\r\n");
}

int main() {
    test_simple_types();
    test_bulk_and_nil();
    test_arrays();
    test_incomplete_at_every_prefix();
    test_protocol_errors();
    test_cursor_walk();
    test_command_encoding();
    return test_summary("test_resp_client");
}
