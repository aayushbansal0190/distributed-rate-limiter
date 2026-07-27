// Shared plumbing for tests that need a REAL kvstore process: fork/exec the
// server binary (found via KVSTORE_BIN, exported by `make test`), wait until
// it answers PING, kill it afterwards. Same pattern as kvstore's own
// event-loop test — the server under test is always the real binary, never a
// mock.
#pragma once

#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "../src/kv_client.h"

static pid_t start_kvstore(int port, std::vector<std::string> extra_flags = {}) {
    pid_t pid = fork();
    if (pid == 0) {
        // Child: silence the per-connection logs, become the server.
        if (!freopen("/dev/null", "w", stdout)) _exit(126);
        const char* bin = getenv("KVSTORE_BIN");
        if (!bin) {
            fprintf(stderr, "KVSTORE_BIN not set (run via `make test`)\n");
            _exit(127);
        }
        std::vector<std::string> args = {bin, "--port", std::to_string(port)};
        for (const auto& f : extra_flags) args.push_back(f);
        std::vector<char*> argv;  // execv wants a null-terminated char* array
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execv(bin, argv.data());
        _exit(127);  // exec failed
    }
    return pid;
}

static bool wait_kvstore_ready(int port) {
    for (int i = 0; i < 100; i++) {  // up to ~5s
        KvClient c;
        if (c.connect_to("127.0.0.1", port, 250)) {
            KvReply r;
            if (c.command({"PING"}, r) && r.type == KvReply::Type::Simple &&
                r.text == "PONG") {
                return true;
            }
        }
        usleep(50 * 1000);
    }
    return false;
}

static void stop_process(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    int status;
    waitpid(pid, &status, 0);
}
