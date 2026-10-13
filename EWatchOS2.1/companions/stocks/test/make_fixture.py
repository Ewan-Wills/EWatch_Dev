#!/usr/bin/env python3
"""Record real prices for a while, then write an ewsimrec script that replays
them into the Stocks app in the Mac simulator (tools/ewsim_host).

TEST DATA: every ticker's status is forced to TEST, so the watch shows a
magenta "TEST DATA" pill. The prices themselves are real (recorded from the
sources below at the time stamped in the script header) but replayed offline,
so the footage must never be presented as live.

    python3 make_fixture.py OUT.ewt [--record 100] [--tickers BTC,GOLD,SPX,NVDA,ETH,TSLA]
            [--plan ui|clip]

--plan ui   : walks every zoom level, every ticker, chip tap, auto-cycle, with snaps
--plan clip : the video plan (1M per-second, one zoom change, 6 tickers), no snaps
"""
import argparse
import datetime as dt
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import stocks_feed as sf  # noqa: E402


def record(feed, secs):
    ticks = []
    poller = sf.LivePoller(feed, lambda sym, t, v: ticks.append((t, sym, v)), 1.0, 1.0).start()
    time.sleep(secs)
    poller.stop.set()
    time.sleep(0.5)
    return sorted(ticks)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--record", type=float, default=100.0, help="seconds of live polling")
    ap.add_argument("--replay", type=float, default=30.0, help="last N seconds are replayed as live ticks")
    ap.add_argument("--tickers", default="BTC,GOLD,SPX,NVDA,ETH,TSLA")
    ap.add_argument("--plan", choices=("ui", "clip"), default="ui")
    a = ap.parse_args()

    syms = [s.strip().upper() for s in a.tickers.split(",")]
    feed = sf.Feed(syms, cache=False, stock_poll=1.0)
    print("history ...", file=sys.stderr)
    for s in feed.syms:
        feed.refresh_history(s)
    print(f"recording {a.record:.0f} s of live quotes ...", file=sys.stderr)
    ticks = record(feed, a.record)
    if not ticks:
        sys.exit("no live ticks recorded: sources down?")
    t_split = ticks[-1][0] - a.replay
    with feed.lock:                                   # polled ticks before the split = history
        for s in feed.syms:
            feed.ticks[s] = [(t, v) for t, v in feed.ticks[s] if t <= t_split]
    hist = [sf.encode_now(t_split)] + feed.meta_lines(status_override="TEST")
    for s in feed.syms:
        hist += feed.hist_lines(s)
    replay = sorted((t, s, v) for t, s, v in ticks if t > t_split)
    srcs = sorted(set(v for k, v in feed.used.items()))

    out = [f"# module test: build with EW_APPS=stocks",
           f"# TEST DATA fixture, generated {dt.datetime.now().isoformat(timespec='seconds')} by make_fixture.py.",
           f"# Real prices from {', '.join(srcs)} recorded live, replayed OFFLINE; status forced to TEST",
           f"# (the watch shows a magenta TEST DATA pill). Never present this footage as live data.",
           "goto Stocks", "expect screen Stocks", "wait 300", "rawq >>CLEAR"]
    out += ["rawq " + l for l in hist]
    out += ["wait 400"]

    # plan: (offset seconds into the replay, step)
    if a.plan == "ui":
        plan = [(2.0, "snap btc_1m"), (3.0, "swipe d"), (4.5, "snap btc_5m"), (5.0, "swipe d"),
                (6.5, "snap btc_1h"), (7.0, "swipe d"), (8.5, "snap btc_1d"), (9.0, "swipe d"),
                (10.5, "snap btc_1w"), (11.0, "swipe d"), (12.5, "snap btc_1mo"),
                (13.0, "tap 22 113"), (14.0, "swipe l"), (15.5, "snap gold_1m"),
                (16.0, "swipe l"), (17.5, "snap spx_1m"), (18.0, "tap 139 113"), (19.5, "snap spx_1d"),
                (20.0, "swipe l"), (21.5, "snap nvda_1d"), (22.0, "swipe u"), (23.0, "swipe u"),
                (24.5, "snap nvda_5m"), (25.0, "long 120 190 900"), (26.5, "snap auto_on"),
                (27.0, "tap 40 190"), (28.5, "snap prev_tap")]
    else:
        plan = [(5.0, "swipe d"), (9.0, "swipe u"), (9.6, "swipe l"), (13.6, "swipe l"),
                (17.6, "swipe l"), (21.6, "swipe l"), (25.6, "swipe l")]
    events = [(t_split + off, "step", st) for off, st in plan]
    events += [(t, "pt", (s, v)) for t, s, v in replay]
    events.sort(key=lambda e: (e[0], e[1] != "pt"))
    now = t_split
    for t, kind, x in events:
        if t > now:
            ms = int(round((t - now) * 1000))
            if ms > 0:
                out.append(f"wait {ms}")
            now = t
        if kind == "pt":
            out.append("rawq " + sf.encode_pt(x[0], t, x[1], sf.CATALOG[x[0]]["dec"]))
        else:
            out.append(x)
    out += ["wait 1000", "expect screen Stocks", "expect noerr"]
    with open(a.out, "w") as f:
        f.write("\n".join(out) + "\n")
    n_pt = sum(1 for e in events if e[1] == "pt")
    print(f"wrote {a.out}: {len(hist)} setup lines, {n_pt} live ticks over {a.replay:.0f} s; "
          f"sources {srcs}; status {dict((s, feed.compute_status(s)) for s in feed.syms)}", file=sys.stderr)


if __name__ == "__main__":
    main()
