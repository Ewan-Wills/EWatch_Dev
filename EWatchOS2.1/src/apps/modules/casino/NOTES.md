# casino module notes

**Casino**: five table games drawn in real-time 3D, played with **virtual chips only**.
No real money, no purchases, no network, no links anywhere. Built 2026-10-13
(Claude Opus 5.5, ewills172) on branch `feat/casino`.

Build: `EW_APPS=casino pio run -e ewatch_v20`. Launcher: **Casino** (red tile, die icon, GAMES section).

## Controls
- **Menu**: balance at the top, six tiles: Slots, Blackjack, Roulette, Coin Flip, Dice, Stats.
- **Every game**: `-` / `+` round buttons change the bet (5, 10, 25, 50, 100, 250, 500, 1000;
  `+` stops at your balance), the right pill plays the round. Bets are remembered per game.
- **Back**: side button or swipe right. In a game it goes to the casino menu, in the menu
  it leaves the app. Leaving mid-animation is allowed: the round was already settled, the
  balance just jumps to the real value.
- **Shake the wrist** (ImuMotion): spins the slots, rolls the dice, flips the coin, spins
  the roulette wheel. Taps on a button fire on release; dragging off it cancels.

| game | how to play |
|---|---|
| Slots | SPIN or shake. Tap the reels to see the paytable (tap again to close). |
| Blackjack | DEAL, then HIT / STAND / x2 (double down; greyed when not allowed or not enough chips). |
| Roulette | Pick RED, BLACK, ODD, EVEN or the number chip (`#17`); tap the number chip again for a 0-36 grid. SPIN. |
| Coin Flip | Call HEADS or TAILS, FLIP. |
| Dice | Pick LOW 2-6, SEVEN or HIGH 8-12, ROLL or shake. |

**Bankrupt**: when the balance is below the minimum bet (5) a "BROKE" page shows for 2.4 s.
If today's free refill is unused (calendar day from the RTC, `yyyymmdd`) the balance is set
to **500** with a chip shower; otherwise it says to come back tomorrow (games stay locked
until then). Start balance is **1000**.

**Stats**: biggest net win of one round, rounds played per game and in total, chips bet,
chips won back, your return %.

## Rules and return to player (RTP)
Outcomes come from `casino_logic.cpp` (no drawing), PRNG xoshiro128** seeded from
`esp_random()` at first entry, uniform ranges by Lemire's method (no modulo bias).
The outcome is decided and the bank settled **before** any animation starts; the animation
paths (`casino_anim.cpp`) are planned to land exactly on it.

| game | rules | RTP |
|---|---|---|
| Slots | 3 reels x 24 stops, one pay line. Each strip: 6 cherry, 5 lemon, 4 plum, 4 bell, 2 bar, 2 seven, 1 diamond. Three of a kind pays (x bet, total return) cherry 8, lemon 12, plum 20, bell 30, bar 60, seven 100, diamond 250; cherry-cherry on reels 1-2 pays 4; a cherry on reel 1 pays 1 (stake back). | **95.07 %** exact (all 13,824 lines enumerated, checked against a closed formula); **94.82 %** over 10 M simulated spins; hit rate 26.95 % |
| Blackjack | 6 decks, reshuffle at 75 % penetration. Dealer peeks (hole card) and stands on all 17s (S17). Blackjack pays 3:2 (odd stakes round down: 5 -> 7). Double down on any first two cards, one card. Player 21 stands automatically. **No split, no insurance, no surrender.** | ~99.5 % with perfect basic strategy (textbook figure for these rules minus no-split, UNVERIFIED here); **97.8 %** measured with a simple strategy over 300 k hands |
| Roulette | European single zero, real wheel order. Red/black/odd/even pay 1:1 (0 loses), a number pays 35:1. | **97.30 %** (36/37) every bet, exact |
| Coin Flip | Pays 1.95x the stake on a correct call (rounded down). | **97.5 %** for stakes that are multiples of 20; a little lower for 5/10/25 because of the rounding (5 -> 9) |
| Dice | Two dice. LOW 2-6 and HIGH 8-12 pay 2.3x, SEVEN pays 5.7x (rounded down). | LOW/HIGH **95.83 %**, SEVEN **95.0 %** (exact at stake 10) |

## How it draws (3D, 25-30 fps target)
- `casino_gfx.cpp`: the frame is built as 18 strips of 16 rows in internal DMA RAM; each
  strip is pushed by GDMA (`casino_lcd.cpp`, copied from Doom/Hopper) while the next is drawn,
  the fast path from `firmware/knowledge/ewatch-fast-display-push.md`. Each game projects its
  geometry once per frame (`prepare`) and rasterises it per strip. 2D text/pills go through
  `StripGfx`, an `Arduino_GFX` whose primitives clip to the strip. `ewsimTapRows` feeds the
  ewt shadow (DMA is invisible to the bus tap).
