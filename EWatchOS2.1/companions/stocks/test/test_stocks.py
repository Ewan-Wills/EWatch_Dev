#!/usr/bin/env python3
"""Host checks for the Stocks companion + the watch's protocol parser.

    python3 companions/stocks/test/test_stocks.py      (from EWatchOS2.1/)

- builds store_host from the firmware's own stocks_store.cpp (clang++)
- encoder -> C++ parser round trip, live bucketing cross-check (Python bucket()
  vs the watch's seriesAddLive), window / axis / price formatting
- source fallback and backoff with fake sources (no network), market hours
- failing controls: mutated encoder / bucketing / corrupted lines MUST be
  caught by the same checks (if a control passes, the checker is dead)
No network is used.
"""
import datetime as dt
import json
import os
import random
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
COMP = os.path.dirname(HERE)
MOD = os.path.join(COMP, "..", "..", "src", "apps", "modules", "stocks")
sys.path.insert(0, COMP)
import stocks_feed as sf  # noqa: E402

BIN = os.path.join(tempfile.gettempdir(), "ewatch_stocks_store_host")


def build():
    src = [os.path.join(HERE, "store_host.cpp"), os.path.join(MOD, "stocks_store.cpp")]
    newest = max(os.path.getmtime(p) for p in src + [os.path.join(MOD, "stocks_store.h")])
    if not os.path.exists(BIN) or os.path.getmtime(BIN) < newest:
        subprocess.run(["xcrun", "clang++", "-std=c++17", "-O1", "-Wall", "-Werror", "-I", MOD,
                        "-o", BIN] + src, check=True)


def run(lines):
    """Feed lines to store_host, return the parsed JSON replies (one per line/directive)."""
    p = subprocess.run([BIN], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True)
    return [json.loads(l) for l in p.stdout.splitlines() if l.strip()]


def dump(lines):
    return run(lines + ["#dump"])[-1]


# ------------------------------------------------------------ checkers (shared with controls)
def check_roundtrip(points, dec, enc=sf.encode_hist, res=3, sym="TST"):
    """Encode points, parse in C++, compare. Returns a list of problems ('' = ok)."""
    lines = enc(sym, res, points, dec)
    probs = [f"line too long ({len(l)})" for l in lines if len(l) > sf.LINE_MAX]
    d = dump(lines)
    if d["count"] != 1:
        return probs + ["ticker missing"]
    s = d["tickers"][0]["series"][res]
    want = sorted(points)[-sf.MAX_PTS:]
    if s["n"] != len(want):
        probs.append(f"n {s['n']} != {len(want)}")
    tol = 0.5 * 10 ** -dec + abs(max(v for _, v in want)) * 1.2e-7   # print rounding + float32
    for k, (t, v) in enumerate(want[:s["n"]]):
        if s["t"][k] != t:
            probs.append(f"t[{k}] {s['t'][k]} != {t}"); break
        if abs(s["v"][k] - v) > tol:
            probs.append(f"v[{k}] {s['v'][k]} != {v}"); break
    return probs


def check_live_bucketing(ticks, bucket_fn=sf.bucket):
    """Send PT lines; each zoom level on the watch must equal bucket_fn(ticks, step)."""
    lines = [">>META LIV 112233 2 LIVE Live"] + [sf.encode_pt("LIV", t, v, 2) for t, v in ticks]
    d = dump(lines)
    probs = []
    for res, (lab, _span, step) in enumerate(sf.RES):
        s = d["tickers"][0]["series"][res]
        want = bucket_fn([(t, round(v, 2)) for t, v in ticks], step)[-sf.MAX_PTS:]
        got = list(zip(s["t"], s["v"]))
        if len(got) != len(want) or any(a[0] != b[0] or abs(a[1] - b[1]) > 0.006 for a, b in zip(got, want)):
            probs.append(f"{lab}: watch {got[:3]}..({len(got)}) != python {want[:3]}..({len(want)})")
    return probs


def gappy_series(seed, step=300, sessions=3, per=78, base=7800.0):
    rnd = random.Random(seed)
    pts, t, v = [], 1791811800, base
    for _ in range(sessions):
        for i in range(per):
            v += rnd.gauss(0, 2.5)
            pts.append((t + i * step, round(v, 2)))
        t += 86400
    return pts


