#!/usr/bin/env python3
"""stocks_feed.py - EWatch Stocks companion (v2: zoom levels + live ticks).

Fetches real prices from free, keyless sources (with fallback and backoff) and
pushes them to the watch over USB serial using the protocol in
EWatchOS2.1/src/apps/modules/stocks/stocks_store.h:

    >>NOW <epoch> <tz_offset_s>
    >>META <SYM> <RRGGBB> <decimals> <LIVE|DELAYED|CLOSED|PROXY|TEST> <name>
    >>HIST <SYM> <res> <R|A> <t0> <step> <n> <v0> ... <v(n-1)>
    >>PT <SYM> <epoch> <price>
    >>VIEW <SYM|+|-> [res]      >>AUTO <secs>      >>CLEAR

Zoom levels (res): 0=1M (1 s points) 1=5M (5 s) 2=1H (1 min) 3=1D (15 min / 5 min
bars) 4=1W (1 h) 5=1MO (4 h or daily).

Honesty rules (see README):
- Prices are never invented. A source that fails is skipped; if all fail the
  ticker gets no new data and the watch shows STALE / the old data.
- Crypto is live (exchange trades, polled every second). Gold is shown via
  PAXG, a gold-backed token, labelled PROXY. US stocks and indices are LIVE
  only during US regular hours with a real-time quote; outside them CLOSED
  (last session). Futures quotes from CNBC are 10 min delayed: DELAYED.
- --fixture writes TEST status: the watch shows a magenta TEST DATA pill.

Only dependency: pyserial (only when talking to the watch). Stdlib otherwise.
"""
import argparse
import datetime as dt
import glob
import json
import os
import queue
import random
import re
import ssl
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

try:
    from zoneinfo import ZoneInfo
    NY = ZoneInfo("America/New_York")
except Exception:          # pragma: no cover
    NY = None

try:
    import serial  # pyserial
    from serial.tools import list_ports
    _HAVE_SERIAL = True
except ImportError:
    _HAVE_SERIAL = False

# label, window span (s), point step (s)  -- must match kRes in stocks_store.cpp
RES = [("1M", 60, 1), ("5M", 300, 5), ("1H", 3600, 60),
       ("1D", 86400, 900), ("1W", 604800, 3600), ("1MO", 2592000, 14400)]
MAX_PTS = 180              # watch keeps this many points per zoom level
LINE_MAX = 300             # watch console buffer is 320; keep well under
HTTP_TIMEOUT = 8
UA = ("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/122.0 Safari/537.36")
CACHE_DIR = os.path.expanduser("~/.cache/ewatch-stocks")

# Ticker catalogue. kind: crypto | proxy | us (stock/index, US hours) | fut (CNBC futures)
CATALOG = {
    "BTC":  dict(name="Bitcoin",     color="F7931A", dec=2, kind="crypto",
                 binance="BTCUSDT", coinbase="BTC-USD", kraken="XBTUSD"),
    "ETH":  dict(name="Ethereum",    color="8F8CFF", dec=2, kind="crypto",
                 binance="ETHUSDT", coinbase="ETH-USD", kraken="ETHUSD"),
    "SOL":  dict(name="Solana",      color="14F195", dec=2, kind="crypto",
                 binance="SOLUSDT", coinbase="SOL-USD", kraken="SOLUSD"),
    "GOLD": dict(name="Gold (PAXG)", color="FFC93C", dec=2, kind="proxy",
                 binance="PAXGUSDT", coinbase="PAXG-USD", kraken="PAXGUSD"),
    "SPX":  dict(name="S&P 500",     color="4C9BFF", dec=2, kind="us",
                 cnbc=".SPX", nasdaq=None, yahoo="^GSPC"),
    "NDX":  dict(name="Nasdaq 100",  color="3ECFC0", dec=2, kind="us",
                 cnbc=".NDX", nasdaq=("NDX", "index"), yahoo="^NDX"),
    "NVDA": dict(name="Nvidia",      color="76B900", dec=2, kind="us",
                 cnbc="NVDA", nasdaq=("NVDA", "stocks"), yahoo="NVDA"),
    "TSLA": dict(name="Tesla",       color="E82127", dec=2, kind="us",
                 cnbc="TSLA", nasdaq=("TSLA", "stocks"), yahoo="TSLA"),
    "AAPL": dict(name="Apple",       color="C8CCD4", dec=2, kind="us",
                 cnbc="AAPL", nasdaq=("AAPL", "stocks"), yahoo="AAPL"),
    "OIL":  dict(name="WTI Crude",   color="E0913A", dec=2, kind="fut",
                 cnbc="@CL.1", yahoo="CL=F"),
}
DEFAULT_TICKERS = "BTC,GOLD,SPX,NVDA,ETH,TSLA,NDX,AAPL,OIL"


