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
#define LV_MEM_SIZE (144U * 1024U) // v34: 144K -- 112K ran out (NULL malloc -> crash) when the timer screen + keypad opened together

#define LV_USE_SPINBOX 0
#define LV_USE_FONT_COMPRESSED 1
#define LV_DEF_REFR_PERIOD 16
#define LV_INDEV_DEF_READ_PERIOD 10
