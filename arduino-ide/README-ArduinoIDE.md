# Arduino IDE 版说明
与 PlatformIO 版同一套源码（`temp-controller/` 文件夹即 sketch，`.ino` 为原 main.cpp，其余 .cpp/.h 原样）。

## 环境
- Arduino IDE 2.x
- 开发板管理器添加乐鑫官方源，安装 **esp32 by Espressif Systems 4.0.0**（最新稳定版，ESP-IDF 6.1.1 底座）
- 库管理器安装（锁定版本）：
  - **lvgl 9.6.1**
  - **LovyanGFX 1.3.2**
  - **ES3C35P 1.0.1**（jasonbolbach，ST77922 QSPI+触摸驱动）
  - **eModbus**：库管理器无 1.7.7 时，从 https://github.com/eModbus/eModbus 下载 v1.7.7stable ZIP 手动导入
- LVGL 配置：把 sketch 里的 `lv_conf.h` 复制到 Arduino 库目录 `libraries/lvgl/lv_conf.h`（与 lvgl 文件夹同级），或在 lvgl 库的 `src/lv_conf.h` 处替换；本工程已按 `LV_CONF_INCLUDE_SIMPLE` 方式配置。

## 板卡设置（工具菜单）
- 开发板：ESP32S3 Dev Module
- Flash Size：16MB (128Mb)（芯片 25VQ128DSIG 实测确认；选错容量镜像头 byte3 不对会分区校验失败无限重启）
- PSRAM：OPI PSRAM
- Partition Scheme：Custom（使用工程根目录 partitions.csv，16MB 布局 app0/app1 各 6MB，放到 sketch 文件夹内）
- USB CDC On Boot：Enabled（调试串口走 USB，UART0 留给 Modbus 从站）
- Upload Speed：921600
- CPU Frequency：240MHz

## 编译/烧录
打开 `temp-controller/temp-controller.ino`，选端口后上传。硬件未实测，首次上电请按主 README 的接线与安全章节核对。
