// Casino module internals shared by the menu and the five games.
#pragma once
#include <stdint.h>
#include "casino_logic.h"
#include "casino_anim.h"
#include "casino_gfx.h"

namespace cz {

// ------------------------------------------------------------------ palette
constexpr uint16_t kGold    = rgb(244, 196, 64);
constexpr uint16_t kGoldDk  = rgb(150, 105, 20);
constexpr uint16_t kCream   = rgb(250, 244, 226);
constexpr uint16_t kRed     = rgb(214, 40, 48);
constexpr uint16_t kRedDk   = rgb(110, 14, 22);
constexpr uint16_t kInk     = rgb(16, 16, 20);
constexpr uint16_t kDim     = rgb(150, 150, 160);
constexpr uint16_t kFelt    = rgb(18, 120, 64);
constexpr uint16_t kFeltDk  = rgb(4, 44, 24);
constexpr uint16_t kGreen   = rgb(48, 209, 88);
constexpr uint16_t kBtn     = rgb(44, 44, 52);
constexpr uint16_t kBtnHi   = rgb(84, 84, 96);

// ------------------------------------------------------------------ app state
struct App {
  Bank bank;
  Rng rng;
  Shoe shoe;
  uint8_t betIdx[kGames] = {1, 1, 1, 1, 1};
  int32_t hidden = 0;          // chips already won but not yet revealed by an animation
  float shown = 0;             // the balance on screen (rolls up to the real one)
  uint32_t lastMs = 0;
  int pressed = -1;            // button id held down (drawn highlighted)
  int32_t bet(Game g) const;   // kBets[betIdx[g]] (film mode: dice is always all-in, see casino_app.cpp)
};
extern App app;

int32_t shownTarget();         // bank.chips - hidden
void reveal(int32_t amount);   // part of `hidden` becomes visible (rolls up)
void save();                   // bank -> NVS
uint32_t today();              // yyyymmdd from the RTC
void buzz(uint8_t strength, uint16_t ms);
void bigWinBuzz();
void requestBankrupt();        // after the round: go to the bankrupt page

// ------------------------------------------------------------------ shared UI
// Button ids used by the shared bet row.
enum : int { B_MINUS = 100, B_PLUS = 101, B_ACTION = 102 };
struct Rect {
  int16_t x, y, w, h;
  bool in(int px, int py, int slop = 4) const {
    return px >= x - slop && px < x + w + slop && py >= y - slop && py < y + h + slop;
  }
};
constexpr Rect kMinus = {14, 218, 44, 44};
constexpr Rect kPlus  = {110, 218, 44, 44};
constexpr Rect kAction = {160, 218, 66, 44};

void drawHeader(StripGfx &g, const Target &t, const char *title);
void drawChipIcon(const Target &t, float cx, float cy, float r, uint16_t c);
// - BET + and the action pill; enabled=false greys everything (animating).
void drawBetRow(StripGfx &g, const Target &t, Game game, const char *action, bool enabled,
                uint16_t actionColor);
int  hitBetRow(int x, int y);  // B_MINUS / B_PLUS / B_ACTION / -1
void betStep(Game game, int dir);
// A pill button; `on` = selected (gold ring), dim = disabled.
void pill(StripGfx &g, const Rect &r, const char *label, uint16_t bg, uint16_t fg,
          bool pressed, bool on = false, bool dim = false, const GFXfont *font = nullptr);
void banner(StripGfx &g, const Target &t, int y, const char *s, uint16_t color, uint32_t ageMs);
// Starts a round: takes the stake. False (and bankrupt/clamp handling) if it can't.
bool stake(Game game, int32_t amount);

// ------------------------------------------------------------------ art (casino_art.cpp)
bool artInit();                       // textures (PSRAM), once
extern Tex gSym[kSymCount];           // slot symbols 60x48
extern Tex gCardBack;                 // 44x62
const Tex &cardTex(uint8_t card);     // 44x62, cached
extern Tex gCoin[2];                  // heads, tails 64x64 (keyed outside the disc)
extern Tex gDie[7];                   // faces 1..6, 40x40
void drawSuit(const Target &t, int suit, float cx, float cy, float s, uint16_t c);
void drawSymbolSmall(const Target &t, int sym, float x, float y, float w, float h);

// ------------------------------------------------------------------ games
class GameView {
public:
  virtual ~GameView() {}
  virtual Game id() const = 0;
  virtual void enter() {}
  virtual bool update(uint32_t now) = 0;          // true while animating
  virtual void prepare(uint32_t now) { (void)now; }
  virtual void draw(StripGfx &g, const Target &t) = 0;
  virtual int  hit(int x, int y) = 0;             // button id or -1
  virtual void fire(int id) = 0;
  virtual void shake() {}
  virtual bool idle() const = 0;                  // between rounds
  // console test hook: one round with the default choice
  virtual void autoplay() { fire(B_ACTION); }
};
GameView *slotsGame();
GameView *blackjackGame();
GameView *rouletteGame();
GameView *coinGame();
GameView *diceGame();

// Lighting shared by the 3D scenes.
int lightShade(V3 normalWorld, int ambient = 110);

}  // namespace cz