# ------------------------------------------------------------ tests
class Encoder(unittest.TestCase):
    def test_roundtrip_gappy_sessions(self):
        for seed in range(5):
            pts = gappy_series(seed)
            self.assertEqual(check_roundtrip(pts, 2), [], f"seed {seed}")

    def test_roundtrip_continuous_and_big_values(self):
        rnd = random.Random(7)
        pts, v = [], 83356.88
        for i in range(180):
            v += rnd.gauss(0, 4)
            pts.append((1791906000 + i, round(v, 2)))
        self.assertEqual(check_roundtrip(pts, 2, res=0), [])

    def test_lines_short_and_modes(self):
        lines = sf.encode_hist("BTC", 4, gappy_series(1, step=3600, per=7), 2)
        self.assertTrue(lines[0].split()[3] == "R")
        self.assertTrue(all(l.split()[3] == "A" for l in lines[1:]))
        self.assertTrue(all(len(l) <= sf.LINE_MAX for l in lines))

    def test_meta_name_with_spaces_and_status(self):
        d = dump([sf.encode_meta("SPX", "4C9BFF", 2, "CLOSED", "S&P 500"),
                  sf.encode_meta("GOLD", "FFC93C", 2, "PROXY", "Gold (PAXG)")])
        t = d["tickers"]
        self.assertEqual((t[0]["name"], t[0]["status"]), ("S&P 500", 3))
        self.assertEqual((t[1]["name"], t[1]["status"]), ("Gold (PAXG)", 4))
        self.assertEqual(t[0]["accent"], ((0x4C & 0xF8) << 8) | ((0x9B & 0xFC) << 3) | (0xFF >> 3))

    def test_replay_status_only_when_allowed(self):
        line = sf.encode_meta("BTC", "F7931A", 2, "REPLAY", "Bitcoin")
        d = dump([line])                                  # default = live watch path
        self.assertEqual(d["count"], 0)                   # whole META rejected
        d = dump(["#replay 1", line])
        self.assertEqual((d["count"], d["tickers"][0]["status"]), (1, 6))
        d = dump(["#replay 1", sf.encode_meta("X", "112233", 2, "TEST", "x")])
        self.assertEqual(d["tickers"][0]["status"], 5)    # TEST stays TEST

    def test_legacy_tick_still_parses(self):
        d = dump([">>TICK AAPL 182.5200 1.3400 5 180.1 181.0 181.8 182.1 182.52"])
        t = d["tickers"][0]
        self.assertAlmostEqual(t["price"], 182.52, places=3)
        self.assertEqual(t["hasLegacyPct"], 1)
        self.assertEqual((t["series"][5]["n"], t["series"][5]["untimed"]), (5, 1))

    def test_price_not_overridden_by_older_daily_bar(self):
        d = dump([">>HIST X 2 R 1791906000 60 2 100.00 101.00",      # intraday, newer
                  ">>HIST X 5 R 1791800000 86400 1 95.00"])           # older daily close
        self.assertAlmostEqual(d["tickers"][0]["price"], 101.0)

    def test_garbage_rejected(self):
        r = run([">>HIST X 9 R 1 1 1 5", ">>PT X abc 1", ">>NOW", "hello", ">>BOGUS 1"])
        self.assertEqual([x["ok"] for x in r], [0, 0, 0, 0] if len(r) == 4 else [0, 0, 0, 0, 0])


class Bucketing(unittest.TestCase):
    def test_python_bucket(self):
        self.assertEqual(sf.bucket([(10, 1), (11, 2), (14.9, 3), (15, 4), (9.5, 0)], 5),
                         [(5, 0), (10, 3), (15, 4)])

    def test_watch_matches_python_per_second_ticks(self):
        rnd = random.Random(3)
        t, ticks, v = 1791906000, [], 2500.0
        for _ in range(400):
            t += rnd.choice([0, 1, 1, 1, 2, 7])      # repeats, gaps
            v += rnd.gauss(0, 0.4)
            ticks.append((t, v))
        self.assertEqual(check_live_bucketing(ticks), [])

    def test_live_point_extends_unaligned_history(self):
        d = dump([">>HIST S 4 R 1791898200 3600 2 1.00 2.00",       # 10:30 / 11:30 ET style bars
                  ">>PT S 1791901900 3.00",                          # inside the last bar's hour
                  ">>PT S 1791905500 4.00"])                         # next bucket
        s = d["tickers"][0]["series"][4]
        self.assertEqual(s["t"], [1791898200, 1791901800, 1791903600])   # aligned hour
        self.assertEqual(s["v"], [1.0, 3.0, 4.0])


