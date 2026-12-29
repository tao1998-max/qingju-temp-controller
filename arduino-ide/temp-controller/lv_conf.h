#pragma once
#define LV_COLOR_DEPTH 16
#define LV_USE_LOG 0
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_USE_CHART 1
#define LV_USE_KEYBOARD 0
#define LV_USE_TEXTAREA 0
#define LV_MEM_CUSTOM 0
// r11: UI outgrew the 144K pool (boot log: lvgl mem used=100% frag=97%
// free=1112 -> objects/styles fail to allocate, garbled/misaligned UI,
// and the 144K static array starved internal RAM so WiFi init failed
// with ESP_ERR_NO_MEM). Pool is now 384K allocated from PSRAM via
// LV_MEM_POOL_ALLOC (lvglPoolAlloc in display.cpp, internal fallback),
// freeing ~144K of internal SRAM for WiFi/HTTP.
#define LV_MEM_SIZE (384U * 1024U)
#ifdef __cplusplus
extern "C" {
#endif
void *lvglPoolAlloc(unsigned int size);
#ifdef __cplusplus
}
#endif
#define LV_MEM_POOL_ALLOC(size) lvglPoolAlloc(size)

#define LV_USE_SPINBOX 0
#define LV_USE_FONT_COMPRESSED 1
#define LV_DEF_REFR_PERIOD 16
#define LV_INDEV_DEF_READ_PERIOD 10