def log(*a):
    print(*a, file=sys.stderr, flush=True)


# ---------------------------------------------------------------- pure helpers
def bucket(points, step):
    """Aligned buckets: [(t - t % step, close)] ascending; close = last value seen
    in that bucket (input order within equal t is kept). Matches the watch's
    seriesAddLive for points that arrive in order."""
    out = []
    for t, v in sorted(points, key=lambda p: p[0]):
        b = int(t) - int(t) % step
        if out and out[-1][0] == b:
            out[-1] = (b, v)
        else:
            out.append((b, v))
    return out


def window(points, span, end):
    """Points with end - span <= t <= end."""
    return [(t, v) for t, v in points if end - span <= t <= end]


def fmt_val(v, dec):
    return f"{v:.{dec}f}"


def encode_hist(sym, res, points, dec, chunk=20):
    """HIST lines for one zoom level. Runs of evenly spaced points share a t0 and
    step; a gap (e.g. overnight) starts a new chunk. First line R, rest A."""
    pts = sorted(points)[-MAX_PTS:]
    if not pts:
        return [f">>HIST {sym} {res} R 0 1 0"]
    runs, cur = [], [pts[0]]
    for p in pts[1:]:
        if len(cur) == 1 or p[0] - cur[-1][0] == cur[1][0] - cur[0][0]:
            if p[0] > cur[-1][0]:
                cur.append(p)
        else:
            runs.append(cur)
            cur = [p]
    runs.append(cur)
    lines = []
    for run in runs:
        step = run[1][0] - run[0][0] if len(run) > 1 else RES[res][2]
        i = 0
        while i < len(run):
            n = min(chunk, len(run) - i)
            while True:
                part = run[i:i + n]
                mode = "R" if not lines else "A"
                vals = " ".join(fmt_val(v, dec) for _, v in part)
                line = f">>HIST {sym} {res} {mode} {int(part[0][0])} {int(step)} {len(part)} {vals}"
                if len(line) <= LINE_MAX or n == 1:
                    break
                n -= 1
            lines.append(line)
            i += n
    return lines


def encode_meta(sym, color, dec, status, name):
    return f">>META {sym} {color} {dec} {status} {name}"


def encode_pt(sym, t, v, dec):
    return f">>PT {sym} {int(t)} {fmt_val(v, dec)}"


def encode_now(t=None):
    t = time.time() if t is None else t
    off = int(dt.datetime.fromtimestamp(t).astimezone().utcoffset().total_seconds())
    return f">>NOW {int(t)} {off}"


def us_market_open(t=None):
    """US regular session (NYSE/Nasdaq) 09:30-16:00 New York time, Mon-Fri.
    Holidays are not modelled; the source's own market flag overrides when known."""
    t = time.time() if t is None else t
    if NY is None:
        u = dt.datetime.utcfromtimestamp(t)
        mins = u.hour * 60 + u.minute
        return u.weekday() < 5 and 13 * 60 + 30 <= mins < 21 * 60   # rough, EDT
    n = dt.datetime.fromtimestamp(t, NY)
    mins = n.hour * 60 + n.minute
    return n.weekday() < 5 and 9 * 60 + 30 <= mins < 16 * 60


# ---------------------------------------------------------------- HTTP + backoff
class FetchError(Exception):
    pass


def _ssl_context():
    """PlatformIO's portable Python (what ewt re-execs into) points OpenSSL at a CA file
    from its CI build machine, so every HTTPS call fails CERTIFICATE_VERIFY_FAILED.
    Use the default store if it exists, else certifi, else the macOS system bundle."""
    p = ssl.get_default_verify_paths()
    if (p.cafile and os.path.exists(p.cafile)) or os.path.exists(p.openssl_cafile or ""):
        return ssl.create_default_context()
    cands = []
    try:
        import certifi
        cands.append(certifi.where())
    except ImportError:
        pass
    cands.append("/etc/ssl/cert.pem")
    for ca in cands:
        if os.path.exists(ca):
            return ssl.create_default_context(cafile=ca)
    return ssl.create_default_context()


