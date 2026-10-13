// Host unit tests for the casino module's outcome logic and animation paths
// (the firmware's own casino_logic.cpp / casino_anim.cpp, compiled for the Mac).
//   make -C test/casino/host test      # runs the suite, then every mutant
// The suite must PASS on the real source and FAIL on every CASINO_MUTANT
// build (each plants one known bug), which proves each group of checks can fail.
#include "casino_logic.h"
#include "casino_anim.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <initializer_list>

using namespace cz;

static int gFail = 0, gChecks = 0;
#define CHECK(cond, ...) do { gChecks++; if (!(cond)) { gFail++; \
  printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ------------------------------------------------------------------ rng
static void testRng() {
  Rng a, b; a.seed(42); b.seed(42);
  bool same = true;
  for (int i = 0; i < 100; i++) same &= a.next() == b.next();
  CHECK(same, "same seed must give the same stream");
  b.seed(43);
  int diff = 0;
  for (int i = 0; i < 100; i++) diff += a.next() != b.next();
  CHECK(diff > 90, "different seeds should differ (%d/100)", diff);

  // chi-square of below(n) for n = 37 and 6 (1.85M draws each)
  const int ns[2] = {37, 6};
  for (int k = 0; k < 2; k++) {
    int n = ns[k];
    static long cnt[64]; memset(cnt, 0, sizeof cnt);
    Rng r; r.seed(7 + k);
    const long N = 50000L * n;
    for (long i = 0; i < N; i++) { uint32_t v = r.below(n); if (v >= (uint32_t)n) { CHECK(false, "below out of range"); return; } cnt[v]++; }
    double e = (double)N / n, chi = 0;
    for (int i = 0; i < n; i++) chi += (cnt[i] - e) * (cnt[i] - e) / e;
    // df = n-1; mean df, sd sqrt(2df): allow 5 sd
    double lim = (n - 1) + 5 * sqrt(2.0 * (n - 1));
    CHECK(chi < lim, "below(%d) chi2 %.1f > %.1f", n, chi, lim);
  }
}

// ------------------------------------------------------------------ slots
static void testSlots() {
  // strip composition
  const int want[kSymCount] = {6, 5, 4, 4, 2, 2, 1};
  for (int r = 0; r < kReels; r++) {
    int c[kSymCount] = {0};
    for (int i = 0; i < kStops; i++) c[kReelStrip[r][i]]++;
    for (int s = 0; s < kSymCount; s++)
      CHECK(c[s] == want[s], "reel %d symbol %d count %d want %d", r, s, c[s], want[s]);
  }
  // paytable spot checks
  struct { uint8_t s[3]; uint16_t m; } pt[] = {
    {{DIAMOND, DIAMOND, DIAMOND}, 250}, {{SEVEN, SEVEN, SEVEN}, 100}, {{BAR, BAR, BAR}, 60},
    {{BELL, BELL, BELL}, 30}, {{PLUM, PLUM, PLUM}, 20}, {{LEMON, LEMON, LEMON}, 12},
    {{CHERRY, CHERRY, CHERRY}, 8}, {{CHERRY, CHERRY, LEMON}, 4}, {{CHERRY, LEMON, CHERRY}, 1},
    {{CHERRY, BAR, SEVEN}, 1}, {{LEMON, CHERRY, CHERRY}, 0}, {{BAR, CHERRY, LEMON}, 0},
    {{LEMON, LEMON, CHERRY}, 0}, {{SEVEN, SEVEN, BAR}, 0}};
  for (auto &p : pt) {
    uint16_t m = slotsMultiplier(p.s);
    CHECK(m == p.m, "pay(%d,%d,%d)=%d want %d", p.s[0], p.s[1], p.s[2], m, p.m);
  }
  // exact RTP two ways: enumeration of the strips vs a formula from the counts
  double hit = 0;
  double rtp = slotsExactRtp(&hit);
  double p[kSymCount], f = 0;
  for (int s = 0; s < kSymCount; s++) p[s] = want[s] / 24.0;
  for (int s = 0; s < kSymCount; s++) f += p[s] * p[s] * p[s] * kPay3[s];
  f += p[0] * p[0] * (1 - p[0]) * 4;              // two cherries (third not a cherry)
  f += p[0] * (1 - p[0]) * 1;                     // one cherry (second not a cherry)
  CHECK(fabs(rtp - f) < 1e-9, "enumerated RTP %.6f != formula %.6f", rtp, f);
  CHECK(rtp > 0.945 && rtp < 0.955, "slots RTP %.4f outside 94.5-95.5 %%", rtp);
  printf("slots: exact RTP %.4f %%, hit rate %.2f %%\n", rtp * 100, hit * 100);

  // simulated long run: 10M spins through the same PRNG the watch uses
  Rng r; r.seed(2026);
  const long N = 10000000;
  long long ret = 0; long hits = 0, jack = 0;
  for (long i = 0; i < N; i++) {
    SlotResult s = slotsSpin(r);
    ret += s.mult; hits += s.mult > 0; jack += s.sym[0] == DIAMOND && s.lineKind == 3;
    if (i < 1000) {
      for (int k = 0; k < kReels; k++) CHECK(s.sym[k] == kReelStrip[k][s.stop[k]], "sym/stop mismatch");
    }
  }
  double sim = (double)ret / N;
  printf("slots: simulated RTP %.4f %% over %ld spins (hit %.2f %%, %ld diamond jackpots)\n",
         sim * 100, N, 100.0 * hits / N, jack);
  CHECK(fabs(sim - rtp) < 0.006, "simulated RTP %.4f far from exact %.4f", sim, rtp);
}

