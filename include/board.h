#pragma once
#include <Arduino.h>
// ES3C35P pin map (LCDwiki official table). Do not change without checking schematic.
namespace board {
constexpr int LCD_CS=10, LCD_SCLK=12, LCD_D0=11, LCD_D1=13, LCD_D2=14, LCD_D3=9, LCD_BL=41;
constexpr int TOUCH_SDA=38, TOUCH_SCL=39, TOUCH_RST=48, TOUCH_INT=47; // ST77922 built-in touch, I2C 0x55
constexpr int RGB_LED=40;
constexpr int SD_CLK=5, SD_CMD=4, SD_D0=6, SD_D1=7, SD_D2=2, SD_D3=3;
constexpr int AMP_EN=1; // speaker amp enable, active LOW (off = high)
constexpr int I2S_MCLK=17, I2S_BCLK=18, I2S_LRCK=21, I2S_DOUT=15, I2S_DIN=16;
constexpr uint8_t CODEC_ADDR=0x18; // ES8311 on shared touch I2C bus
constexpr int BATT_ADC=8;
constexpr int BOOT_BTN=0;
// Expansion header (only free GPIOs on this board):
constexpr int EXP_IO45=45, EXP_IO46=46; // strapping pins! see README hardware notes
// Modbus ports
//  Port A (slave, to PLC/HMI): UART0 IO43 TX / IO44 RX. NOTE: shares USB-serial debug;
//    firmware logs go to USB CDC (Serial) only, never to UART0 in release build.
//  Port B (master, to PT100 485 acquisition module): UART1 remapped to IO46 TX / IO45 RX.
//    IO45/46 are strapping pins: external RS485 transceiver must not pull them to a
//    wrong level during reset (see README: series resistor + no pull-up on IO45,
//    IO46 must be low/floating at boot for normal SPI boot mode).
constexpr int MB_SLAVE_TX=43, MB_SLAVE_RX=44;
constexpr int MB_MASTER_TX=46, MB_MASTER_RX=45;
// Heater/alarm output stage. No free GPIO remains (43/44 slave, 45/46 master),
// so default = 485 IO module on the master bus. Alternatives: I2C IO expander
// TCA9555/PCA9555 @0x20 on IO38/39 (shared with touch), TF slot IO2 (no TF) or
// IO1 (no audio amp). Select at compile time:
//   -DOUTPUT_MODE=3  485 IO module on master bus (default)
//   -DOUTPUT_MODE=0  I2C expander
//   -DOUTPUT_MODE=1  direct GPIO IO2 (heater) + IO3 (alarm), TF card unusable
//   -DOUTPUT_MODE=2  direct GPIO IO1 (heater), alarm via expander/LED only
constexpr uint8_t IOEXP_ADDR=0x20;
constexpr int OUT_HEATER_GPIO=2, OUT_ALARM_GPIO=3, OUT_HEATER_GPIO_ALT=1;
} // namespace board
