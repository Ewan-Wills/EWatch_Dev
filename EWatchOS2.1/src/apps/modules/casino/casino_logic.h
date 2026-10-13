// Casino outcome logic: no Arduino, no drawing, host-testable
// (test/casino/host). Every game decides its outcome here first; the views
// only animate towards it. Virtual chips only.
#pragma once
#include <stdint.h>

namespace cz {

// ------------------------------------------------------------------ PRNG
// xoshiro128** (Blackman/Vigna), seeded through splitmix32. The view seeds it
// from esp_random(); tests seed it with fixed values.
struct Rng {
  uint32_t s[4];
  void seed(uint32_t seed);
  uint32_t next();
  uint32_t below(uint32_t n);          // uniform in [0, n), no modulo bias (n > 0)
};

// ------------------------------------------------------------------ slots
enum Sym : uint8_t { CHERRY, LEMON, PLUM, BELL, BAR, SEVEN, DIAMOND, kSymCount };
constexpr int kReels = 3;
constexpr int kStops = 24;                       // stops per reel strip
extern const uint8_t kReelStrip[kReels][kStops]; // symbol at each stop
extern const uint16_t kPay3[kSymCount];          // three of a kind: x bet (total return)
constexpr uint16_t kPayTwoCherry = 4;            // cherry on reels 1+2 (not 3 of a kind)
constexpr uint16_t kPayOneCherry = 1;            // cherry on reel 1 only

struct SlotResult {
  uint8_t stop[kReels];     // strip index on the pay line, per reel
  uint8_t sym[kReels];
  uint16_t mult;            // total return as a multiple of the bet (0 = lose)
  int8_t  lineKind;         // 0 none, 1 one cherry, 2 two cherries, 3 three of a kind
};
uint16_t slotsMultiplier(const uint8_t sym[kReels], int8_t *kind = nullptr);
SlotResult slotsSpin(Rng &r);
SlotResult slotsFromStops(const uint8_t stop[kReels]);
// Exact return-to-player of the strips + paytable (enumerates all 24^3 lines).
double slotsExactRtp(double *hitRate = nullptr);

// ------------------------------------------------------------------ cards
// card = 0..51: rank = card % 13 (0 = A, 1 = 2 .. 9 = 10, 10 = J, 11 = Q, 12 = K),
// suit = card / 13 (0 spades, 1 hearts, 2 diamonds, 3 clubs).
inline int cardRank(uint8_t c) { return c % 13; }
inline int cardSuit(uint8_t c) { return c / 13; }
inline bool suitRed(int s) { return s == 1 || s == 2; }
int cardPoints(uint8_t c);                      // A = 1, 2..10, faces = 10

constexpr int kDecks = 6;
constexpr int kShoeCards = 52 * kDecks;
struct Shoe {
  uint8_t card[kShoeCards];
  int pos = kShoeCards;     // next card; >= cut -> reshuffle before a round
  int cut = kShoeCards * 3 / 4;
  void shuffle(Rng &r);
  bool needsShuffle() const { return pos >= cut; }
  uint8_t draw(Rng &r);     // reshuffles mid-round only if the shoe runs out
};

constexpr int kMaxHand = 11;
struct Hand {
  uint8_t c[kMaxHand];
  uint8_t n = 0;
  void clear() { n = 0; }
  void add(uint8_t card) { if (n < kMaxHand) c[n++] = card; }
  int  value(bool *soft = nullptr) const;       // best total <= 21 if possible
  bool blackjack() const { return n == 2 && value() == 21; }
  bool bust() const { return value() > 21; }
};

// Blackjack rules: 6 decks, dealer stands on all 17s (S17), blackjack pays
// 3:2, double down on any first two cards (one more card), dealer checks for
// blackjack before the player acts (hole card). No split, no insurance.
enum class BjPhase : uint8_t { Idle, PlayerTurn, DealerTurn, Done };
enum class BjOutcome : uint8_t { None, PlayerBlackjack, DealerBlackjack, BothBlackjack,
                                 PlayerBust, DealerBust, PlayerWin, DealerWin, Push };
struct Blackjack {
  Hand player, dealer;
  int32_t bet = 0;          // the stake (doubled by double down)
  bool doubled = false;
  bool holeHidden = true;
  BjPhase phase = BjPhase::Idle;
  BjOutcome outcome = BjOutcome::None;
  int32_t payout = 0;       // total returned to the player (0 on a loss)