- Primitives: convex polygons, anti-aliased discs/ellipses/rings, translucent shadows and a
  **perspective-correct textured quad** (`texQuad`, inverse homography per pixel).
- Textures (PSRAM, made once at first entry, `casino_art.cpp`): 7 slot symbols, card faces
  (lazy, per card) and back, coin heads/tails, six die faces.
- **Slots**: each screen row of a reel maps to an angle on a drum (`asin`), lit by `cos` plus
  a specular strip, with 3-sample motion blur while fast. ReelPath: ease-out with overshoot,
  reels stop at 1.30 / 1.78 / 2.26 s.
- **Blackjack**: cards fly from the shoe and turn over about their long axis (textured quad,
  perspective); the hole card turns when the dealer plays; soft shadows.
- **Roulette**: ~210 flat-shaded quads (rim, inner wall, ball track, 37 pockets with frets,
  cone, turret arms) from a perspective camera, painter's order; ball with shadow; 4.6 s spin;
  the winning number appears on the turret.
- **Coin**: two textured faces + 32 edge quads, back-face culled, tossed end over end, lands,
  rocks and settles; shadow shrinks with height.
- **Dice**: two textured cubes (front faces only), tumbling about a random axis while
  bouncing in; the farther die is drawn first.
- Frame pacing: `desiredFrameMs` 1 while anything moves (balance roll-ups included), else 0
  (event-driven). Forces 240 MHz while drawing (fast-display-push guard). Logs
  `I/CASINO: frame_ms=N` every 2 s of animation (average draw+push time).

## Persistence
NVS namespace `ewcasino`: `ver` (1), `bank` (the `cz::Bank` struct as a blob: chips, biggest
win, rounds per game, chips bet/returned, refill day), `bets` (bet step per game). Saved after
every settled round and on exit. A round interrupted by a reboot loses its stake (it was taken
when the round started).

## Console (tests)
`casino seed N` (reseed now), `casino seed A,B,C` (reseed at the start of each of the next
rounds: repeatable demos), `casino chips N`, `casino reset` (fresh bank), `casino play`
(one round of the open game), `casino state` -> `CASINO: active= page= chips= hidden= big= played=a,b,c,d,e`.
Every round logs one line: `I/CASINO: slots|bj|roulette|coin|dice ... pay= chips=`.

## Verification (2026-10-13, all first-person)
- **Host unit tests**, the firmware's own `casino_logic.cpp` / `casino_anim.cpp` on the Mac:
  `make -C test/casino/host test` -> `PASS: 3246 checks, 0 failed`. Covers the PRNG (chi-square),
  slot strips, paytable, exact + simulated RTP, blackjack values/dealer rule/3:2/double/push/bust
  with stacked shoes, 6-deck composition, roulette colours (18/18/0, alternating around the
  wheel), payouts and 36/37 per bet, coin and dice payouts and distributions, bank/refill rules,
  and that every animation path ends exactly on its outcome (all reel stops, all 37 pockets x 5
  starts, both coin faces, every die face x 40 seeds x 2 dice; dice really tumble).
- **The checker can fail**: 11 mutant builds (`-DCASINO_MUTANT=1..11`, each plants one bug:
  extra diamond, cherry on the wrong reel, H17, blackjack 1:1, red = odd, a die without a 6,
  refill tops up, reel lands a stop late, ball one pocket over, coin lands on the other face,
  die always shows 1). `make test` fails if any survives: **all 11 caught**.
- **Firmware build**: `EW_APPS=casino pio run -e ewatch_v20` SUCCESS, no warnings in the
  module; also builds with `EW_APPS=all` (95.7 % flash). Flash **+63,644 B** (2,087,233 ->
  2,150,877, 66.4 % -> 68.4 %), static RAM **+4,992 B** (132,320 -> 137,312).
- **ewsim_host** (real firmware on the Mac): `test/casino.ewt` PASS (90 steps: every game,
  bet selector, stats, bankrupt -> refill 500, second bankrupt same day -> no refill, back out
  to AppList). `test/casino_mustfail.ewt` FAILS as it must (expects pay=310 for a 300 win).
  `xcheck`: 0 of 67,200 px differ between the bus-tap shadow and the panel model.
  Snaps and contact sheets of every page and of each animation were looked at.
- **Demo clip**: `Claude Knowledge Base/video-editing/projects/ewatch-app-clips/clips/new-casino.mp4`
  (960x1120, 30 fps, 20.5 s, script `test/casino_demo.ewt`, also `clips/new-casino.ewt`):
  slots three bells x30, blackjack 13 -> hit -> 19 vs dealer bust, roulette straight-up 17 wins
  35:1, coin heads, dice 5+2 on SEVEN by a shake.

