#pragma once
#include <stdint.h>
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
#define LV_MEM_SIZE (512U * 1024U)
#define LV_USE_SPINBOX 0
#define LV_TICK_CUSTOM 1
#define LV_TICK_CUSTOM_INCLUDE <stdint.h>
#define LV_TICK_CUSTOM_SYS_TIME_EXPR (sim_millis())
#ifdef __cplusplus
extern "C" uint32_t sim_millis(void);
#else
uint32_t sim_millis(void);
#endif
#define LV_USE_FONT_COMPRESSED 1