class WindowAxis(unittest.TestCase):
    def test_live_1m_labels_and_end(self):
        t0 = 1791906000                                  # 15:40:00 UTC
        lines = [">>NOW %d 3600" % t0, ">>META B F7931A 2 LIVE B"]
        lines += ["#ms 0"] + [sf.encode_pt("B", t0 - 59 + i, 100 + i, 2) for i in range(60)]
        lines += ["#ms 2500", "#window B 0"]
        w = run(lines)[-1]
        self.assertEqual((w["ok"], w["live"], w["compressed"]), (1, 1, 0))
        self.assertAlmostEqual(w["end"], t0 + 2.5, places=2)
        self.assertEqual([l["t"] for l in w["labels"]], ["16:39:15", "16:39:30", "16:39:45", "16:40:00"])
        # the newest point sits 2.5 s left of the right edge: smooth scroll
        self.assertAlmostEqual(w["x"][-1], 227 * (1 - 2.5 / 60), places=1)

    def test_stale_feed_is_not_live(self):
        lines = [">>NOW 1791906000 0", ">>META B F7931A 2 LIVE B", "#ms 0", ">>PT B 1791906000 1.00",
                 "#ms 31000", "#window B 0"]
        self.assertEqual(run(lines)[-1]["live"], 0)

    def test_sessions_compress(self):
        lines = sf.encode_hist("S", 3, gappy_series(2)[-120:], 2) + ["#window S 3"]
        w = run(lines)[-1]
        self.assertEqual((w["ok"], w["compressed"]), (1, 1))
        self.assertTrue(all(l["t"].endswith(":00") or l["t"].endswith(":30") for l in w["labels"]))
        lines = sf.encode_hist("C", 3, [(1791820800 + i * 900, 1.0 + i) for i in range(96)], 2)
        w = run(lines + ["#window C 3"])[-1]
        self.assertEqual(w["compressed"], 0)
        # 1791820800 = 16:00 UTC; window starts 15:45; 6 h ticks
        self.assertEqual([l["t"] for l in w["labels"]], ["18:00", "00:00", "06:00", "12:00"])

    def test_week_month_labels(self):
        self.assertEqual(run(["#time 1791849600 2"])[0]["time"], "Tue")    # 2026-10-13
        self.assertEqual(run(["#time 1791849600 3"])[0]["time"], "13 Oct")
        self.assertEqual(run(["#time 1791906303 0"])[0]["time"], "15:45:03")

    def test_price_format(self):
        cases = [(83356.88, 2, ",", "83,356.88"), (7789.25, 2, ",", "7,789.25"),
                 (225.03, 2, ",", "225.03"), (-1234.5, 1, ",", "-1,234.5"),
                 (83356.88, 2, "0", "83356.88"), (999999.5, 0, ",", "1,000,000")]
        for v, d, s, want in cases:
            self.assertEqual(run([f"#price {v} {d} {s}"])[0]["price"], want)

    def test_view_and_auto(self):
        d = dump([">>META A 112233 2 LIVE A", ">>META B 112233 2 LIVE B", ">>VIEW B 3", ">>AUTO 5"])
        self.assertEqual(d["nav"], {"pending": 3, "tick": 1, "res": 3, "auto": 5})


class FakeSrc:
    def __init__(self, name, fail=False, price=100.0, realtime=True, market="REG_MKT"):
        self.name, self.fail, self.price, self.rt, self.market = name, fail, price, realtime, market
        self.calls = 0

    def quotes(self, ids):
        self.calls += 1
        if self.fail:
            raise sf.FetchError(f"HTTP 429 from {self.name}")
        return {i: dict(price=self.price, t=1791906000 + self.calls, realtime=self.rt, market=self.market)
                for i in ids}

    def bars(self, i, res):
        self.calls += 1
        if self.fail:
            raise sf.FetchError(f"HTTP 429 from {self.name}")
        return [(1791906000 + k * 60, self.price + k) for k in range(60)]


