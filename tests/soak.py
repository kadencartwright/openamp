#!/usr/bin/env python3
"""Soak test for a running OpenAmp engine (the 60-minute no-xrun test).

Streams the engine's telemetry at 30 Hz (every telemetry window, so the
per-window DSP maximum is never missed) for --minutes, then prints a verdict:

  * xruns and deadline misses during the run (deltas, startup excluded)
  * worst DSP load in any window, and how many callbacks exceeded 50 / 75 %
  * RT-thread allocations, output overs, graph generation changes

Exit status 0 = pass (no xruns, no deadline misses, no RT allocations,
worst load below --max-load), 1 = fail, 2 = could not talk to the engine.

  openamp-soak --minutes 60 --max-load 60            # on the laptop, rig playing
  openamp-soak --socket /run/user/1000/openamp/engine.sock --minutes 1
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--socket", default=os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), "openamp", "engine.sock"))
    ap.add_argument("--minutes", type=float, default=60.0)
    ap.add_argument("--max-load", type=float, default=60.0, help="fail if any window exceeds this DSP load %% (60 = 40%% headroom)")
    ap.add_argument("--warmup", type=float, default=3.0, help="seconds ignored at the start")
    ap.add_argument("--log", help="write one CSV line per second here")
    ap.add_argument("--ctl", default=shutil.which("openamp-ctl") or "openamp-ctl")
    a = ap.parse_args()

    proc = subprocess.Popen([a.ctl, "--socket", a.socket, "watch", "30"], stdout=subprocess.PIPE, text=True)
    assert proc.stdout is not None
    log = open(a.log, "w") if a.log else None
    if log:
        log.write("t_s,load_avg_pct,load_max_pct,xruns,deadline_misses,state\n")

    start = time.monotonic()
    end = start + a.warmup + a.minutes * 60
    base = None
    worst = 0.0
    worst_at = 0.0
    last = None
    gens = set()
    next_report = start + 60
    next_log = start
    try:
        for line in proc.stdout:
            now = time.monotonic()
            try:
                t = json.loads(line)
            except json.JSONDecodeError:
                continue
            if now - start < a.warmup:
                continue
            if base is None:
                base = t
            last = t
            gens.add(t.get("generation"))
            if t.get("load_max_pct", 0) > worst:
                worst, worst_at = t["load_max_pct"], now - start
            if log and now >= next_log:
                next_log = now + 1
                log.write(f"{now - start:.1f},{t['load_avg_pct']:.2f},{t['load_max_pct']:.2f},{t['xruns']},{t['deadline_misses']},{t['state']}\n")
                log.flush()
            if now >= next_report:
                next_report = now + 60
                print(f"[{(now - start) / 60:5.1f} min] xruns +{t['xruns'] - base['xruns']}  "
                      f"misses +{t['deadline_misses'] - base['deadline_misses']}  worst load {worst:.1f}%", flush=True)
            if now >= end:
                break
    finally:
        proc.terminate()
        if log:
            log.close()

    if base is None or last is None:
        print("openamp-soak: no telemetry from the engine (is it running? --socket?)", file=sys.stderr)
        return 2

    d = lambda k: last[k] - base[k]
    hist = [x - y for x, y in zip(last["load_histogram"], base["load_histogram"])]
    calls = sum(hist) or 1
    elapsed = (time.monotonic() - start - a.warmup) / 60
    rep = {
        "minutes": round(elapsed, 2),
        "sample_rate": last["sample_rate"],
        "block": last["block_size"],
        "host_block": last["host_block"],
        "callbacks": d("callbacks"),
        "xruns": d("xruns"),
        "deadline_misses": d("deadline_misses"),
        "rt_allocations": d("rt_allocations"),
        "bad_block_sizes": d("bad_block_sizes"),
        "worst_load_pct": round(worst, 1),
        "worst_load_at_s": round(worst_at, 1),
        "callbacks_over_50pct": hist[2] + hist[3] + hist[4] + hist[5],
        "callbacks_over_75pct": hist[3] + hist[4] + hist[5],
        "callbacks_over_100pct": hist[5],
        "pct_callbacks_over_50": round(100 * (hist[2] + hist[3] + hist[4] + hist[5]) / calls, 4),
        "output_overs": [x - y for x, y in zip(last.get("output_overs", []), base.get("output_overs", []))],
        "graph_generations_seen": sorted(g for g in gens if g is not None),
        "state": last["state"],
    }
    ok = (rep["xruns"] == 0 and rep["deadline_misses"] == 0 and rep["rt_allocations"] == 0
          and worst < a.max_load and elapsed >= a.minutes * 0.99)
    rep["verdict"] = "PASS" if ok else "FAIL"
    print(json.dumps(rep, indent=2))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
