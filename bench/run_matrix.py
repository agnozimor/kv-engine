#!/usr/bin/env python3
"""Runs the full benchmark matrix and appends one CSV row per run.

  bench/run_matrix.py --bench build-rel/bench/kv_bench --out bench/results/matrix.csv

Safe to stop and restart: runs already in the CSV are skipped. The fast modes
(memory, none, periodic) go first, then EveryWrite, whose every write waits for
a real fdatasync (~2.6 ms on the dev VM). EveryWrite with 1M ops at 50% reads
would take ~22 minutes per run (~26 h in total), so it needs --include-slowest.

Throughput and latency are measured in separate runs (latency=0/1), because
timing each op slows it down. Under EveryWrite the clock's cost is negligible,
so those runs measure both at once.
"""

import argparse
import csv
import itertools
import os
import subprocess
import sys
import time

ENGINES = ["mutex", "shared", "mutex16", "mutex64", "sharded16", "sharded64"]
THREADS = [1, 2, 4, 8]
READ_RATIOS = ["0.50", "0.95"]
KEY = ["engine", "durability", "threads", "ops", "read_ratio", "latency", "rep"]
VALUES = ["seconds", "ops_per_sec", "p50_ns", "p99_ns", "p999_ns", "status"]


def matrix(reps, include_slowest):
    # Repetitions are the outer loop, so a busy spell on the host hits one run
    # of many configs instead of all three runs of a few.
    for ops in (100_000, 1_000_000):
        for rep, lat, dur, rr, t, e in itertools.product(
            range(reps), (0, 1), ("memory", "none", "periodic"), READ_RATIOS, THREADS, ENGINES
        ):
            yield e, dur, t, ops, rr, lat, rep
    slow = [(100_000, "0.95"), (100_000, "0.50"), (1_000_000, "0.95")]
    if include_slowest:
        slow.append((1_000_000, "0.50"))
    for ops, rr in slow:
        for rep, t, e in itertools.product(range(reps), THREADS, ENGINES):
            yield e, "every", t, ops, rr, 1, rep


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bench", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--dir", default=".", help="where the log files go; must be a real disk")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--include-slowest", action="store_true")
    ap.add_argument("--limit", type=int, help="stop after this many new runs (for a quick check)")
    args = ap.parse_args()

    done = set()
    if os.path.exists(args.out):
        with open(args.out, newline="") as f:
            done = {tuple(row[k] for k in KEY) for row in csv.DictReader(f)}
    todo = [c for c in matrix(args.reps, args.include_slowest) if tuple(map(str, c)) not in done]
    todo = todo[: args.limit]
    print(f"{len(done)} runs done already, {len(todo)} to go", flush=True)

    new_file = not os.path.exists(args.out)
    start = time.time()
    bad = 0
    with open(args.out, "a", newline="") as f:
        out = csv.writer(f, lineterminator="\n")
        if new_file:
            out.writerow(KEY + VALUES)
        for i, config in enumerate(todo, 1):
            c = dict(zip(KEY, config))
            cmd = [args.bench, f"--dir={args.dir}"]
            cmd += [f"--{k.replace('_', '-')}={c[k]}" for k in KEY if k != "rep"]
            # std::shared_mutex can stall for a long time on this VM; don't
            # let one run block the rest. A timeout is recorded, not hidden.
            limit = 3600 if c["durability"] == "every" else 300
            row = {}
            try:
                p = subprocess.run(cmd, capture_output=True, text=True, timeout=limit)
                status = "ok" if p.returncode == 0 else f"exit {p.returncode}"
                row = dict(kv.split("=", 1) for kv in p.stdout.split())
            except subprocess.TimeoutExpired:
                status = "timeout"
            bad += status != "ok"
            row["status"] = status
            out.writerow([c[k] for k in KEY] + [row.get(k, "") for k in VALUES])
            f.flush()
            if i % 50 == 0 or i == len(todo):
                mins = (time.time() - start) / 60
                print(f"{i}/{len(todo)} after {mins:.1f} min, {bad} not ok", flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
