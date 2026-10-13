// stocks — live market tracker. The Mac companion (companions/stocks/
// stocks_feed.py) pushes history for six zoom levels and live per-second
// prices over USB serial; the watch draws one ticker at a time: name, status
// (LIVE / DELAYED / CLOSED / PROXY / TEST), big price, change over the window,
// zoom chips, an auto-scaled gradient chart with a live dot and a time axis.
//
// Controls: swipe left / tap right half of chart = next ticker; tap left half =
// previous; swipe up = zoom in (shorter window), swipe down = zoom out; tap a
// chip = that window; long press = auto-cycle on/off; swipe right / side
// button / top-left = back (OS-wide).
//
// The watch does no networking. Protocol: stocks_store.h. A dedicated RX task
// reads Serial while the screen is up (console paused); the OS console also
// forwards ">>" lines here (ewlog.cpp, EW_APP_STOCKS), which is how ewt with
// keepcon and the ewsim_host fixtures feed it.
#pragma once
#include "view.h"

class StocksView : public View {
public:
  void onEnter() override;
  void render()  override;
  void onEvent(const Event &e) override;
  void onExit()  override;
  uint16_t desiredFrameMs() const override { return frameMs_; }

private:
  int      cur_        = 0;      // ticker index
  int      res_        = 0;      // requested zoom level (stk::kRes)
  bool     full_       = true;   // repaint everything next frame
  uint32_t lastRev_    = 0xFFFFFFFF;
  uint32_t headerSig_  = 0;
  uint16_t frameMs_    = 0;
  // y scale easing
  float    dispLo_ = 0, dispHi_ = 0;
  bool     scaleInit_ = false;
  double   dispEnd_ = 0;         // eased right edge for polled (non-live) data
  int      scaleKey_ = -1;       // symbol hash the scale/price flash belong to
  // price flash
  float    lastPrice_ = 0;
  uint32_t flashMs_ = 0;
  bool     flashUp_ = true;
  // touch
  uint16_t downX_ = 0, downY_ = 0;
  uint32_t downMs_ = 0;
  bool     fingerDown_ = false, longDone_ = false;
  // auto-cycle
  uint16_t autoSecs_ = 0;
  uint32_t autoMs_ = 0;

  void step(int dir);
  void zoom(int dir);
};

// Feed one protocol line (">>..."). Safe from any task. Used by the RX task
// and by the OS console hook (ewlog.cpp).
void stocksFeedLine(const char *line);
