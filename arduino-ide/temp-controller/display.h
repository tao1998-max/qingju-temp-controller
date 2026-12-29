#pragma once
#include <cstdint>
void displayInit();
void displayTick(); // push one full frame iff LVGL flushed since last call
void displaySetBrightness(uint8_t v);
bool displayBusy(); // frame pending or QSPI DMA still pushing (audio stagger)
bool displayDmaBusy(); // true while the QSPI DMA transfer is still in flight
void displayWaitDmaIdle(); // r14: block until QSPI DMA done (render/DMA PSRAM stagger)
void displayBacklightOn(); // light panel after first UI frame (boot)
bool displayRenderBlockedByClick(); // r14: skip render while click plays (strict stagger)