// ------------------------------------------------------------------ blackjack
static uint8_t card(int rank, int suit = 0) { return (uint8_t)(suit * 13 + rank); }   // rank 0=A..12=K
static Hand mk(std::initializer_list<int> ranks) { Hand h; for (int r : ranks) h.add(card(r)); return h; }

// A shoe stacked in deal order P D P D, then the rest.
static void stack(Shoe &s, std::initializer_list<int> ranks) {
  int i = 0;
  for (int r : ranks) s.card[i++] = card(r);
  for (; i < kShoeCards; i++) s.card[i] = card(1);      // 2s after
  s.pos = 0; s.cut = kShoeCards;
}

static void testBlackjack() {
  bool soft;
  CHECK(mk({0, 12}).value() == 21 && mk({0, 12}).blackjack(), "A+K is blackjack");
  CHECK(mk({0, 0}).value(&soft) == 12 && soft, "A+A = soft 12");
  CHECK(mk({0, 5, 9}).value(&soft) == 17 && !soft, "A+6+10 = hard 17");
  CHECK(mk({0, 5}).value(&soft) == 17 && soft, "A+6 = soft 17");
  CHECK(mk({9, 8, 4}).value() == 24 && mk({9, 8, 4}).bust(), "10+9+5 bust");
  CHECK(!mk({4, 5, 9}).blackjack(), "three-card 21 isn't blackjack");
  // dealer: stands on all 17s
  CHECK(!dealerShouldHit(mk({0, 5})), "dealer stands on soft 17 (S17)");
  CHECK(!dealerShouldHit(mk({9, 6})), "dealer stands on hard 17");
  CHECK(dealerShouldHit(mk({9, 5})), "dealer hits 16");
  CHECK(dealerShouldHit(mk({0, 4})), "dealer hits soft 16");

  Rng r; r.seed(1);
  Shoe s; Blackjack bj;
  // player blackjack pays 3:2: bet 10 -> 25 back
  stack(s, {0, 9, 12, 7}); bj.deal(s, r, 10);
  CHECK(bj.phase == BjPhase::Done && bj.outcome == BjOutcome::PlayerBlackjack && bj.payout == 25,
        "blackjack 3:2: outcome %d payout %d", (int)bj.outcome, bj.payout);
  // both blackjack: push
  stack(s, {0, 0, 12, 11}); bj.deal(s, r, 10);
  CHECK(bj.outcome == BjOutcome::BothBlackjack && bj.payout == 10, "both bj push");
  // dealer blackjack: lose before acting
  stack(s, {9, 0, 8, 12}); bj.deal(s, r, 10);
  CHECK(bj.outcome == BjOutcome::DealerBlackjack && bj.payout == 0 && bj.phase == BjPhase::Done, "dealer bj");
  // player 20 vs dealer 10+6 -> dealer draws 2 (=18), stands: player wins 2x
  stack(s, {9, 9, 9, 5, 1}); bj.deal(s, r, 10);
  bj.stand();
  int steps = 0; while (bj.dealerStep(s, r)) steps++;
  CHECK(bj.dealer.value() == 18 && bj.outcome == BjOutcome::PlayerWin && bj.payout == 20,
        "stand 20 vs 18: dealer %d outcome %d payout %d", bj.dealer.value(), (int)bj.outcome, bj.payout);
  CHECK(steps == 2, "dealer steps: reveal + one card (%d)", steps);
  // dealer soft 17 stands: player 18 wins
  stack(s, {9, 0, 7, 5}); bj.deal(s, r, 10); bj.stand(); while (bj.dealerStep(s, r)) {}
  CHECK(bj.dealer.n == 2 && bj.outcome == BjOutcome::PlayerWin, "dealer must stand on A+6 (n=%d)", bj.dealer.n);
  // push 19 v 19
  stack(s, {9, 9, 8, 8}); bj.deal(s, r, 10); bj.stand(); while (bj.dealerStep(s, r)) {}
  CHECK(bj.outcome == BjOutcome::Push && bj.payout == 10, "push");
  // double down: 6+5 doubles, gets 10 = 21; dealer 10+7 -> win 2x of 20
  stack(s, {5, 9, 4, 6, 9}); bj.deal(s, r, 10);
  CHECK(bj.canDouble(), "can double on two cards");
  bj.doubleDown(s, r);
  CHECK(bj.bet == 20 && bj.player.n == 3 && bj.phase == BjPhase::DealerTurn, "double: one card, stake x2");
  while (bj.dealerStep(s, r)) {}
  CHECK(bj.outcome == BjOutcome::PlayerWin && bj.payout == 40, "double win pays 40 (%d)", bj.payout);
  // bust
  stack(s, {9, 9, 5, 7, 9}); bj.deal(s, r, 10); bj.hit(s, r);
  CHECK(bj.outcome == BjOutcome::PlayerBust && bj.payout == 0 && bj.phase == BjPhase::Done, "bust");
  // dealer bust: 10+6 draws 10
  stack(s, {9, 9, 7, 5, 9}); bj.deal(s, r, 10); bj.stand(); while (bj.dealerStep(s, r)) {}
  CHECK(bj.outcome == BjOutcome::DealerBust && bj.payout == 20, "dealer bust pays 2x");
  // can't double after a hit
  stack(s, {1, 9, 1, 7, 1}); bj.deal(s, r, 10); bj.hit(s, r);
  CHECK(!bj.canDouble(), "no double after hitting");

  // shoe: 6 decks, each card 6 times
  s.shuffle(r);
  int c[52] = {0};
  for (int i = 0; i < kShoeCards; i++) c[s.card[i]]++;
  bool ok = true; for (int i = 0; i < 52; i++) ok &= c[i] == kDecks;
  CHECK(ok, "shoe holds 6 of each card");

  // long run with a simple strategy (hit < 17 with a hard hand, double on 10/11
  // against 2-9): just a sanity range for a fair-ish game.
  Rng rr; rr.seed(99); Shoe sh; sh.shuffle(rr);
  long long stake = 0, back = 0;
  for (int i = 0; i < 300000; i++) {
    Blackjack g; g.deal(sh, rr, 10);
    while (g.phase == BjPhase::PlayerTurn) {
      int v = g.player.value(); int up = cardPoints(g.dealer.c[0]);
      if (g.canDouble() && (v == 10 || v == 11) && up >= 2 && up <= 9) g.doubleDown(sh, rr);
      else if (v < 17 && !(v >= 12 && up >= 2 && up <= 6)) g.hit(sh, rr);
      else g.stand();
    }
    while (g.dealerStep(sh, rr)) {}
    stake += g.bet; back += g.payout;
  }
  double rtp = (double)back / stake;
  printf("blackjack: simulated RTP %.2f %% (simple strategy, 300k hands)\n", rtp * 100);
  CHECK(rtp > 0.95 && rtp < 1.01, "blackjack RTP %.4f implausible", rtp);
}

