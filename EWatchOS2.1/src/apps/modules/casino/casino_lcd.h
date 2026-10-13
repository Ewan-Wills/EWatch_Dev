// Casino: GDMA pixel streaming to the display (casino_lcd.cpp).
#pragma once
#include <stdint.h>

bool casinoLcdDmaBegin();                               // false -> use the CPU path
void casinoLcdDmaEnd();
bool casinoLcdDmaSend(const void *beRgb565, uint32_t bytes);   // after startWrite + writeAddrWindow
bool casinoLcdDmaWait();                                // before endWrite / reusing the buffer