class Http:
    """GET JSON with a browser UA. Per-host backoff after 429/5xx/timeouts so a
    rate-limited source is skipped (and retried later) instead of hammered."""

    def __init__(self):
        self.until = {}       # host -> epoch when it may be tried again
        self.fails = {}
        self.lock = threading.Lock()
        self.calls = 0
        self.ctx = _ssl_context()

    def get(self, url):
        host = urllib.parse.urlparse(url).netloc
        with self.lock:
            if time.time() < self.until.get(host, 0):
                raise FetchError(f"{host} backing off")
        req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "application/json"})
        self.calls += 1
        try:
            with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT, context=self.ctx) as r:
                raw = r.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as e:
            if e.code in (418, 429, 500, 502, 503, 504):
                self._backoff(host)
            raise FetchError(f"HTTP {e.code} from {host}")
        except (urllib.error.URLError, OSError) as e:
            self._backoff(host)
            raise FetchError(f"{host}: {e}")
        if raw.lstrip()[:1] == "<":
            self._backoff(host)
            raise FetchError(f"{host}: HTML instead of JSON")
        try:
            data = json.loads(raw)
        except ValueError as e:
            raise FetchError(f"{host}: bad JSON ({e})")
        with self.lock:
            self.fails[host] = 0
        return data

    def _backoff(self, host):
        with self.lock:
            n = self.fails.get(host, 0) + 1
            self.fails[host] = n
            self.until[host] = time.time() + min(600, 15 * 2 ** (n - 1)) * (0.8 + 0.4 * random.random())