class Sources(unittest.TestCase):
    def feed(self, crypto, us, syms=("BTC", "NVDA")):
        return sf.Feed(list(syms), sources={"crypto": crypto, "us": us}, cache=False, stock_poll=0)

    def test_fallback_to_second_source(self):
        a, b = FakeSrc("binance", fail=True), FakeSrc("coinbase", price=200)
        f = self.feed([a, b], [FakeSrc("cnbc")], syms=("BTC",))
        f.refresh_history("BTC", levels=(2,))
        self.assertEqual(f.used[("BTC", "hist2")], "coinbase")
        got = f.poll_live()
        self.assertEqual([(s, p) for s, _, p in got], [("BTC", 200)])
        self.assertEqual(f.used[("BTC", "live")], "coinbase")

    def test_partial_coverage_falls_through_per_ticker(self):
        cn = FakeSrc("cnbc", fail=True)
        nq = FakeSrc("nasdaq", price=50)          # has NVDA, not SPX (CATALOG SPX nasdaq=None)
        yh = FakeSrc("yahoo", price=60)
        f = self.feed([FakeSrc("binance")], [cn, nq, yh], syms=("NVDA", "SPX"))
        with mock.patch.object(sf, "us_market_open", return_value=True):
            got = dict((s, p) for s, _, p in f.poll_live())
        self.assertEqual(got, {"NVDA": 50, "SPX": 60})

    def test_all_sources_fail_no_data_invented(self):
        f = self.feed([FakeSrc("binance", True), FakeSrc("coinbase", True), FakeSrc("kraken", True)],
                      [FakeSrc("cnbc", True)], syms=("BTC",))
        f.refresh_history("BTC")
        self.assertEqual(f.poll_live(), [])
        self.assertEqual(f.hist_lines("BTC"), [])
        self.assertEqual(f.hist["BTC"], {})

    def test_closed_market_sends_no_ticks_and_says_closed(self):
        f = self.feed([FakeSrc("binance")], [FakeSrc("cnbc", market="POST_MKT")], syms=("NVDA",))
        with mock.patch.object(sf, "us_market_open", return_value=False):
            self.assertEqual(f.poll_live(), [])
            self.assertEqual(f.compute_status("NVDA"), "CLOSED")
        f2 = self.feed([FakeSrc("binance")], [FakeSrc("cnbc", realtime=False)], syms=("NVDA",))
        with mock.patch.object(sf, "us_market_open", return_value=True):
            f2.poll_live()
            self.assertEqual(f2.compute_status("NVDA"), "DELAYED")

    def test_status_kinds(self):
        f = self.feed([FakeSrc("binance")], [FakeSrc("cnbc", realtime=False)], syms=("BTC", "GOLD", "OIL"))
        with mock.patch("time.time", return_value=1791906010):
            f.poll_live()
            self.assertEqual([f.compute_status(s) for s in ("BTC", "GOLD", "OIL")], ["LIVE", "PROXY", "DELAYED"])

    def test_http_backoff_skips_host(self):
        h = sf.Http()
        err = sf.urllib.error.HTTPError("u", 429, "Too Many", {}, None)
        with mock.patch.object(sf.urllib.request, "urlopen", side_effect=err) as m:
            with self.assertRaises(sf.FetchError):
                h.get("https://query1.finance.yahoo.com/x")
            with self.assertRaisesRegex(sf.FetchError, "backing off"):
                h.get("https://query1.finance.yahoo.com/y")
            self.assertEqual(m.call_count, 1)

    def test_market_hours(self):
        def utc(y, mo, d, h, mi):
            return dt.datetime(y, mo, d, h, mi, tzinfo=dt.timezone.utc).timestamp()
        # BST: US open 13:30-20:00 UTC (= 14:30-21:00 UK)
        self.assertFalse(sf.us_market_open(utc(2026, 10, 13, 13, 29)))
        self.assertTrue(sf.us_market_open(utc(2026, 10, 13, 13, 30)))
        self.assertTrue(sf.us_market_open(utc(2026, 10, 13, 19, 59)))
        self.assertFalse(sf.us_market_open(utc(2026, 10, 13, 20, 0)))
        self.assertFalse(sf.us_market_open(utc(2026, 10, 17, 15, 0)))     # Saturday
        self.assertTrue(sf.us_market_open(utc(2026, 12, 8, 14, 30)))      # winter: 14:30 UTC

    def test_slow_stock_source_does_not_stall_crypto(self):
        import threading, time as _t

        class Slow(FakeSrc):
            def quotes(self, ids):
                _t.sleep(1.5)
                return super().quotes(ids)
        f = self.feed([FakeSrc("binance")], [Slow("cnbc")], syms=("BTC", "NVDA"))
        seen = []
        with mock.patch.object(sf, "us_market_open", return_value=True):
            p = sf.LivePoller(f, lambda s, t, v: seen.append((_t.time(), s)), 0.2, 0.2).start()
            t0 = _t.time()
            _t.sleep(1.0)
            p.stop.set()
        btc = [t - t0 for t, s in seen if s == "BTC"]
        self.assertGreaterEqual(len(btc), 3, seen)          # crypto kept its 0.2 s pace
        self.assertFalse(any(s == "NVDA" for _, s in seen))  # the slow one had not answered yet

    def test_nasdaq_leaves_index_quotes_to_others(self):
        h = sf.Http()
        info = {"data": {"primaryData": {"lastSalePrice": "$1.50", "isRealTime": True}, "marketStatus": "Open"}}
        with mock.patch.object(h, "get", return_value=info) as g:
            q = sf.Nasdaq(h).quotes([("NVDA", "stocks"), ("NDX", "index")])
        self.assertEqual(list(q), [("NVDA", "stocks")])
        self.assertEqual(g.call_count, 1)

    def test_iso_times(self):
        self.assertEqual(sf._iso("2026-10-13T11:45:03.000-0400"), 1791906303.0)
        self.assertAlmostEqual(sf._iso("2026-10-13T15:44:36.136352217Z"), 1791906276.136352, places=5)


