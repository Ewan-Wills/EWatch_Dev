// dvd: the "DVD player loading" screensaver as an app.
//
// An original EWATCH logo (bold italic wordmark over a flat disc) bounces
// around the screen, changes colour on every wall hit, and everybody waits
// for it to hit a corner exactly. See NOTES.md for controls and design.
#pragma once
#include "view.h"

View *dvdViewPtr();

// Optional screensaver mode (Settings-free: toggled from the app's HUD,
// stored in NVS "dvd"/"saver"). screensaver.cpp calls these, guarded by
// EW_APP_DVD, and falls back to its painting when dvdSaverEnabled() is false.
bool     dvdSaverEnabled();
void     dvdSaverEnter();
void     dvdSaverExit();
void     dvdSaverRender();
uint16_t dvdSaverFrameMs();
