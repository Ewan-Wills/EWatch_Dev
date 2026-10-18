// Casino app (module `casino`): slots, blackjack, roulette, coin flip and dice
// for virtual chips only (no money, no purchases, no network). See NOTES.md.
#pragma once
#include "view.h"

class CasinoView : public View {
public:
  void onEnter() override;
  void onExit() override;
  void render() override;
  void onEvent(const Event &e) override;
  uint16_t desiredFrameMs() const override { return animating ? 1 : 0; }
private:
  bool animating = false;
};

// Console (tests): `casino seed N[,N..] | chips N | state | play | reset | film` (film: scripted video run, see casino_app.cpp)
// (a comma list reseeds at the start of each of the next rounds).
bool casinoConsole(const char *line);
