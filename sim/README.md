# PC 仿真 (无头软件渲染)
复用固件 src/ui.cpp + 中文字体, LVGL 9.6.1 (取自 .pio/libdeps), 硬件打桩在 sim_main.cpp/Arduino.h。
构建: 先按 build.sh 注释准备 LVGL 对象与字体对象, 再 ./sim/build.sh 输出 /tmp/sim-*.ppm。
注: include/lv_conf.h 必须开 LV_USE_FONT_COMPRESSED=1, 否则中文字体不渲染。