class FailingControls(unittest.TestCase):
    """Each control breaks something on purpose; the checkers above must notice."""

    def test_control_encoder_off_by_one_step(self):
        def bad(sym, res, pts, dec, chunk=20):
            return [l.replace(" 300 ", " 301 ", 1) for l in sf.encode_hist(sym, res, pts, dec, chunk)]
        self.assertNotEqual(check_roundtrip(gappy_series(0), 2, enc=bad), [])

    def test_control_encoder_drops_a_value(self):
        def bad(sym, res, pts, dec, chunk=20):
            out = sf.encode_hist(sym, res, pts, dec, chunk)
            p = out[1].split()
            out[1] = " ".join(p[:6] + [str(int(p[6]) - 1)] + p[7:-1])
            return out
        self.assertNotEqual(check_roundtrip(gappy_series(0), 2, enc=bad), [])

    def test_control_rounding_too_coarse(self):
        def bad(sym, res, pts, dec, chunk=20):
            return sf.encode_hist(sym, res, pts, 0, chunk)
        self.assertNotEqual(check_roundtrip(gappy_series(0), 2, enc=bad), [])

    def test_control_unaligned_bucketing(self):
        def bad_bucket(points, step):
            out = []
            for t, v in sorted(points):
                b = int(t) - (int(t) + 1) % step       # shifted buckets
                if out and out[-1][0] == b:
                    out[-1] = (b, v)
                else:
                    out.append((b, v))
            return out
        ticks = [(1791906000 + i, 100 + i * 0.1) for i in range(30)]
        self.assertNotEqual(check_live_bucketing(ticks, bucket_fn=bad_bucket), [])

    def test_control_dead_parser(self):
        # if the C++ side ignored every line, the round trip must fail
        self.assertNotEqual(check_roundtrip(gappy_series(0), 2,
                                            enc=lambda *a, **k: [">>NOPE"]), [])


if __name__ == "__main__":
    build()
    unittest.main(verbosity=1)