// ------------------------------------------------------------------ roulette
static void testRoulette() {
  const int red[18] = {1, 3, 5, 7, 9, 12, 14, 16, 18, 19, 21, 23, 25, 27, 30, 32, 34, 36};
  int nr = 0, nb = 0;
  for (int n = 0; n <= 36; n++) {
    bool isRed = false; for (int k = 0; k < 18; k++) isRed |= red[k] == n;
    RColor c = rouletteColor(n);
    if (n == 0) CHECK(c == RColor::Green, "0 is green");
    else CHECK((c == RColor::Red) == isRed, "colour of %d", n);
    nr += c == RColor::Red; nb += c == RColor::Black;
  }
  CHECK(nr == 18 && nb == 18, "18 red, 18 black (%d/%d)", nr, nb);
  // wheel: a permutation of 0..36, 0 first, colours alternate around it
  int seen[37] = {0};
  for (int i = 0; i < 37; i++) seen[kWheelOrder[i]]++;
  bool perm = true; for (int i = 0; i < 37; i++) perm &= seen[i] == 1;
  CHECK(perm && kWheelOrder[0] == 0, "wheel order is a permutation starting at 0");
  for (int i = 1; i < 36; i++)
    CHECK(rouletteColor(kWheelOrder[i]) != rouletteColor(kWheelOrder[i + 1]),
          "wheel colours alternate at %d/%d", kWheelOrder[i], kWheelOrder[i + 1]);
  for (int n = 0; n <= 36; n++) CHECK(kWheelOrder[wheelIndexOf(n)] == n, "wheelIndexOf(%d)", n);
  // payouts
  CHECK(rouletteMultiplier(RBet::Red, 0, 0) == 0 && rouletteMultiplier(RBet::Even, 0, 0) == 0, "0 loses outside bets");
  CHECK(rouletteMultiplier(RBet::Number, 17, 17) == 36 && rouletteMultiplier(RBet::Number, 17, 18) == 0, "straight up 35:1");
  CHECK(rouletteMultiplier(RBet::Number, 0, 0) == 36, "betting on 0 can win");
  CHECK(rouletteMultiplier(RBet::Red, 0, 1) == 2 && rouletteMultiplier(RBet::Black, 0, 2) == 2, "1 red, 2 black");
  CHECK(rouletteMultiplier(RBet::Odd, 0, 35) == 2 && rouletteMultiplier(RBet::Even, 0, 36) == 2, "odd/even");
  // every bet returns 36/37 exactly
  for (int b = 0; b < 5; b++) {
    int tot = 0;
    for (int n = 0; n <= 36; n++) tot += rouletteMultiplier((RBet)b, 7, n);
    CHECK(tot == 36, "bet %d returns %d/37 (want 36/37)", b, tot);
  }
  // spin distribution
  Rng r; r.seed(5); long c[37] = {0}; const long N = 37 * 40000;
  for (long i = 0; i < N; i++) c[rouletteSpin(r)]++;
  double e = N / 37.0, chi = 0; for (int i = 0; i < 37; i++) chi += (c[i] - e) * (c[i] - e) / e;
  CHECK(chi < 36 + 5 * sqrt(72.0), "roulette chi2 %.1f", chi);
}