## UNVERIFIED on the watch (needs the real hardware)
The real watch was in use, so nothing was flashed. Check with ewt:
1. **Frame rate**: the 25-30 fps target is unmeasured. Read `I/CASINO: frame_ms=` during a
   roulette spin (heaviest: ~210 quads + text) and a dice roll; ewsim's 17 ms is SPI time only
   (CPU is free there). If slow: drop the roulette rim segments (36 -> 24) and the reel blur.
2. **GDMA push** of the strips (`frame dma=1` in the log): same code as Doom, but this module's
   use of it has not been on the glass. A failed send falls back to the CPU path for good.
3. **Shake**: the ImuMotion threshold (controller.cpp, 18000 over 300 ms) with a real wrist flick.
4. **Haptics**: reel clunks, card ticks, bounce knocks, win patterns (`bigWinBuzz` queues 4 buzzes:
   the haptic queue is 4 deep).
5. **Touch targets** on the real panel near the rounded bottom corners (minus at x 14-58, the
   right pill to x 226, y 218-262).
6. **Colours/legibility** of the 6x8 bitmap labels on the real IPS panel.
7. **PSRAM**: textures made at first entry and kept (symbols 40 KB, coin 16 KB, dice 19 KB,
   card back 5 KB; card faces lazily, 5.4 KB each, up to 283 KB for all 52) + roulette quads
   11 KB; strip buffers (15 KB internal DMA RAM) are freed on exit.
8. **NVS** persistence across a reboot and the refill day rollover at midnight (RTC date).

## Files
`casino_view.h` (View + console), `casino_app.{h,cpp}` (bank, NVS, menu, stats, bankrupt,
widgets, events), `casino_logic.{h,cpp}` (outcomes, host-tested), `casino_anim.{h,cpp}` (paths,
host-tested), `casino_gfx.{h,cpp}` (strip renderer, primitives, textures, camera),
`casino_lcd.{h,cpp}` (GDMA), `casino_art.cpp` (textures), `cz_slots.cpp`, `cz_blackjack.cpp`,
`cz_roulette.cpp`, `cz_coin.cpp`, `cz_dice.cpp`. Tests: `test/casino.ewt`,
`test/casino_mustfail.ewt`, `test/casino_demo.ewt`, `test/casino/host/`.
OS hooks (all `#if EW_APP_CASINO` except the Screen id and the Icon enum value):
`model.h` `Screen::Casino` (before PowerOff), `registry.cpp` (view pointer, launcher entry,
`viewFor`), `ui_icons.{h,cpp}` (`Icon::Dice`), `ewlog.cpp` (`casino ...` console).

## Hardware check (V2.0, 2026-10-13, App demos session)
- Flashed `EW_APPS=casino` + cherry-picked ad6ea3a (240 MHz on USB; before it, snaps failed 4/4
  and log lines were lost on every governor switch).
- Plays on the watch: slots seed-38 win (chips=1290 as on the sim), roulette landed 23 (+10),
  coin heads, dice roll. frame_ms=37-38 in slots (~26 fps).
- `test/casino.ewt` fails at step 15 on hardware: the screen dims/sleeps after ~8-11 s idle
  (Casino is not in power_mgr screenBlocksSleep), so later taps become wake taps and a stray
  spin shows up (played=2). Fix: keep the screen awake while a game page is open (guarded).
- `ewt record` of Casino is torn and ~1 fps: the GDMA strip push isn't fully mirrored into the
  ewsim shadow (needs ewsimTapRows on every strip). Use ewsimrec or a camera for footage.

## Film mode (branch feat/casino-film, 2026-10-13, for the "betting tokens" short)
`casino film` (console, e.g. `ewt raw "casino film"`) arms a scripted take: 960 TOKENS; each game's FIRST round after
arming uses its own seed (slots 38 = three bells, blackjack 45 = dealer blackjack, roulette 11 = 0, dice 7 = 2+4), so the
order doesn't matter and a stray extra round of one game doesn't shift the others; dice is always ALL-IN in film mode, so
the take ends on exactly 0 tokens whatever happened before -> shake again -> BROKE -> daily refill +500. Bets preset:
slots 10, blackjack 500, roulette 500. While armed the balance reads TOKENS and the screen never dims. Long-press the
menu header (top 64 px) re-arms for another take (only after `casino film` since boot). Seeds found with the host logic.
Verified on the V2.0 watch 2026-10-13 (with a deliberate extra slots spin: 1250 -> 1240 -> 740 -> 240 -> 0 -> refill 500),
frame_ms 37-47 (~21-27 fps). Sim take: `test/casino_film.ewt` (PASS). Known: the dice log line prints bet=<step> after
an all-in (the balance math is right).
