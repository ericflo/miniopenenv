#!/usr/bin/env python3
# =============================================================================
# interop/bench.py — throughput, and the one thing it is allowed to fail on.
#
# WHAT THIS IS      A number for how many reset/step round trips our server
#                   serves per second on this machine, printed next to the
#                   reference's when the venv is running one, and a churn loop
#                   that drives twenty thousand requests through the server while
#                   watching its RSS. The throughput lines are for a reader's
#                   sense of scale. The RSS line is the only assertion: if
#                   resident memory climbs under sustained load, that is a leak,
#                   and this exits non-zero. A number is information; a flat RSS
#                   is a promise.
#
# WHAT THIS DOES NOT MEASURE, stated up front because a throughput number with no
# frame is a lie of omission and this is NOT a benchmark-war claim:
#
#   * Concurrency. One client, one request at a time. This is a latency-bound
#     figure — req/s is essentially 1/latency — not a saturation or multi-core
#     result. Neither server is being pushed to its limit here.
#   * Keep-alive. Our server serves ONE exchange per connection by design
#     (GAP-23; tools/interop.sh oracle 7 measures the lifetime). So every request
#     below pays a fresh TCP connect. The reference honours HTTP/1.1 keep-alive
#     and would serve MANY requests per connection — its real throughput is
#     HIGHER than the number here, which measures it the closed-connection way
#     ours is forced into, for an apples-to-apples per-request cost and nothing
#     more.
#   * What the two servers DO. Ours hand-parses one env's JSON in C. The
#     reference runs Starlette routing and pydantic validation for any env. A
#     faster number here is not "better" — it is "less general, measured on the
#     workload the general one is not optimised for." Do not read a verdict into
#     the ratio; there is none to read.
#   * Anywhere but here. Loopback, one box, no warmup science, no isolation from
#     whatever else this machine is doing. Run it twice and the numbers move.
#
# What survives all that is the leak gate, which none of the caveats touch: under
# twenty thousand connection-per-request steps, our arena frees per connection
# (src/wire/arena.c is the only allocator), so RSS must not trend up. That is a
# property, not a measurement, and it is the same on every machine.
#
# stdlib only — no venv, no third-party client. The HTTP is hand-built the way
# the corpus records it (Connection: close), so bench.py runs against a bare
# checkout with nothing installed. interop/bench.sh is the runner that adds the
# reference server when a venv is present.
#
# Exit status: 0 when RSS stayed flat (throughput numbers never gate); 1 when RSS
# grew past the slack, or setup failed.
# =============================================================================

import argparse
import os
import socket
import subprocess
import sys
import time

HOST = "127.0.0.1"

# The leak gate. Measured baseline drift on a healthy server is a couple of pages
# over this many requests; 512 KiB is ~64x that headroom against scheduler and
# allocator noise, and still catches any per-request leak above ~26 bytes across
# the churn — a real leak is unbounded and clears this by megabytes. Overridable
# so the failure path is exercisable (RSS_SLACK_KB=-1 forces the gate to fire),
# the same way tools/check-negative.sh proves each rule can fail.
RSS_SLACK_KB = int(os.environ.get("RSS_SLACK_KB", "512"))
CHURN_REQUESTS = 20000
MEASURE_REQUESTS = 5000
WARMUP_REQUESTS = 300

STEP_BODY = b'{"action": {"amount": 2, "note": "bench"}}'


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind((HOST, 0))
    port = s.getsockname()[1]
    s.close()
    return port


def request(host, port, method, path, body=None):
    """One connection, one exchange, read to EOF. Returns (status, elapsed_s).

    Connection: close both because it is what our server does anyway and because
    it is exactly the workload the corpus recorded — no keep-alive to muddy the
    per-request cost."""
    lines = [
        "%s %s HTTP/1.1" % (method, path),
        "Host: %s:%d" % (host, port),
        "Connection: close",
    ]
    if body is not None:
        lines.append("Content-Type: application/json")
        lines.append("Content-Length: %d" % len(body))
    head = ("\r\n".join(lines) + "\r\n\r\n").encode()
    payload = head + (body or b"")

    t0 = time.perf_counter()
    s = socket.create_connection((host, port), timeout=10)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    s.sendall(payload)
    buf = b""
    while True:
        c = s.recv(65536)
        if not c:
            break
        buf += c
    s.close()
    dt = time.perf_counter() - t0
    status = 0
    if buf.startswith(b"HTTP/"):
        try:
            status = int(buf.split(b" ", 2)[1])
        except (IndexError, ValueError):
            status = 0
    return status, dt


def wait_health(host, port, timeout_s=10.0):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            status, _ = request(host, port, "GET", "/health")
            if status == 200:
                return True
        except OSError:
            pass
        time.sleep(0.05)
    return False


def pctile(sorted_vals, q):
    if not sorted_vals:
        return 0.0
    i = min(len(sorted_vals) - 1, int(q * len(sorted_vals)))
    return sorted_vals[i]


