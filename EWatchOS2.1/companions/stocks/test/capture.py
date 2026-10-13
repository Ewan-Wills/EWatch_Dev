#!/usr/bin/env python3
"""Capture real market data for an offline replay (ewsim_host video / UI checks).

    python3 capture.py [--secs 240] [--tickers BTC,GOLD,SPX,NVDA,ETH,TSLA] [--out DIR]

Fetches each ticker's history for every zoom level once (at the start), then
polls the live sources (crypto/gold every 1 s, US stocks every 1 s on their own
thread) for --secs seconds. Writes fixtures/capture-YYYYMMDD-HHMM.json with the
capture window, the source that fed each ticker, the real status at capture
time, the history points and every live point (epoch, price). Nothing is
synthesised; replay.py turns it into an ewsimrec script labelled REPLAY.
"""
import argparse
import datetime as dt
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import stocks_feed as sf  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--secs", type=float, default=240.0)
    ap.add_argument("--tickers", default="BTC,GOLD,SPX,NVDA,ETH,TSLA")
    ap.add_argument("--out", default=os.path.join(HERE, "fixtures"))
    a = ap.parse_args()
    syms = [s.strip().upper() for s in a.tickers.split(",")]
    feed = sf.Feed(syms, cache=False, stock_poll=1.0)
    t_hist = time.time()
    for s in feed.syms:
        feed.refresh_history(s)
    ticks = []
    t0 = time.time()
    p = sf.LivePoller(feed, lambda sym, t, v: ticks.append((t, sym, v)), 1.0, 1.0).start()
    while time.time() - t0 < a.secs:
        time.sleep(10)
        print(f"  {time.time() - t0:5.0f} s  {len(ticks)} points", file=sys.stderr, flush=True)
    p.stop.set()
    time.sleep(0.5)
    t1 = time.time()
    iso = lambda t: dt.datetime.fromtimestamp(t).astimezone().isoformat(timespec="seconds")
    doc = {
        "what": "EWatch Stocks capture of REAL prices for offline replay (never synthesised)",
        "captured_start": iso(t0), "captured_end": iso(t1), "history_fetched": iso(t_hist),
        "tz_offset_s": int(dt.datetime.fromtimestamp(t0).astimezone().utcoffset().total_seconds()),
        "us_market_open": sf.us_market_open(t0),
        "tickers": {s: {"name": sf.CATALOG[s]["name"], "color": sf.CATALOG[s]["color"],
                        "dec": sf.CATALOG[s]["dec"], "status": feed.compute_status(s),
                        "live_source": feed.used.get((s, "live")),
                        "history_sources": {sf.RES[r][0]: feed.used.get((s, f"hist{r}"))
                                            for r in range(len(sf.RES)) if feed.used.get((s, f"hist{r}"))}}
                    for s in feed.syms},
        "history": {s: {str(r): pts for r, pts in feed.hist[s].items()} for s in feed.syms},
        "ticks": sorted([round(t, 3), s, v] for t, s, v in ticks),
    }
    os.makedirs(a.out, exist_ok=True)
    path = os.path.join(a.out, "capture-" + dt.datetime.fromtimestamp(t0).strftime("%Y%m%d-%H%M") + ".json")
    with open(path, "w") as f:
        json.dump(doc, f, separators=(",", ":"))
    per = {s: sum(1 for x in ticks if x[1] == s) for s in feed.syms}
    print(f"wrote {path}: {len(ticks)} live points {per}; sources "
          f"{ {s: v['live_source'] for s, v in doc['tickers'].items()} }", file=sys.stderr)


if __name__ == "__main__":
    main()
