// Steps app (pedometer module). Three pages, swipe up/down or tap to switch:
//   0 Today  progress ring to the daily goal, big count, distance + kcal
//   1 Week   7-day bar chart with the goal line
//   2 Goal   daily goal -/+ 500, "count with screen off" toggle
// Side button / swipe right: back to the launcher. Counting itself runs in
// the background (pedometer.cpp); this view only shows it.
#pragma once
#include "view.h"

class PedometerView : public View {
public:
  void onEnter() override;
  void render()  override;
  void onEvent(const Event &e) override;
  uint16_t desiredFrameMs() const override { return 250; }   // cheap: redraws only on change
  bool paintTo(class Arduino_Canvas *canvas) override;

private:
  uint8_t  page = 0;
  uint32_t shownVersion = 0;
  uint8_t  shownMinute = 0xFF;
  uint8_t  shownPage = 0xFF;
  int8_t   pressed = -1;          // goal page: highlighted control
  uint32_t pressedAt = 0;
  void draw(class Arduino_GFX *d);
  void setPage(int p);
};

View *pedometerViewPtr();