def measure(host, port, label):
    """Sequential connection-per-request throughput + latency for /step.

    Returns a printable summary string, or None if the server did not answer."""
    # A short /health pass first: the cheapest possible exchange, to separate
    # transport cost from the JSON parse/encode cost of /step.
    hz_status, _ = request(host, port, "GET", "/health")
    if hz_status != 200:
        return None

    for _ in range(WARMUP_REQUESTS):
        request(host, port, "POST", "/step", STEP_BODY)

    times = []
    t0 = time.perf_counter()
    for _ in range(MEASURE_REQUESTS):
        status, dt = request(host, port, "POST", "/step", STEP_BODY)
        if status != 200:
            return "  %-26s POST /step answered %d, not 200 — not measured" % (
                label, status)
        times.append(dt)
    wall = time.perf_counter() - t0
    times.sort()
    rps = MEASURE_REQUESTS / wall if wall > 0 else 0.0
    return (
        "  %-26s %8.0f req/s   p50 %6.3f ms   p99 %6.3f ms   (%d reqs, %.2fs)"
        % (label, rps, pctile(times, 0.50) * 1000.0,
           pctile(times, 0.99) * 1000.0, MEASURE_REQUESTS, wall)
    )


def rss_kb(pid):
    """Resident set size in KiB via ps -o rss=, which is portable across Linux
    and macOS in a way /proc/<pid>/status is not."""
    out = subprocess.check_output(["ps", "-o", "rss=", "-p", str(pid)])
    return int(out.strip())


def churn_gate(host, port, pid):
    """Drive CHURN_REQUESTS steps, sampling RSS. Return (ok, baseline, samples).

    The gate: peak RSS after warmup must not exceed baseline by more than the
    slack. A leak shows as a rising line; a healthy server shows a flat one."""
    for _ in range(WARMUP_REQUESTS):
        request(host, port, "POST", "/step", STEP_BODY)
    baseline = rss_kb(pid)
    samples = []
    step = CHURN_REQUESTS // 10
    for i in range(1, CHURN_REQUESTS + 1):
        request(host, port, "POST", "/step", STEP_BODY)
        if i % step == 0:
            samples.append((i, rss_kb(pid)))
    peak = max(v for _, v in samples) if samples else baseline
    return (peak - baseline) <= RSS_SLACK_KB, baseline, samples


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True,
                    help="our counter server binary (bench launches it)")
    ap.add_argument("--port", type=int, default=0,
                    help="port for our server (0 = pick a free one)")
    ap.add_argument("--ref-url", default=None,
                    help="an already-running reference server, e.g. "
                         "http://127.0.0.1:8901 (omit to print UNMEASURED HERE)")
    args = ap.parse_args()

    port = args.port or free_port()

    print("bench: reset/step throughput, and the RSS leak gate")
    print("  server   %s  on %s:%d" % (args.bin, HOST, port))
    print()

    proc = subprocess.Popen(
        [args.bin, "--host", HOST, "--port", str(port)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    try:
        if not wait_health(HOST, port):
            print("bench: FAIL — our server never answered /health on %d" % port)
            return 1

        # --- throughput -------------------------------------------------------
        print("  throughput (single client, connection-per-request, sequential):")
        ours = measure(HOST, port, "ours (envs/counter.c)")
        print(ours)
        if args.ref_url:
            rhost, rport = _split_url(args.ref_url)
            ref = measure(rhost, rport, "reference (uvicorn)")
            if ref is None:
                print("  %-26s did not answer at %s — UNMEASURED HERE"
                      % ("reference (uvicorn)", args.ref_url))
            else:
                print(ref)
        else:
            print("  %-26s UNMEASURED HERE (no reference venv running; "
                  "sh interop/setup.sh, then interop/bench.sh)"
                  % "reference (uvicorn)")
        print()

        # --- the gate ---------------------------------------------------------
        print("  RSS under %d connection-per-request steps (the only gate):"
              % CHURN_REQUESTS)
        ok, baseline, samples = churn_gate(HOST, port, proc.pid)
        print("    baseline %6d KiB" % baseline)
        for i, v in samples:
            print("    %6d reqs  %6d KiB  (%+d)" % (i, v, v - baseline))
        peak = max(v for _, v in samples) if samples else baseline
        print("    peak delta %+d KiB, slack %d KiB" % (peak - baseline, RSS_SLACK_KB))
        print()

        if ok:
            print("bench: RSS stayed flat under sustained load — no leak. "
                  "(Throughput above is scale, not a verdict; see the header "
                  "for what is deliberately not measured.)")
            return 0
        print("bench: FAIL — RSS grew by %d KiB (slack %d), which is a leak "
              "under churn" % (peak - baseline, RSS_SLACK_KB))
        return 1
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()


def _split_url(url):
    u = url.split("://", 1)[-1]
    hostport = u.split("/", 1)[0]
    if ":" in hostport:
        h, p = hostport.rsplit(":", 1)
        return h, int(p)
    return hostport, 80


if __name__ == "__main__":
    sys.exit(main())