# ---------------------------------------------------------------- sources
# Quote = dict(price, t, realtime, market) ; bars = [(t_epoch, close)] ascending
class Binance:
    name = "binance"
    BASE = "https://api.binance.com/api/v3"
    KL = {0: ("1s", 60), 1: ("1s", 300), 2: ("1m", 60), 3: ("15m", 96), 4: ("1h", 168), 5: ("4h", 180)}

    def __init__(self, http): self.http = http

    def quotes(self, pairs):
        q = urllib.parse.quote(json.dumps(list(pairs), separators=(",", ":")))
        d = self.http.get(f"{self.BASE}/ticker/price?symbols={q}")
        now = time.time()
        return {x["symbol"]: dict(price=float(x["price"]), t=now, realtime=True) for x in d}

    def bars(self, pair, res):
        iv, lim = self.KL[res]
        d = self.http.get(f"{self.BASE}/klines?symbol={pair}&interval={iv}&limit={lim}")
        pts = [(int(k[0]) // 1000, float(k[4])) for k in d]
        return bucket(pts, RES[res][2]) if res == 1 else pts


class Coinbase:
    name = "coinbase"
    BASE = "https://api.exchange.coinbase.com/products"
    GRAN = {2: (60, 60), 3: (900, 96), 4: (3600, 168), 5: (21600, 120)}

    def __init__(self, http): self.http = http

    def quotes(self, pairs):
        out = {}
        for p in pairs:
            d = self.http.get(f"{self.BASE}/{p}/ticker")
            out[p] = dict(price=float(d["price"]), t=_iso(d["time"]), realtime=True)
        return out

    def bars(self, pair, res):
        if res in (0, 1):                       # no sub-minute candles: bucket recent trades
            d = self.http.get(f"{self.BASE}/{pair}/trades?limit=1000")
            return bucket([(_iso(x["time"]), float(x["price"])) for x in d], RES[res][2])
        g, n = self.GRAN[res]
        d = self.http.get(f"{self.BASE}/{pair}/candles?granularity={g}")
        return sorted((int(r[0]), float(r[4])) for r in d)[-n:]


class Kraken:
    name = "kraken"
    BASE = "https://api.kraken.com/0/public"
    IV = {2: (1, 60), 3: (15, 96), 4: (60, 168), 5: (240, 180)}

    def __init__(self, http): self.http = http

    @staticmethod
    def _one(d):
        if d.get("error"):
            raise FetchError(f"kraken: {d['error']}")
        r = d["result"]
        return r[[k for k in r if k != "last"][0]]

    def quotes(self, pairs):
        out = {}
        for p in pairs:
            r = self._one(self.http.get(f"{self.BASE}/Ticker?pair={p}"))
            out[p] = dict(price=float(r["c"][0]), t=time.time(), realtime=True)
        return out

    def bars(self, pair, res):
        if res in (0, 1):
            r = self._one(self.http.get(f"{self.BASE}/Trades?pair={pair}&count=1000"))
            return bucket([(float(x[2]), float(x[0])) for x in r], RES[res][2])
        iv, n = self.IV[res]
        r = self._one(self.http.get(f"{self.BASE}/OHLC?pair={pair}&interval={iv}"))
        return [(int(x[0]), float(x[4])) for x in r][-n:]


class Cnbc:
    """quote.cnbc.com quote cache (real-time for US stocks/indices, 10-min
    delayed futures) + ts-api.cnbc.com bars (1M/5M/1H/1D)."""
    name = "cnbc"
    QURL = ("https://quote.cnbc.com/quote-html-webservice/restQuote/symbolType/symbol?"
            "symbols={s}&requestMethod=itv&noform=1&partnerId=2&fund=1&exthrs=1&output=json&events=1")
    BURL = "https://ts-api.cnbc.com/harmony/app/bars/{s}/{iv}/{a}/{b}/adjusted/EST5EDT.json"
    BARS = {2: ("1M", 2), 3: ("5M", 4), 4: ("1H", 10), 5: ("1D", 45)}   # interval, days back

    def __init__(self, http): self.http = http

    def quotes(self, syms):
        d = self.http.get(self.QURL.format(s=urllib.parse.quote("|".join(syms))))
        out = {}
        for q in d["FormattedQuoteResult"]["FormattedQuote"]:
            if q.get("code") not in (0, "0") or not q.get("last"):
                continue
            out[q["symbol"]] = dict(price=float(q["last"].replace(",", "")),
                                    t=_iso(q["last_time"]),
                                    realtime=str(q.get("realTime")).lower() == "true",
                                    market=q.get("curmktstatus"))
        return out

    def bars(self, sym, res):
        iv, back = self.BARS[res]
        if NY is None:
            raise FetchError("no zoneinfo")
        now = dt.datetime.now(NY)
        a = (now - dt.timedelta(days=back)).strftime("%Y%m%d000000")
        b = now.strftime("%Y%m%d235959")
        d = self.http.get(self.BURL.format(s=urllib.parse.quote(sym), iv=iv, a=a, b=b))
        bars = (d.get("barData") or {}).get("priceBars") or []
        pts = [(int(x["tradeTimeinMills"]) // 1000, float(x["close"])) for x in bars if x.get("close")]
        if not pts:
            raise FetchError(f"cnbc: no bars for {sym} {iv}")
        return pts


class Nasdaq:
    name = "nasdaq"
    BASE = "https://api.nasdaq.com/api/quote"

    def __init__(self, http): self.http = http

    def quotes(self, syms):
        """Real-time Nasdaq Last Sale for stocks (one request each, run in parallel:
        a request takes 1-3 s). Index quotes here are not real-time: left to others."""
        from concurrent.futures import ThreadPoolExecutor
        ids = [x for x in syms if x[1] == "stocks"]

        def one(sc):
            d = self.http.get(f"{self.BASE}/{sc[0]}/info?assetclass={sc[1]}")["data"]
            if not d:
                raise FetchError(f"nasdaq: no data for {sc[0]}")
            p = d["primaryData"]
            return sc, dict(price=float(p["lastSalePrice"].replace("$", "").replace(",", "")),
                            t=time.time(), realtime=bool(p.get("isRealTime")),
                            market="REG_MKT" if d.get("marketStatus") == "Open" else "CLOSED")
        out, errs = {}, []
        with ThreadPoolExecutor(max_workers=max(1, len(ids))) as ex:
            for fut in [ex.submit(one, sc) for sc in ids]:
                try:
                    k, v = fut.result()
                    out[k] = v
                except (FetchError, KeyError, ValueError, TypeError) as e:
                    errs.append(str(e)[:60])
        if ids and not out:
            raise FetchError("; ".join(errs) or "nasdaq: nothing")
        return out

    def bars(self, symcls, res):
        sym, cls = symcls
        if res in (2, 3):                       # today's 1-min chart
            d = self.http.get(f"{self.BASE}/{sym}/chart?assetclass={cls}")["data"]
            if not d or not d.get("chart"):
                raise FetchError(f"nasdaq: no chart for {sym}")
            pts = [(int(x["x"]) // 1000, float(x["y"])) for x in d["chart"]]
            # Nasdaq's x is New York wall time written as if it were UTC: shift it.
            if NY is not None and pts:
                off = dt.datetime.fromtimestamp(pts[-1][0], NY).utcoffset().total_seconds()
                pts = [(int(t - off), v) for t, v in pts]
            return pts[-60:] if res == 2 else bucket(pts, 300)
        if res == 5:
            frm = (dt.date.today() - dt.timedelta(days=45)).isoformat()
            d = self.http.get(f"{self.BASE}/{sym}/historical?assetclass={cls}&fromdate={frm}&limit=40")["data"]
            rows = d["tradesTable"]["rows"]
            pts = []
            for r in rows:
                m, dd, y = (int(x) for x in r["date"].split("/"))
                t = int(dt.datetime(y, m, dd, 16, 0, tzinfo=NY).timestamp()) if NY else 0
                pts.append((t, float(r["close"].replace("$", "").replace(",", ""))))
            return sorted(pts)
        raise FetchError("nasdaq: no data at this zoom")


class Yahoo:
    name = "yahoo"
    HOSTS = ("query1.finance.yahoo.com", "query2.finance.yahoo.com")
    RNG = {2: ("1d", "1m"), 3: ("2d", "5m"), 4: ("5d", "60m"), 5: ("1mo", "1d")}

    def __init__(self, http): self.http = http

    def _chart(self, sym, rng, iv):
        last = None
        for h in self.HOSTS:
            try:
                d = self.http.get(f"https://{h}/v8/finance/chart/{urllib.parse.quote(sym)}?range={rng}&interval={iv}")
                return d["chart"]["result"][0]
            except (FetchError, KeyError, IndexError, TypeError) as e:
                last = e
        raise FetchError(f"yahoo: {last}")

    def quotes(self, syms):
        out = {}
        for s in syms:
            m = self._chart(s, "1d", "1m")["meta"]
            out[s] = dict(price=float(m["regularMarketPrice"]), t=float(m.get("regularMarketTime", time.time())),
                          realtime=True, market=None)
        return out

    def bars(self, sym, res):
        rng, iv = self.RNG[res]
        r = self._chart(sym, rng, iv)
        ts, cl = r.get("timestamp") or [], r["indicators"]["quote"][0]["close"]
        return [(int(t), float(c)) for t, c in zip(ts, cl) if c is not None]


def _iso(s):
    """ISO-8601 with Z / +hh:mm / -hhmm offsets and up to 9 fraction digits -> epoch."""
    m = re.match(r"^(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d)(?:\.(\d+))?(Z|[+-]\d\d:?\d\d)?$", s.strip())
    if not m:
        raise ValueError(f"bad time {s!r}")
    base, frac, tz = m.groups()
    tz = "+00:00" if tz in (None, "Z") else (tz if ":" in tz else tz[:3] + ":" + tz[3:])
    t = dt.datetime.fromisoformat(base + tz).timestamp()
    return t + (float("0." + frac) if frac else 0.0)


# ---------------------------------------------------------------- the feed
class Feed:
    """Collects quotes + history for `syms` and produces protocol lines."""

    def __init__(self, syms, http=None, sources=None, cache=True, stock_poll=2.0):
        self.http = http or Http()
        s = sources or {}
        self.crypto_src = s.get("crypto") or [Binance(self.http), Coinbase(self.http), Kraken(self.http)]
        self.us_src = s.get("us") or [Cnbc(self.http), Nasdaq(self.http), Yahoo(self.http)]
        # live quotes: Nasdaq's real-time last sale changes every 1-3 s; CNBC's cache ~10 s
        self.us_live_src = s.get("us_live") or s.get("us") or \
            [x for x in self.us_src if x.name == "nasdaq"] + [x for x in self.us_src if x.name != "nasdaq"]
        self.syms = [x for x in syms if x in CATALOG]
        unknown = [x for x in syms if x not in CATALOG]
        if unknown:
            log("unknown tickers ignored:", ", ".join(unknown), "(known:", ", ".join(CATALOG), ")")
        self.cache = cache
        self.stock_poll = stock_poll
        self.hist = {k: {} for k in self.syms}       # sym -> res -> [(t, v)]
        self.ticks = {k: [] for k in self.syms}      # live polled points (t, v), last ~6 min
        self.quote = {}                              # sym -> latest quote dict
        self.used = {}                               # (sym, what) -> source name
        self.status = {}
        self.last_stock_poll = 0
        self.lock = threading.Lock()
        if cache:
            self._load_cache()

    # -- helpers
    def _srcs(self, sym):
        cat = CATALOG[sym]
        lst = self.crypto_src if cat["kind"] in ("crypto", "proxy") else self.us_src
        return [(s, cat.get(s.name)) for s in lst if cat.get(s.name)]

    def kind(self, sym):
        return CATALOG[sym]["kind"]

    def compute_status(self, sym, now=None):
        now = time.time() if now is None else now
        k = self.kind(sym)
        q = self.quote.get(sym)
        if k == "crypto":
            return "LIVE"
        if k == "proxy":
            return "PROXY"
        if k == "fut":
            if q and now - q["t"] < 20 * 60:
                return "LIVE" if q.get("realtime") else "DELAYED"
            return "CLOSED"
        # our clock says regular hours AND the source (when it says) agrees
        m = q.get("market") if q else None
        open_ = us_market_open(now) and m in (None, "REG_MKT")
        if not open_:
            return "CLOSED"
        return "LIVE" if (q and q.get("realtime")) else "DELAYED"

    def _try(self, sym, what, fn):
        """Run fn(source, id) over the fallback chain; returns (result, source name)."""
        errs = []
        for src, sid in self._srcs(sym):
            try:
                r = fn(src, sid)
                if r is None or (hasattr(r, "__len__") and len(r) == 0):
                    raise FetchError(f"{src.name}: empty")
                self.used[(sym, what)] = src.name
                return r, src.name
            except (FetchError, KeyError, ValueError, TypeError, IndexError) as e:
                errs.append(f"{src.name}: {str(e)[:60]}")
        raise FetchError("; ".join(errs) or "no source")

    # -- history
    def refresh_history(self, sym, levels=(0, 1, 2, 3, 4, 5)):
        k = self.kind(sym)
        for res in levels:
            if k in ("us", "fut") and res in (0, 1):
                continue                      # from polled quotes only (see ticks_series)
            try:
                pts, src = self._try(sym, f"hist{res}", lambda s, i: s.bars(i, res))
            except FetchError as e:
                log(f"  {sym} {RES[res][0]}: no history ({e})")
                continue
            pts = self._trim(pts, res)
            with self.lock:
                self.hist[sym][res] = pts
            if self.cache:
                self._save_cache(sym, res, pts)

    @staticmethod
    def _trim(pts, res):
        pts = sorted(set((int(t), float(v)) for t, v in pts))
        if not pts:
            return pts
        end = pts[-1][0]
        span = RES[res][1]
        if res >= 3:
            span = span * 2            # sessions with gaps: keep a bit more
        return [p for p in pts if p[0] >= end - span][-MAX_PTS:]

    def ticks_series(self, sym, res):
        step = RES[res][2]
        with self.lock:
            pts = list(self.ticks[sym])
        if not pts:
            return []
        return window(bucket(pts, step), RES[res][1], pts[-1][0])

    # -- live
    def poll_live(self, now=None, which=("crypto", "us")):
        """One round of live quotes. Returns [(sym, t, price)] that are new.
        which: run the crypto and US groups from separate threads so a slow stock
        request never delays the per-second crypto ticks (LivePoller does that)."""
        now = time.time() if now is None else now
        out = []
        crypto = [s for s in self.syms if self.kind(s) in ("crypto", "proxy")]
        if crypto and "crypto" in which:
            out += self._poll_group(crypto, "crypto_src")
        us = [s for s in self.syms if self.kind(s) in ("us", "fut")]
        if us and "us" in which and now - self.last_stock_poll >= self.stock_poll:
            self.last_stock_poll = now
            out += self._poll_group(us, "us_live_src")
        with self.lock:
            fresh = []
            for sym, t, v in out:
                tk = self.ticks[sym]
                if tk and t <= tk[-1][0]:
                    continue
                tk.append((t, v))
                fresh.append((sym, t, v))
                if len(tk) > 2000:
                    del tk[:len(tk) - 2000]
        return fresh

    def _poll_group(self, syms, attr):
        """Quotes for syms; each ticker falls through the chain until a source has it."""
        remaining, got = list(syms), []
        for src in getattr(self, attr):
            ids = {s: CATALOG[s].get(src.name) for s in remaining if CATALOG[s].get(src.name)}
            if not ids:
                continue
            try:
                q = src.quotes(list(ids.values()))
            except (FetchError, KeyError, ValueError, TypeError, IndexError) as e:
                log(f"  quotes via {src.name} failed: {str(e)[:80]}")
                continue
            for sym, sid in ids.items():
                if sid not in q:
                    continue
                remaining.remove(sym)
                qq = q[sid]
                prev = self.quote.get(sym)
                self.quote[sym] = qq
                self.used[(sym, "live")] = src.name
                if self.compute_status(sym) == "CLOSED":
                    continue                      # no live points outside the session
                if prev and prev["t"] == qq["t"] and prev["price"] == qq["price"]:
                    continue                      # nothing new
                got.append((sym, qq["t"], qq["price"]))
            if not remaining:
                break
        return got

    # -- protocol frames
    def meta_lines(self, status_override=None):
        out = []
        for s in self.syms:
            c = CATALOG[s]
            st = status_override or self.compute_status(s)
            self.status[s] = st
            out.append(encode_meta(s, c["color"], c["dec"], st, c["name"]))
        return out

    def hist_lines(self, sym):
        c = CATALOG[sym]
        out = []
        for res in range(len(RES)):
            if self.kind(sym) in ("us", "fut") and res in (0, 1):
                pts = self.ticks_series(sym, res)
            elif res in (0, 1):
                # merge fetched second-level history with what we polled since
                with self.lock:
                    base = list(self.hist[sym].get(res, []))
                pts = sorted(dict(base + self.ticks_series(sym, res)).items())
                pts = window(pts, RES[res][1], pts[-1][0]) if pts else []
            else:
                with self.lock:
                    pts = list(self.hist[sym].get(res, []))
            if pts:
                out += encode_hist(sym, res, pts, c["dec"])
        return out

    def all_lines(self, status_override=None):
        out = [encode_now()] + self.meta_lines(status_override)
        for s in self.syms:
            out += self.hist_lines(s)
        return out

    # -- cache
    def _cache_path(self, sym, res):
        return os.path.join(CACHE_DIR, f"{sym}_{res}.json")

    def _save_cache(self, sym, res, pts):
        try:
            os.makedirs(CACHE_DIR, exist_ok=True)
            with open(self._cache_path(sym, res), "w") as f:
                json.dump({"saved": time.time(), "pts": pts}, f)
        except OSError:
            pass

    def _load_cache(self):
        for s in self.syms:
            for res in range(2, len(RES)):
                try:
                    with open(self._cache_path(s, res)) as f:
                        d = json.load(f)
                    if time.time() - d["saved"] < RES[res][1]:
                        self.hist[s][res] = [tuple(p) for p in d["pts"]]
                except (OSError, ValueError, KeyError):
                    pass


class LivePoller:
    """Two threads (crypto every `crypto_s`, US every `us_s`) -> callback(sym, t, price)."""

    def __init__(self, feed, cb, crypto_s=1.0, us_s=2.0):
        self.feed, self.cb, self.stop = feed, cb, threading.Event()
        feed.stock_poll = 0                       # pacing is done here
        self.threads = [threading.Thread(target=self._loop, args=(("crypto",), crypto_s), daemon=True),
                        threading.Thread(target=self._loop, args=(("us",), us_s), daemon=True)]

    def start(self):
        for t in self.threads:
            t.start()
        return self

    def _loop(self, which, every):
        while not self.stop.is_set():
            t0 = time.time()
            try:
                for sym, t, v in self.feed.poll_live(which=which):
                    self.cb(sym, t, v)
            except Exception as e:               # keep polling; never invent data
                log("poll:", e)
            self.stop.wait(max(0.05, every - (time.time() - t0)))


# ---------------------------------------------------------------- showcase
def parse_showcase(spec):
    """'BTC/1M/5,BTC/5M/4,GOLD/1M/4' -> [(sym, res, secs)]"""
    labels = [r[0] for r in RES]
    out = []
    for item in spec.split(","):
        sym, zl, secs = item.strip().split("/")
        out.append((sym.upper(), labels.index(zl.upper()), float(secs)))
    return out


# ---------------------------------------------------------------- serial + main
def autodetect_port():
    for pat in ("/dev/cu.usbmodem*", "/dev/tty.usbmodem*", "/dev/ttyACM*"):
        hits = sorted(glob.glob(pat))
        if hits:
            return hits[0]
    if _HAVE_SERIAL:
        ports = list(list_ports.comports())
        if ports:
            return ports[0].device
    return None


def check_sources(syms):
    """Try every source for every ticker once and print what works right now."""
    http = Http()
    f = Feed(syms, http=http, cache=False)
    rows = []
    for sym in f.syms:
        for src, sid in f._srcs(sym):
            t0 = time.time()
            try:
                q = src.quotes([sid])
                qq = q.get(sid)
                ok_q = f"{qq['price']:.2f}" + ("" if qq.get("realtime") else " (delayed)") if qq else "missing"
            except Exception as e:
                ok_q = f"FAIL {str(e)[:40]}"
            try:
                b = src.bars(sid, 2)
                ok_b = f"{len(b)} bars"
            except Exception as e:
                ok_b = f"FAIL {str(e)[:40]}"
            rows.append((sym, src.name, ok_q, ok_b, time.time() - t0))
            http.until.clear()                  # report each source on its own merit
    for r in rows:
        print(f"{r[0]:5} {r[1]:9} quote={r[2]:28} 1H-bars={r[3]:28} {r[4]:.1f}s")
    return rows


def main():
    ap = argparse.ArgumentParser(description="EWatch Stocks feed (v2: zoom levels + live ticks)")
    ap.add_argument("--port", help="serial port (default: auto-detect usbmodem)")
    ap.add_argument("--tickers", default=DEFAULT_TICKERS, help="comma list from: " + ",".join(CATALOG))
    ap.add_argument("--live-interval", type=float, default=1.0, help="crypto poll seconds (default 1)")
    ap.add_argument("--stock-interval", type=float, default=2.0, help="US quote poll seconds (default 2)")
    ap.add_argument("--history-every", type=float, default=120.0, help="seconds between history refreshes")
    ap.add_argument("--warmup", type=float, default=0.0, help="poll this long before the first send")
    ap.add_argument("--showcase", help="drive the watch: SYM/ZOOM/SECS,... e.g. BTC/1M/5,BTC/5M/4,GOLD/1M/4")
    ap.add_argument("--auto", type=int, default=None, help="tell the watch to auto-cycle every N s")
    ap.add_argument("--once", action="store_true", help="send everything once and exit")
    ap.add_argument("--no-serial", action="store_true", help="print frames to stdout")
    ap.add_argument("--check-sources", action="store_true", help="test every source now and exit")
    ap.add_argument("--no-cache", action="store_true")
    args = ap.parse_args()

    syms = [s.strip().upper() for s in args.tickers.split(",") if s.strip()]
    if args.check_sources:
        check_sources(syms)
        return

    ser = None
    if not args.no_serial:
        if not _HAVE_SERIAL:
            sys.exit("pyserial needed: pip install -r requirements.txt (or --no-serial)")
        port = args.port or autodetect_port()
        if not port:
            sys.exit("no serial port found; pass --port /dev/cu.usbmodemXXXX")
        log(f"Opening {port}")
        ser = serial.Serial(port, 115200, timeout=1)
        time.sleep(1.0)

    def send(line, pace=0.01):
        if ser is not None:
            ser.write((line + "\n").encode("ascii", "ignore"))
            ser.flush()
            time.sleep(pace)                    # ~25 KB/s max: the watch drains every 10-50 ms
        else:
            sys.stdout.write(line + "\n")
            sys.stdout.flush()

    feed = Feed(syms, cache=not args.no_cache, stock_poll=args.stock_interval)
    log("fetching history ...")
    for s in feed.syms:
        feed.refresh_history(s)
    live = queue.Queue()
    poller = LivePoller(feed, lambda *p: live.put(p), args.live_interval, args.stock_interval).start()
    time.sleep(max(args.warmup, 1.5))
    send(">>CLEAR")
    for l in feed.all_lines():               # includes every tick polled so far
        send(l)
    for s in feed.syms:
        log(f"  {s:5} {feed.status.get(s):8} live={feed.used.get((s, 'live'), '-'):8} "
            f"hist=" + ",".join(f"{RES[r][0]}:{len(feed.hist[s].get(r, []))}" for r in range(len(RES))))
    if args.auto is not None:
        send(f">>AUTO {args.auto}")
    if args.once:
        poller.stop.set()
        return
    show = parse_showcase(args.showcase) if args.showcase else []
    show_i, show_t = 0, time.time()
    if show:
        send(f">>VIEW {show[0][0]} {show[0][1]}")
    last_hist, last_meta, hist_i = time.time(), time.time(), 0
    try:
        while True:
            t0 = time.time()
            while not live.empty():
                sym, t, v = live.get()
                send(encode_pt(sym, t, v, CATALOG[sym]["dec"]), pace=0.002)
            if show and t0 - show_t >= show[show_i][2]:
                show_i = (show_i + 1) % len(show)
                show_t = t0
                send(f">>VIEW {show[show_i][0]} {show[show_i][1]}")
            if t0 - last_meta > 30:
                last_meta = t0
                send(encode_now())
                for l in feed.meta_lines():
                    send(l)
            if t0 - last_hist > args.history_every / max(1, len(feed.syms)):
                last_hist = t0
                s = feed.syms[hist_i % len(feed.syms)]
                hist_i += 1
                feed.refresh_history(s, levels=(2, 3, 4, 5))
                for l in feed.hist_lines(s):
                    send(l)
            time.sleep(0.1)
    except KeyboardInterrupt:
        log("stopping")
    finally:
        if ser is not None:
            ser.close()


if __name__ == "__main__":
    main()
