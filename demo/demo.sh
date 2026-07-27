#!/bin/bash
# Phase 4 demo: 1 kvstore + 3 limiterd nodes + loadgen, one command.
#
# Two experiments:
#   1. CORRECTNESS — 3 nodes enforce ONE global limit of 100 while 6000
#      requests hammer one key. The naive GET/SET backend leaks (that's the
#      Phase 2 race, now across real processes); both atomic backends admit
#      exactly 100.
#   2. THROUGHPUT — high limit (nothing denied), measure decisions/sec and
#      per-call latency p50/p99 for each backend/algorithm.
#
# Run via `make demo` (Linux) or `make docker-demo` (anywhere): the script
# finds the binaries through KVSTORE_BIN / LIMITERD_BIN / LOADGEN_BIN.
set -u

KV_PORT=6390
NODE_PORTS=(7401 7402 7403)
LIMIT=100
REQUESTS=6000
CLIENTS=12
TMP=$(mktemp -d)
PIDS=()

cleanup() {
    for p in "${PIDS[@]:-}"; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

wait_port() {  # host-free TCP readiness probe, no extra tools needed
    for _ in $(seq 1 100); do
        (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null && { exec 3>&-; return 0; }
        sleep 0.05
    done
    echo "port $1 never came up" >&2
    return 1
}

start_nodes() {  # start 3 limiterd nodes with the given extra flags
    for port in "${NODE_PORTS[@]}"; do
        "$LIMITERD_BIN" --port "$port" --kv-port "$KV_PORT" "$@" \
            > "$TMP/limiterd_$port.log" 2>&1 &
        PIDS+=($!)
    done
    for port in "${NODE_PORTS[@]}"; do wait_port "$port" || exit 1; done
}

stop_nodes() {
    local keep=("${PIDS[@]:0:1}")  # keep kvstore (PIDS[0]), kill the rest
    for p in "${PIDS[@]:1}"; do
        kill "$p" 2>/dev/null
        wait "$p" 2>/dev/null  # reap ONLY this pid — a bare `wait` would
                               # block on the still-running kvstore forever
    done
    PIDS=("${keep[@]}")
}

# result-line scraping: RESULT throughput=... allowed=... p50us=... p99us=...
field() { sed -n "s/.*$2=\([0-9.]*\).*/\1/p" <<< "$1"; }

PORTS_CSV=$(IFS=,; echo "${NODE_PORTS[*]}")

echo "== starting kvstore (port $KV_PORT) + ${#NODE_PORTS[@]} limiter nodes (${PORTS_CSV}) =="
"$KVSTORE_BIN" --port "$KV_PORT" > "$TMP/kvstore.log" 2>&1 &
PIDS+=($!)
wait_port "$KV_PORT" || exit 1

CORRECTNESS_ROWS=""
run_correctness() {  # $1 label, $2 user, rest: limiterd flags
    local label=$1 user=$2; shift 2
    start_nodes --limit "$LIMIT" --window-ms 3600000 "$@"
    local out allowed
    out=$("$LOADGEN_BIN" --ports "$PORTS_CSV" --requests "$REQUESTS" \
          --clients "$CLIENTS" --user "$user" | grep ^RESULT)
    stop_nodes
    allowed=$(field "$out" allowed)
    CORRECTNESS_ROWS+=$(printf "  %-22s %8s %10s %14s" "$label" "$LIMIT" "$allowed" \
        "$(awk -v a="$allowed" -v l="$LIMIT" 'BEGIN{printf "%+.0f%%", 100*(a-l)/l}')")$'\n'
}

echo
echo "== experiment 1: one global limit of $LIMIT, $REQUESTS requests over 3 nodes =="
run_correctness "kv-naive (racy)" c_naive --backend kv-naive --algorithm fixed_window
run_correctness "kv-incr" c_incr --backend kv-incr
run_correctness "kv-ratelimit" c_rl --backend kv-ratelimit

PERF_ROWS=""
run_perf() {  # $1 label, $2 user, rest: limiterd flags
    local label=$1 user=$2; shift 2
    start_nodes --limit 100000000 --window-ms 1000 "$@"
    local out
    out=$("$LOADGEN_BIN" --ports "$PORTS_CSV" --requests 30000 \
          --clients "$CLIENTS" --user "$user" | grep ^RESULT)
    stop_nodes
    PERF_ROWS+=$(printf "  %-28s %12s %9s %9s" "$label" \
        "$(field "$out" throughput)" "$(field "$out" p50us)" \
        "$(field "$out" p99us)")$'\n'
}

echo
echo "== experiment 2: throughput + latency (limit set high, 30000 requests) =="
run_perf "memory (per-node only)" p_mem --backend memory --algorithm token_bucket
run_perf "kv-naive token_bucket" p_tb --backend kv-naive --algorithm token_bucket
run_perf "kv-naive sliding_counter" p_sc --backend kv-naive --algorithm sliding_counter
run_perf "kv-incr" p_incr --backend kv-incr
run_perf "kv-ratelimit" p_rl --backend kv-ratelimit

echo
echo "=================================================================="
echo "CORRECTNESS: 3 nodes, one key, global limit $LIMIT, $REQUESTS requests"
printf "  %-22s %8s %10s %14s\n" "backend" "limit" "admitted" "over-admission"
echo "$CORRECTNESS_ROWS"
echo "THROUGHPUT: 3 nodes, $CLIENTS clients, 30000 requests (latency in us)"
printf "  %-28s %12s %9s %9s\n" "backend/algorithm" "decisions/s" "p50" "p99"
echo "$PERF_ROWS"
echo "=================================================================="