// ------------------------------------------------------------------ coin + dice
static void testCoinDice() {
  CHECK(coinPayout(20, 0, 0) == 39 && coinPayout(20, 1, 0) == 0 && coinPayout(100, 1, 1) == 195, "coin pays 1.95x");
  Rng r; r.seed(11); long h = 0; const long N = 1000000;
  for (long i = 0; i < N; i++) h += coinFlip(r) == 0;
  CHECK(fabs(h / (double)N - 0.5) < 0.003, "coin heads rate %.4f", h / (double)N);

  CHECK(dicePayout(10, DBet::Low, 3, 3) == 23 && dicePayout(10, DBet::Low, 3, 4) == 0, "low");
  CHECK(dicePayout(10, DBet::High, 4, 4) == 23 && dicePayout(10, DBet::High, 6, 1) == 0, "high");
  CHECK(dicePayout(10, DBet::Seven, 6, 1) == 57 && dicePayout(10, DBet::Seven, 6, 2) == 0, "seven");
  // exact RTP per bet (stake 10, all 36 rolls)
  for (int b = 0; b < 3; b++) {
    int tot = 0;
    for (int a = 1; a <= 6; a++) for (int d = 1; d <= 6; d++) tot += dicePayout(10, (DBet)b, a, d);
    double rtp = tot / 360.0;
    CHECK(rtp > 0.94 && rtp < 0.97, "dice bet %d RTP %.4f", b, rtp);
  }
  // each die uniform over 1..6, sum distribution triangular
  long sum[13] = {0}, face[2][7] = {{0}};
  Rng q; q.seed(3); const long M = 1800000;
  for (long i = 0; i < M; i++) { int a, b; diceRoll(q, a, b); face[0][a]++; face[1][b]++; sum[a + b]++; }
  for (int d = 0; d < 2; d++)
    for (int f = 1; f <= 6; f++)
      CHECK(fabs(face[d][f] / (double)M - 1 / 6.0) < 0.003, "die %d face %d rate %.4f", d, f, face[d][f] / (double)M);
  for (int s = 2; s <= 12; s++) {
    double want = (6 - abs(s - 7)) / 36.0;
    CHECK(fabs(sum[s] / (double)M - want) < 0.003, "sum %d rate %.4f want %.4f", s, sum[s] / (double)M, want);
  }
}

