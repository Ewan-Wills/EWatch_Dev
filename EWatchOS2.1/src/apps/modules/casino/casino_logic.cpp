// Casino outcome logic. See casino_logic.h and NOTES.md (rules, RTP).
//
// CASINO_MUTANT (host tests only, test/casino/host): each value plants one
// known bug so the test suite can prove it catches it. Never set in firmware.
#include "casino_logic.h"

#ifndef CASINO_MUTANT
#define CASINO_MUTANT 0
#endif

namespace cz {

// ------------------------------------------------------------------ PRNG
static inline uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

void Rng::seed(uint32_t v) {
  for (int i = 0; i < 4; i++) {          // splitmix32
    v += 0x9E3779B9u;
    uint32_t z = v;
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    s[i] = z ^ (z >> 16);
  }
  if (!(s[0] | s[1] | s[2] | s[3])) s[0] = 1;
}

uint32_t Rng::next() {
  uint32_t result = rotl(s[1] * 5, 7) * 9;
  uint32_t t = s[1] << 9;
  s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
  s[2] ^= t;
  s[3] = rotl(s[3], 11);
  return result;
}

uint32_t Rng::below(uint32_t n) {
  // Lemire's multiply-shift with rejection: exactly uniform.
  uint64_t m = (uint64_t)next() * n;
  uint32_t lo = (uint32_t)m;
  if (lo < n) {
    uint32_t thresh = (0u - n) % n;
    while (lo < thresh) { m = (uint64_t)next() * n; lo = (uint32_t)m; }
  }
  return (uint32_t)(m >> 32);
}

// ------------------------------------------------------------------ slots
// Per reel: 6 cherry, 5 lemon, 4 plum, 4 bell, 2 bar, 2 seven, 1 diamond.
#define C CHERRY
#define L LEMON
#define P PLUM
#define B BELL
#define R BAR
#define S SEVEN
#define D DIAMOND
const uint8_t kReelStrip[kReels][kStops] = {
  {C, L, P, B, C, R, L, C, P, S, L, B, C, P, D, L, C, B, R, P, L, C, S, B},
  {L, C, B, P, S, C, L, R, C, P, B, L, D, C, P, L, B, C, S, L, R, C, P, B},
#if CASINO_MUTANT == 1
  {P, C, L, B, R, C, D, L, P, C, B, S, L, C, P, B, C, L, R, P, C, S, D, B},  // a 2nd diamond
#else
  {P, C, L, B, R, C, D, L, P, C, B, S, L, C, P, B, C, L, R, P, C, S, L, B},
#endif
};
#undef C
#undef L
#undef P
#undef B
#undef R
#undef S
#undef D

const uint16_t kPay3[kSymCount] = {8, 12, 20, 30, 60, 100, 250};

uint16_t slotsMultiplier(const uint8_t sym[kReels], int8_t *kind) {
  int8_t k = 0;
  uint16_t m = 0;
  if (sym[0] == sym[1] && sym[1] == sym[2]) { k = 3; m = kPay3[sym[0]]; }
  else if (sym[0] == CHERRY && sym[1] == CHERRY) { k = 2; m = kPayTwoCherry; }
#if CASINO_MUTANT == 2
  else if (sym[2] == CHERRY) { k = 1; m = kPayOneCherry; }     // wrong reel
#else
  else if (sym[0] == CHERRY) { k = 1; m = kPayOneCherry; }
#endif
  if (kind) *kind = k;
  return m;
}

SlotResult slotsFromStops(const uint8_t stop[kReels]) {
  SlotResult r;
  for (int i = 0; i < kReels; i++) {
    r.stop[i] = stop[i] % kStops;
    r.sym[i] = kReelStrip[i][r.stop[i]];
  }
  r.mult = slotsMultiplier(r.sym, &r.lineKind);
  return r;
}

SlotResult slotsSpin(Rng &rng) {
  uint8_t st[kReels];
  for (int i = 0; i < kReels; i++) st[i] = (uint8_t)rng.below(kStops);
  return slotsFromStops(st);
}

double slotsExactRtp(double *hitRate) {
  uint64_t ret = 0, hits = 0, n = 0;
  uint8_t st[kReels];
  for (st[0] = 0; st[0] < kStops; st[0]++)
    for (st[1] = 0; st[1] < kStops; st[1]++)
      for (st[2] = 0; st[2] < kStops; st[2]++) {
        SlotResult r = slotsFromStops(st);
        ret += r.mult; hits += r.mult > 0; n++;
      }
  if (hitRate) *hitRate = (double)hits / n;
  return (double)ret / n;
}

// ------------------------------------------------------------------ cards
int cardPoints(uint8_t c) {
  int r = cardRank(c);
  if (r == 0) return 1;
  if (r >= 9) return 10;
  return r + 1;
}

void Shoe::shuffle(Rng &r) {
  for (int i = 0; i < kShoeCards; i++) card[i] = (uint8_t)(i % 52);
  for (int i = kShoeCards - 1; i > 0; i--) {        // Fisher-Yates
    int j = (int)r.below((uint32_t)i + 1);
    uint8_t t = card[i]; card[i] = card[j]; card[j] = t;
  }
  pos = 0;
}

uint8_t Shoe::draw(Rng &r) {
  if (pos >= kShoeCards) shuffle(r);
  return card[pos++];
}

int Hand::value(bool *soft) const {
  int total = 0;
  bool ace = false;
  for (int i = 0; i < n; i++) { total += cardPoints(c[i]); if (cardRank(c[i]) == 0) ace = true; }
  bool s = false;
  if (ace && total + 10 <= 21) { total += 10; s = true; }
  if (soft) *soft = s;
  return total;
}

bool dealerShouldHit(const Hand &d) {
#if CASINO_MUTANT == 3
  bool soft; int v = d.value(&soft);
  return v < 17 || (v == 17 && soft);                    // H17 instead of S17
#else
  return d.value() < 17;                                 // stands on all 17s
#endif
}

void Blackjack::deal(Shoe &s, Rng &r, int32_t stake) {
  player.clear(); dealer.clear();
  bet = stake; doubled = false; holeHidden = true;
  outcome = BjOutcome::None; payout = 0;
  if (s.needsShuffle()) s.shuffle(r);
  player.add(s.draw(r)); dealer.add(s.draw(r));
  player.add(s.draw(r)); dealer.add(s.draw(r));
  phase = BjPhase::PlayerTurn;
  if (player.blackjack() || dealer.blackjack()) {      // dealer peeks; round over
    holeHidden = false;
    phase = BjPhase::Done;
    settle();
  }
}

void Blackjack::hit(Shoe &s, Rng &r) {
  if (phase != BjPhase::PlayerTurn) return;
  player.add(s.draw(r));
  if (player.bust()) { holeHidden = false; phase = BjPhase::Done; settle(); }
  else if (player.value() == 21) stand();
}

void Blackjack::stand() {
  if (phase == BjPhase::PlayerTurn) phase = BjPhase::DealerTurn;
}

void Blackjack::doubleDown(Shoe &s, Rng &r) {
  if (!canDouble()) return;
  bet *= 2; doubled = true;
  player.add(s.draw(r));
  if (player.bust()) { holeHidden = false; phase = BjPhase::Done; settle(); }
  else phase = BjPhase::DealerTurn;
}

bool Blackjack::dealerStep(Shoe &s, Rng &r) {
  if (phase != BjPhase::DealerTurn) return false;
  if (holeHidden) { holeHidden = false; return true; }
  if (dealerShouldHit(dealer)) { dealer.add(s.draw(r)); return true; }
  phase = BjPhase::Done;
  settle();
  return false;
}

void Blackjack::settle() {
  int pv = player.value(), dv = dealer.value();
  bool pbj = player.blackjack() && !doubled, dbj = dealer.blackjack();
  if (pbj && dbj)        { outcome = BjOutcome::BothBlackjack; payout = bet; }
#if CASINO_MUTANT == 4
  else if (pbj)          { outcome = BjOutcome::PlayerBlackjack; payout = bet * 2; }   // 1:1
#else
  else if (pbj)          { outcome = BjOutcome::PlayerBlackjack; payout = bet + bet * 3 / 2; }
#endif
  else if (dbj)          { outcome = BjOutcome::DealerBlackjack; payout = 0; }
  else if (pv > 21)      { outcome = BjOutcome::PlayerBust; payout = 0; }
  else if (dv > 21)      { outcome = BjOutcome::DealerBust; payout = bet * 2; }
  else if (pv > dv)      { outcome = BjOutcome::PlayerWin; payout = bet * 2; }
  else if (pv < dv)      { outcome = BjOutcome::DealerWin; payout = 0; }
  else                   { outcome = BjOutcome::Push; payout = bet; }
  phase = BjPhase::Done;
}

// ------------------------------------------------------------------ roulette
const uint8_t kWheelOrder[kPockets] = {
  0, 32, 15, 19, 4, 21, 2, 25, 17, 34, 6, 27, 13, 36, 11, 30, 8, 23, 10,
  5, 24, 16, 33, 1, 20, 14, 31, 9, 22, 18, 29, 7, 28, 12, 35, 3, 26};

RColor rouletteColor(int n) {
  if (n <= 0 || n > 36) return RColor::Green;
  // Red: 1-10 and 19-28 odd numbers; 11-18 and 29-36 even numbers.
  bool odd = n & 1;
#if CASINO_MUTANT == 5
  bool red = odd;                                          // naive "odd = red"
#else
  bool red = ((n >= 1 && n <= 10) || (n >= 19 && n <= 28)) ? odd : !odd;
#endif
  return red ? RColor::Red : RColor::Black;
}

int wheelIndexOf(int n) {
  for (int i = 0; i < kPockets; i++) if (kWheelOrder[i] == n) return i;
  return 0;
}

int rouletteMultiplier(RBet bet, int pick, int res) {
  if (bet == RBet::Number) return res == pick ? 36 : 0;
  if (res == 0) return 0;
  switch (bet) {
    case RBet::Red:   return rouletteColor(res) == RColor::Red ? 2 : 0;
    case RBet::Black: return rouletteColor(res) == RColor::Black ? 2 : 0;
    case RBet::Odd:   return (res & 1) ? 2 : 0;
    case RBet::Even:  return (res & 1) ? 0 : 2;
    default:          return 0;
  }
}

int rouletteSpin(Rng &r) { return (int)r.below(kPockets); }

// ------------------------------------------------------------------ coin
int coinFlip(Rng &r) { return (int)r.below(2); }
int32_t coinPayout(int32_t bet, int call, int result) {
  return call == result ? bet * kCoinPayNum / kCoinPayDen : 0;
}

// ------------------------------------------------------------------ dice
void diceRoll(Rng &r, int &d1, int &d2) {
  d1 = 1 + (int)r.below(6);
#if CASINO_MUTANT == 6
  d2 = 1 + (int)r.below(5);                                // a die missing its 6
#else
  d2 = 1 + (int)r.below(6);
#endif
}

int32_t dicePayout(int32_t bet, DBet b, int d1, int d2) {
  int s = d1 + d2;
  switch (b) {
    case DBet::Low:   return s <= 6 ? bet * kDiceLowHighNum / kDiceLowHighDen : 0;
    case DBet::High:  return s >= 8 ? bet * kDiceLowHighNum / kDiceLowHighDen : 0;
    case DBet::Seven: return s == 7 ? bet * kDiceSevenNum / kDiceSevenDen : 0;
  }
  return 0;
}

// ------------------------------------------------------------------ bank
const int32_t kBets[kBetSteps] = {5, 10, 25, 50, 100, 250, 500, 1000};

int betIndexFor(int32_t limit) {
  int i = 0;
  while (i + 1 < kBetSteps && kBets[i + 1] <= limit) i++;
  return i;
}

bool Bank::take(int32_t bet) {
  if (!canBet(bet)) return false;
  chips -= bet;
  return true;
}

void Bank::pay(Game g, int32_t stake, int32_t payout) {
  if (g < kGames) played[g]++;
  wagered += stake;
  returned += payout;
  chips += payout;
  int32_t net = payout - stake;
  if (net > biggestWin) biggestWin = net;
}

bool Bank::refill(uint32_t today) {
  if (!refillAvailable(today)) return false;
#if CASINO_MUTANT == 7
  chips += kRefillChips;                                   // tops up instead of setting
#else
  chips = kRefillChips;
#endif
  refillDay = today;
  return true;
}

}  // namespace cz