  // Deals P D P D(hole). May finish the round at once (blackjacks).
  void deal(Shoe &s, Rng &r, int32_t stake);
  bool canDouble() const { return phase == BjPhase::PlayerTurn && player.n == 2 && !doubled; }
  void hit(Shoe &s, Rng &r);         // player bust -> Done
  void stand();                      // -> DealerTurn
  void doubleDown(Shoe &s, Rng &r);  // caller has taken the extra stake
  // One dealer step (reveal hole, or draw one card, or finish). Returns false
  // when the dealer has nothing left to do (phase becomes Done). The view
  // calls it between animations so each card is dealt visibly.
  bool dealerStep(Shoe &s, Rng &r);
  void settle();                     // sets outcome + payout from the hands
};
bool dealerShouldHit(const Hand &dealer);

// ------------------------------------------------------------------ roulette
constexpr int kPockets = 37;
extern const uint8_t kWheelOrder[kPockets];  // numbers clockwise from 0 (European)
enum class RColor : uint8_t { Green, Red, Black };
RColor rouletteColor(int number);
int wheelIndexOf(int number);                // position of number on the wheel

enum class RBet : uint8_t { Red, Black, Odd, Even, Number };
// Total return as a multiple of the stake: 2 for an even-money win, 36 for a
// straight-up number, 0 on a loss (0 loses every outside bet).
int rouletteMultiplier(RBet bet, int pick, int result);
int rouletteSpin(Rng &r);                    // winning number 0..36

// ------------------------------------------------------------------ coin flip
// Pays 1.95x the stake on a correct call (house edge 2.5 %).
constexpr int kCoinPayNum = 39, kCoinPayDen = 20;
int coinFlip(Rng &r);                        // 0 heads, 1 tails
int32_t coinPayout(int32_t bet, int call, int result);

// ------------------------------------------------------------------ dice
// Two dice. LOW (2-6) and HIGH (8-12) pay 2.3x, SEVEN pays 5.7x the stake.
enum class DBet : uint8_t { Low, Seven, High };
constexpr int kDiceLowHighNum = 23, kDiceLowHighDen = 10;
constexpr int kDiceSevenNum = 57, kDiceSevenDen = 10;
void diceRoll(Rng &r, int &d1, int &d2);
int32_t dicePayout(int32_t bet, DBet b, int d1, int d2);

// ------------------------------------------------------------------ bank
// Chip balance and stats (persisted by the view in NVS "ewcasino").
enum Game : uint8_t { G_SLOTS, G_BLACKJACK, G_ROULETTE, G_COIN, G_DICE, kGames };
constexpr int32_t kStartChips = 1000;
constexpr int32_t kRefillChips = 500;
constexpr int32_t kMinBet = 5;
constexpr int kBetSteps = 8;
extern const int32_t kBets[kBetSteps];      // 5 10 25 50 100 250 500 1000

struct Bank {
  int32_t chips = kStartChips;
  int32_t biggestWin = 0;                   // largest net win of one round
  uint32_t played[kGames] = {0, 0, 0, 0, 0};
  int64_t wagered = 0, returned = 0;
  uint32_t refillDay = 0;                   // yyyymmdd of the last free refill

  bool canBet(int32_t bet) const { return bet >= kMinBet && bet <= chips; }
  bool take(int32_t bet);                   // stake leaves the balance
  void pay(Game g, int32_t stake, int32_t payout);  // round over: count + return
  bool broke() const { return chips < kMinBet; }
  // Free refill to kRefillChips, once per calendar day, only when broke.
  bool refillAvailable(uint32_t today) const { return broke() && refillDay != today; }
  bool refill(uint32_t today);
};
// Largest bet step <= limit (at least kBets[0]).
int betIndexFor(int32_t limit);

}  // namespace cz