// ------------------------------------------------------------------ bank
static void testBank() {
  Bank b;
  CHECK(b.chips == 1000, "start 1000");
  CHECK(b.take(100) && b.chips == 900, "take");
  b.pay(G_SLOTS, 100, 600);
  CHECK(b.chips == 1500 && b.biggestWin == 500 && b.played[G_SLOTS] == 1, "pay + stats");
  CHECK(!b.take(5000) && b.chips == 1500, "can't bet more than the balance");
  CHECK(!b.take(1), "below the minimum bet");
  b.chips = 3;
  CHECK(b.broke() && b.refillAvailable(20261013), "broke -> refill available");
  CHECK(b.refill(20261013) && b.chips == 500, "refill to exactly 500 (got %d)", b.chips);
  b.chips = 0;
  CHECK(!b.refill(20261013) && b.chips == 0, "one refill per day");
  CHECK(b.refill(20261014) && b.chips == 500, "next day refills again");
  b.chips = 600;
  CHECK(!b.refill(20261015), "no refill when not broke");
  CHECK(kBets[betIndexFor(30)] == 25 && kBets[betIndexFor(1)] == 5 && kBets[betIndexFor(99999)] == 1000, "betIndexFor");
}

// ------------------------------------------------------------------ animation lands on the outcome
static void testAnim() {
  // reels: every target from many starting positions; stagger left->right
  int bad = 0;
  for (int reel = 0; reel < 3; reel++)
    for (int t = 0; t < kStops; t++)
      for (int k = 0; k < 7; k++) {
        ReelPath p; float from = k * 3.37f + reel;
        p.plan(from, t, 4 + 2 * reel, kStops, reelStopMs(reel));
        if (reelStopUnder(p.at(p.durMs), kStops) != t) bad++;
        if (reelStopUnder(p.at(p.durMs + 500), kStops) != t) bad++;
        if (fabsf(p.at(0) - from) > 1e-4f) bad++;
      }
  CHECK(bad == 0, "reel paths: %d landed off target", bad);
  CHECK(reelStopMs(0) < reelStopMs(1) && reelStopMs(1) < reelStopMs(2), "reels stop left to right");
  {
    ReelPath p; p.plan(0, 5, 4, kStops, 1300);
    float mx = 0; for (uint32_t ms = 0; ms <= 1300; ms += 5) mx = fmaxf(mx, p.at(ms));
    CHECK(mx > p.at(1300) + 0.05f, "reel overshoots and settles back (clunk)");
  }

  // roulette: every pocket, random wheel/ball starts
  bad = 0;
  for (int target = 0; target < 37; target++)
    for (int k = 0; k < 5; k++) {
      RoulettePath p;
      float w0 = k * 1.3f, b0 = -k * 2.1f + 0.4f;
      p.plan(w0, b0, target, 1234 + k * 31 + target);
      if (pocketUnderBall(p.ballRelAt(kRouletteMs)) != target) bad++;
      if (fabsf(wrapTau(p.ballRelAt(kRouletteMs)) - pocketAngle(target)) > 1e-3f &&
          fabsf(wrapTau(p.ballRelAt(kRouletteMs)) - pocketAngle(target) - kTau) > 1e-3f) bad++;
      if (p.radiusAt(kRouletteMs) != 0.f || p.hopAt(kRouletteMs) > 1e-6f) bad++;
      float d = wrapTau(p.ballAt(0) - b0); if (d > 1e-3f && d < kTau - 1e-3f) bad++;   // continuous start
      if (fabsf(p.wheelAt(0) - w0) > 1e-4f) bad++;
    }
  CHECK(bad == 0, "roulette paths: %d bad", bad);
  // the ball runs against the wheel at the start
  {
    RoulettePath p; p.plan(0, 0, 10, 1);
    float dw = p.wheelAt(100) - p.wheelAt(0), db = p.ballAt(100) - p.ballAt(0);
    CHECK(dw > 0 && db < 0, "ball runs against the wheel (dw %.3f db %.3f)", dw, db);
  }

  // coin
  bad = 0;
  for (int res = 0; res < 2; res++)
    for (int k = 0; k < 20; k++) {
      CoinPath c; float a0 = k * 0.77f;
      c.plan(a0, res, 8 + (k % 3) * 2);
      if (coinFaceUp(c.angleAt(kCoinMs)) != res) bad++;
      if (fabsf(cosf(c.angleAt(kCoinMs))) < 0.999f) bad++;      // flat, not on its edge
      if (fabsf(c.angleAt(0) - a0) > 1e-4f) bad++;
      if (c.heightAt(kCoinMs) > 1e-6f) bad++;
      if (c.turn < kTau * 3) bad++;                               // a real flip
    }
  CHECK(bad == 0, "coin paths: %d bad", bad);

  // dice
  bad = 0;
  for (int f = 1; f <= 6; f++) {
    CHECK(dieFaceNormal(f).x + dieFaceNormal(7 - f).x == 0 && dieFaceNormal(f).y + dieFaceNormal(7 - f).y == 0 &&
          dieFaceNormal(f).z + dieFaceNormal(7 - f).z == 0, "opposite faces sum to 7 (%d)", f);
    for (uint32_t seed = 0; seed < 40; seed++)
      for (int which = 0; which < 2; which++) {
        DiePath d; d.plan(f, seed, which);
        M3 m = d.orientAt(kDiceMs);
        if (dieFaceUp(m) != f) bad++;
        V3 up = m * dieFaceNormal(f);
        if (up.y < 0.999f) bad++;                                  // flat on the table
        if (fabsf(d.posAt(kDiceMs).y - 0.5f) > 1e-4f) bad++;
        V3 c0 = m * v3(1, 0, 0), c1 = m * v3(0, 1, 0);
        if (fabsf(dot(c0, c1)) > 1e-4f || fabsf(dot(c0, c0) - 1) > 1e-4f) bad++;   // rotation
      }
  }
  CHECK(bad == 0, "dice paths: %d bad", bad);
  // the dice actually tumble (top face changes during the roll)
  {
    DiePath d; d.plan(3, 7, 0); int changes = 0, last = dieFaceUp(d.orientAt(0));
    for (uint32_t ms = 0; ms <= kDiceMs; ms += 20) { int f = dieFaceUp(d.orientAt(ms)); changes += f != last; last = f; }
    CHECK(changes >= 4, "die tumbles (%d face changes)", changes);
  }
  CHECK(fabsf(cardFlipAt(0, kDealMs) - kPi) < 1e-5f && fabsf(cardFlipAt(kDealMs, kDealMs)) < 1e-5f, "card flips face up");
}

int main() {
  testRng();
  testSlots();
  testBlackjack();
  testRoulette();
  testCoinDice();
  testBank();
  testAnim();
#ifdef CASINO_MUTANT
  printf("(mutant %d build)\n", CASINO_MUTANT);
#endif
  printf("%s: %d checks, %d failed\n", gFail ? "FAIL" : "PASS", gChecks, gFail);
  return gFail ? 1 : 0;
}
