#!/usr/bin/env python3
"""Turn a capture (capture.py, real prices) into an ewsimrec script that plays it
back in real time, labelled REPLAY on the watch (simulator builds only accept it).

    python3 replay.py fixtures/capture-YYYYMMDD-HHMM.json OUT.ewt [--start 200] [--secs 29]
            [--plan "0:BTC:0,5:BTC:1,9:BTC:0,10:GOLD:0,14:SPX:1,18:NVDA:0,22:ETH:0,25.5:TSLA:0"]

--start: seconds into the capture where playback begins. Live points before it
become the 1M/5M history (with the fetched history), points after it are sent at
their real times. --plan: "seconds:SYM:zoom" items, sent as >>VIEW frames.
"""
import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import stocks_feed as sf  # noqa: E402

PLAN = "0:BTC:0,5:BTC:1,9:BTC:0,10:GOLD:0,14:SPX:1,18:NVDA:0,22:ETH:0,25.5:TSLA:0"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("out")
    ap.add_argument("--start", type=float, default=200.0)
    ap.add_argument("--secs", type=float, default=29.0)
    ap.add_argument("--plan", default=PLAN)
    ap.add_argument("--settle", type=int, default=1500, help="ms between setup and playback")
    a = ap.parse_args()

    cap = json.load(open(a.capture))
    syms = list(cap["tickers"])
    ticks = [(t, s, v) for t, s, v in cap["ticks"]]
    t_first = min(t for t, _, _ in ticks)
    t_split = t_first + a.start
    feed = sf.Feed(syms, cache=False)
    for s in syms:
        feed.hist[s] = {int(r): [tuple(p) for p in pts] for r, pts in cap["history"][s].items()}
        feed.ticks[s] = [(t, v) for t, ss, v in ticks if ss == s and t <= t_split]
    # the watch clock must read t_split when playback starts, i.e. after the settle wait
    setup = [">>CLEAR", f">>NOW {int(round(t_split - a.settle / 1000.0))} {cap['tz_offset_s']}"]
    for s in syms:
        c = cap["tickers"][s]
        setup.append(sf.encode_meta(s, c["color"], c["dec"], "REPLAY", c["name"]))
    for s in syms:
        setup += feed.hist_lines(s)
    plan = []
    for item in a.plan.split(","):
        off, sym, z = item.split(":")
        plan.append((float(off), f">>VIEW {sym} {int(z)}"))

    out = ["# module test: build with EW_APPS=stocks",
           f"# REPLAY of real prices captured {cap['captured_start']} .. {cap['captured_end']}",
           "# live sources: " + ", ".join(f"{s}={v['live_source']}" for s, v in cap["tickers"].items()),
           f"# playback starts {a.start:.0f} s into the capture, real-time pacing; the watch shows REPLAY",
           "goto Stocks", "expect screen Stocks", "wait 300"]
    out += ["rawq " + l for l in setup]
    first = [l for off, l in plan if off == 0]
    out += ["rawq " + l for l in first] + [f"wait {a.settle}"]

    events = [(t_split + off, 0, l) for off, l in plan if off > 0]
    for t, s, v in ticks:
        if t_split < t <= t_split + a.secs:
            events.append((t, 1, sf.encode_pt(s, t, v, cap["tickers"][s]["dec"])))
    events.sort()
    now = t_split
    for t, _, l in events:
        ms = int(round((t - now) * 1000))
        if ms > 0:
            out.append(f"wait {ms}")
            now += ms / 1000.0
        out.append("rawq " + l)
    rest = int(round((t_split + a.secs - now) * 1000))
    if rest > 0:
        out.append(f"wait {rest}")
    out += ["expect screen Stocks", "expect noerr"]
    open(a.out, "w").write("\n".join(out) + "\n")
    n = sum(1 for e in events if e[1] == 1)
    print(f"wrote {a.out}: {len(setup)} setup lines, {n} live points over {a.secs:.0f} s, "
          f"playback from {a.start:.0f} s; setup ends at +{a.settle} ms", file=sys.stderr)


if __name__ == "__main__":
    main()
