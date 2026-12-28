#pragma once
#include <cstdint>
void displayInit();
void displayTick(); // push one full frame iff LVGL flushed since last call
void displaySetBrightness(uint8_t v);
bool displayBusy(); // frame pending or QSPI DMA still pushing (audio stagger)
bool displayDmaBusy(); // true while the QSPI DMA transfer is still in flight
void displayBacklightOn(); // light panel after first UI frame (boot)
