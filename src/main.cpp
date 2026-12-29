#include <Arduino.h>
#include <lvgl.h>
#include "params.h"
#include "state.h"
#include "board.h"
#include "display.h"
#include "ui.h"
#include "control.h"
#include "modbus_if.h"
#include "audio.h"
#include "net.h"
#include "program.h"
#include "version.h"
#include <esp_task_wdt.h>
#include <esp_ota_ops.h>

void paramsTick();
static uint32_t lastControl=0,lastUi=0,lastHist=0,lastLed=0;

void setup(){
  Serial.begin(115200); // USB CDC debug only; UART0 is Modbus slave port
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  // HWCDC blocks up to ~2 s per write when the USB host is not reading the
  // port (TX ring full, 20 x 100 ms retries) -- log lines from showPage/uiTick
  // froze the UI whenever no serial monitor was attached. 0 = drop, never block.
  Serial.setTxTimeoutMs(0);
#endif
  esp_ota_mark_app_valid_cancel_rollback(); // r7: confirm OTA image once we reach setup
  stateInit(); // history ring buffers (PSRAM, 2 h) -- before anything reads them
  paramsLoad();
  programInit(); // recipes + power-loss resume checkpoint
  displayInit();
  uiInit();
  controlInit();
  modbusInit();
  audioInit(); // after displayInit: ES8311 shares the touch I2C bus
  // task watchdog: a hung loop must reboot (outputs then depend on the IO
  // module comms watchdog) rather than freeze with the heater latched on
  esp_task_wdt_config_t wdt={.timeout_ms=8000,.idle_core_mask=0,.trigger_panic=true};
  // Arduino core may already have initialised TWDT; reconfigure instead of
  // re-init (which logs "TWDT already initialized").
  if(esp_task_wdt_init(&wdt) == ESP_ERR_INVALID_STATE) esp_task_wdt_reconfigure(&wdt);
  esp_task_wdt_add(nullptr);
  // English-only banner: Chinese bytes garble on serial monitors
  // that are not set to UTF-8 (seen on hardware v22 log).
  // Render + push the first UI frame while the backlight is still
  // off, then light the panel over the finished frame (v25: no
  // one-frame garble at power-up).
  // r10: render the first frame completely before backlight: one
  // lv_timer_handler() pass may only flush part of the screen when
  // the UI tree is large; loop until no dirty frame remains.
  for(int i=0;i<20;i++){ lv_timer_handler(); displayTick(); if(!displayBusy()) break; delay(10); }
  { lv_mem_monitor_t m; lv_mem_monitor(&m);
    Serial.printf("lvgl mem: used=%u%% frag=%u%% free=%u\n", (unsigned)m.used_pct, (unsigned)m.frag_pct, (unsigned)m.free_size); }
  displayBacklightOn();
  // r9: WiFi deferred to loop() ~4 s after boot, and NO forced full
  // repaint around AP start (r8 repainted exactly while the radio
  // spun up and made garble worse). First frame settles clean.
  Serial.printf("QingJu TempController %s (ES3C35P ESP32-S3 N16R8) built %s ready\n", FW_VERSION_STR, FW_BUILD_DATE);
  audioBoot();
}
void loop(){
  esp_task_wdt_reset();
  static bool netStarted=false;
  if(!netStarted && millis()>4000){ netStarted=true; netInit(); }
  // r10: self-heal invalidate removed (repo path has none)
  displayWaitDmaIdle(); // r14: render must not overlap QSPI DMA (PSRAM contention -> yellow stripes)
  if(!displayRenderBlockedByClick()) lv_timer_handler(); // r14: strict click stagger
  displayTick();
  modbusTick();
  paramsTick();
  uint32_t now=millis();
  if(now-lastControl>=100){ lastControl=now; controlTick(); }
  if(now-lastUi>=250){ lastUi=now; uiTick(); }
  if(now-lastHist>=5000){
    lastHist=now;
    S.history[S.histHead]=S.sensorOk?S.pv:NAN; // fault = gap, not stale PV
    S.spHistory[S.histHead]=programEffectiveSp();
    S.progHistory[S.histHead]=programActive()?programElapsedSec():-1.0f; // program-timeline stamp for the curve page
    S.histHead=(S.histHead+1)%State::HIST_N;
    S.histPushes++;
  }
  if(now-lastLed>=500){ // RGB status LED: green run / red alarm / blue stop
    lastLed=now;
    if(S.alarmAny) rgbLedWrite(board::RGB_LED,40,0,0);
    else if(P.runEnable) rgbLedWrite(board::RGB_LED,0,30,10);
    else rgbLedWrite(board::RGB_LED,0,0,30);
  }
  static uint32_t lastHeap=0;
  if(now-lastHeap>=60000){ lastHeap=now;
    Serial.printf("heap free=%u min=%u uptime=%lus\n",
      (unsigned)ESP.getFreeHeap(),(unsigned)ESP.getMinFreeHeap(),
      (unsigned long)(now/1000));
  }
  delay(1); // r12: halve loop latency (touch/modbus poll)
}
