# stocks companion (`stocks_feed.py`, v2)

Fetches real market data from free, keyless sources and pushes it to the
watch's Stocks app over USB serial: history for six zoom levels plus live
points. The watch does no networking. Protocol: `../../src/apps/modules/stocks/stocks_store.h`.

## Run

Flash a build with `EW_APPS=stocks`, open Stocks on the watch, close any serial
monitor (the port has one owner), then:

```sh
pip install -r requirements.txt          # pyserial only
python3 stocks_feed.py                   # default tickers BTC,GOLD,SPX,NVDA,ETH,TSLA,NDX,AAPL,OIL
python3 stocks_feed.py --tickers BTC,ETH,GOLD,NVDA --auto 6      # watch auto-cycles every 6 s
python3 stocks_feed.py --showcase BTC/1M/5,BTC/5M/4,GOLD/1M/4,SPX/1M/4   # drive the watch
python3 stocks_feed.py --no-serial --once                        # print the frames
python3 stocks_feed.py --check-sources                           # which sources work right now
```

Options: `--port`, `--live-interval` (crypto poll, 1 s), `--stock-interval` (2 s),
`--history-every` (120 s, round robin), `--warmup` (poll before the first send, so
stocks have per-second history), `--no-cache`.

Startup: `>>CLEAR`, `>>NOW`, one `>>META` per ticker, `>>HIST` for every zoom level,
then live `>>PT` points. NOW/META every 30 s; one ticker's coarse history is
refreshed every `--history-every / N` seconds. Lines are paced (~25 KB/s) and kept
under 300 chars.

## Sources (tested 2026-10-13 16:45-17:20 UK, both while the US market was open)

| ticker | live quote | history | status shown |
|---|---|---|---|
| BTC, ETH, SOL | Binance `ticker/price` (1 s) -> Coinbase -> Kraken | Binance klines 1s/1m/15m/1h/4h -> Coinbase candles/trades -> Kraken OHLC/trades | LIVE |
| GOLD | PAXG (gold-backed token) on Binance -> Coinbase -> Kraken | same | PROXY |
| NVDA, TSLA, AAPL | Nasdaq real-time last sale (1-3 s per request, run in parallel) -> CNBC -> Yahoo | CNBC bars 1M/5M/1H/1D -> Nasdaq chart/historical -> Yahoo | LIVE in US hours, else CLOSED |
| SPX, NDX | CNBC quote (real time, cache refreshes ~10 s) -> Nasdaq (NDX only, not real time) -> Yahoo | CNBC bars | LIVE in US hours, else CLOSED |
| OIL (WTI) | CNBC `@CL.1` (10 min delayed) -> Yahoo | CNBC bars | DELAYED (CLOSED if the quote is > 20 min old) |

- **Yahoo** answered HTTP 429 from both Macs all day: it is last in every chain and
  the per-host backoff (15 s doubling to 10 min) stops it being hammered.
- **Stooq** returns an HTML 404 for every quote URL: removed.
- **TradingView scanner** works keyless but is 15 min delayed (`delayed_streaming_900`): not used.
- US regular hours are 09:30-16:00 New York = 14:30-21:00 UK. Outside them stocks get
  no live points and show CLOSED with the last session; the watch's 1M request then
  falls back to 1H. Holidays are not modelled (a source saying the market is not
  REG_MKT wins).
- Binance prices are in USDT, Coinbase/Kraken in USD: a fallback switch can move the
  price by ~0.1 %. Which source fed what is logged.
- Prices are never invented: if every source fails, nothing is sent and the watch
  shows STALE (or keeps the last real data).

History is cached in `~/.cache/ewatch-stocks/` (zoom levels 1H and up), so a restart
draws at once.

## Tests

```sh
python3 test/test_stocks.py      # from EWatchOS2.1/companions/stocks or anywhere
```
Builds `test/store_host.cpp` with the firmware's own `stocks_store.cpp` and checks
the Python encoder against it, live bucketing, windows and axis labels, source
fallback and backoff (fake sources, no network), market hours. Five failing
controls (broken encoder, unaligned buckets, dead parser) must be caught.

`test/make_fixture.py OUT.ewt --plan ui|clip` records real prices for ~100 s and
writes an ewsimrec script that replays them offline with status TEST (magenta
"TEST DATA" pill on the watch). Use it for simulator UI checks:

```sh
cd ../../../tools/ewsim_host
EW_APPS=stocks ./ewsimrec ../../EWatchOS2.1 --snap /tmp/snaps OUT.ewt
```

## Captures and REPLAY (video without the watch)

`test/capture.py --secs 240` records real prices (history for every zoom level +
every live point) into `test/fixtures/capture-YYYYMMDD-HHMM.json` with the capture
window, the source per ticker and the real status in its header fields.
`test/replay.py CAPTURE OUT.ewt --start 210 --secs 29 [--plan ...]` writes an ewsimrec
script that plays it back at real pace with status REPLAY: the simulator shows a teal
"REPLAY 13 OCT" pill (date of the prices). REPLAY is accepted only from the console in
EWSIM_HOST builds; watch builds and the app's own reader reject the whole META line,
and stocks_feed.py never sends it. Synthetic test data keeps TEST DATA.

`fixtures/capture-20261013-1727.json`: 17:27:00-17:31:01 UK on 13 Oct 2026, US market
open. BTC/ETH/GOLD (PAXG) from Binance, 240 points each (1/s); NVDA/TSLA from Nasdaq,
81 each (~3 s); SPX from CNBC, 39 (~6 s). History from Binance klines / CNBC bars.

## Gotcha: PlatformIO's python and HTTPS

`ewt.py` re-execs into `~/.platformio/penv/bin/python`. That portable Python points
OpenSSL at a CA file from its CI build machine, so every HTTPS request fails with
CERTIFICATE_VERIFY_FAILED. `Http` picks a CA bundle that exists (certifi, then
`/etc/ssl/cert.pem`).
