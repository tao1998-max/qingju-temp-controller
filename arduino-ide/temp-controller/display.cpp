#include "display.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include "audio.h" // audioClickActive(): v34 click/DMA mutual exclusion
#include <Wire.h>
#include "board.h"
#include "params.h"
// v23: QSPI 40 MHz (library default 60, vendor 80 corrupts).
// Full-frame push reads the 307 KB canvas from PSRAM; at 60 MHz
// under rapid-tap contention (audio + rotation copy + LVGL) the
// panel DMA occasionally byte-shifted rows (yellow stripes).
// 40 MHz = clean APB/2 divider with real margin; push ~15 ms.
#define LCD_SPI_FREQ 40000000
#include <LGFX_ES3C35P.hpp>
#include <lvgl.h>

// Display path aligned with the ES3C35P library's official FingerPaint
// example: panel stays in native portrait (setRotation(0)), everything is
// drawn into a full-screen PSRAM sprite and pushSprite(0,0) once per frame.
// The ST77922 column-pair rule (even x / even width write windows) makes
// partial direct writes garble, and hardware rotation(1) remaps which axis
// the rule applies to -- so the 480x320 landscape UI is rotated in software
// into the 320x480 sprite instead of using MADCTL rotation.
static LGFX lcd;
static LGFX_Sprite canvas(&lcd);
static lv_display_t *disp;
static uint16_t *frame = nullptr; // LVGL logical landscape framebuffer
static constexpr int W = 480, H = 320; // logical landscape

static bool frameDirty = false;
static void flushCb(lv_display_t *d, const lv_area_t *area, uint8_t *px){
  // PARTIAL render mode: px holds only the dirty logical rect. Rotate just
  // that rect into the portrait canvas backing store and mark dirty;
  // displayTick() then pushes the WHOLE sprite once (official example
  // path). v10 pushed partial panel windows instead and garbled on
  // hardware (purple/pink colours + diagonal stripes): the ST77922
  // window/stride/byte-order rules for setAddrWindow+writePixels do not
  // match the sprite path, so partial window pushes are not used.
  // v21 ghosting fix: pushSprite() DMA is asynchronous -- Bus_SPI
  // writeBytes() returns while the last DMA chunk (up to 32KB) is
  // still reading the canvas from PSRAM. Writing the next scroll
  // frame into the canvas before that finishes makes the panel
  // receive a mix of old/new positions (group-title text showed
  // multiple offset copies on hardware; sim copies synchronously
  // so it never reproduced). Wait for DMA before the first canvas
  // write of each new frame; LVGL rendering into the band buffer
  // before this point still overlaps the transfer.
  if(!frameDirty) lcd.waitDMA();
  const uint16_t *src = (const uint16_t*)px;
  uint16_t *dst = (uint16_t*)canvas.getBuffer();
  const int aw = area->x2 - area->x1 + 1;
  // v12 tiled transpose: the naive loop wrote the PSRAM canvas with a
  // 640-byte stride per pixel (cache-hostile). Transpose tiles in
  // internal RAM first, then write each canvas column contiguously.
  // v34: 48-row tiles (matches the LVGL partial band height) and paired
  // 32-bit stores on the PSRAM side -- same mapping/byte order, bit-identical
  // frame, about half the store instructions (copy phase 21 ms -> ~13 ms).
  static uint16_t tile[48][32];
  for(int ty = area->y1; ty <= area->y2; ty += 48){
    const int th = min(48, (int)area->y2 - ty + 1);
    for(int tx = area->x1; tx <= area->x2; tx += 32){
      const int tw = min(32, (int)area->x2 - tx + 1);
      for(int dy = 0; dy < th; dy++){
        const uint16_t *row = src + (ty + dy - area->y1) * aw + (tx - area->x1);
        uint16_t *t = tile[dy];
        for(int dx = 0; dx < tw; dx++)
          t[dx] = __builtin_bswap16(row[dx]); // LE -> panel BE
      }
      for(int dx = 0; dx < tw; dx++){
        uint16_t *col = dst + (H - 1 - (ty + th - 1)) + (tx + dx) * H;
        int dy = 0;
        if(((uintptr_t)col & 2u) && dy < th) col[dy++] = tile[th - 1][dx]; // 4-byte align
        for(; dy + 1 < th; dy += 2){
          uint32_t v = (uint32_t)tile[th - 1 - dy][dx] |
                       ((uint32_t)tile[th - 2 - dy][dx] << 16);
          *(uint32_t*)(col + dy) = v; // col+dy is 4-byte aligned here
        }
        if(dy < th) col[dy] = tile[th - 1 - dy][dx];
      }
    }
  }
  frameDirty = true;
  lv_display_flush_ready(d);
}
void displayTick(){
  // Official-example rule: push one frame only when something changed,
  // idle loops never touch the panel. Multiple LVGL flushes within one
  // lv_timer_handler() pass coalesce into a single full push here.
  if(!frameDirty) return;
  if(audioClickActive()) return; // v34: defer the push until the click sound ends (no QSPI DMA overlap -> no yellow stripes)
  frameDirty = false;
  canvas.pushSprite(0, 0);
}
bool displayBusy(){ return frameDirty || lcd.dmaBusy(); }
bool displayDmaBusy(){ return lcd.dmaBusy(); }
static bool screenAsleep=false, swallowTouch=false;
static void touchCb(lv_indev_t *, lv_indev_data_t *data){
  int32_t tx=0, ty=0;
  bool touched=lcd.getTouch(&tx, &ty); // as in FingerPaint example; raw portrait coords
  if(screenAsleep && touched){
    // first tap only wakes: do not let it fall through as a button click
    swallowTouch=true; screenAsleep=false;
    lcd.setBrightness(P.brightness);
    lv_display_trigger_activity(disp);
  }
  if(swallowTouch){
    if(!touched) swallowTouch=false;
    data->state=LV_INDEV_STATE_RELEASED; return;
  }
  if(touched){
    // inverse of flush rotation: lx = ty, ly = 319 - tx
    data->point.x = ty;
    data->point.y = (H - 1) - tx;
    data->state = LV_INDEV_STATE_PRESSED;
  }else data->state = LV_INDEV_STATE_RELEASED;
}
void displaySetBrightness(uint8_t v){
  static int last=-1;
  if(v==last) return; // uiTick calls this at 4 Hz; only write on change
  last=v; screenAsleep=(v==0); lcd.setBrightness(v);
}
void displayInit(){
  { // Boot I2C scan BEFORE lcd.init(): Arduino Wire is I2C0, touch is lgfx
    // I2C1, both on SDA38/SCL39. Wire.begin() after lcd.init() re-routes
    // GPIO38/39 to I2C0 and touch transactions on I2C1 go nowhere.
    // Scanning first, then Wire.end(), lets lcd.init() claim the pins.
    // Release touch reset first: on cold boot the ST77922 touch block may
    // still be held in reset until lcd.init(), so a scan before that
    // misses 0x55 (seen on hardware: only 0x18 found). lcd.init() later
    // re-pulses RST properly, so just driving it high here is safe.
    pinMode(48, OUTPUT); digitalWrite(48, HIGH); delay(50);
    Wire.begin(38, 39);
    Serial.print("I2C scan:");
    int found=0;
    for(uint8_t a=1;a<127;a++){
      Wire.beginTransmission(a);
      if(Wire.endTransmission()==0){ Serial.printf(" 0x%02X",a); found++; }
    }
    Serial.printf(" (%d device(s), touch expect 0x55)\n",found);
    Wire.end();
  }
  // v25 boot-glitch fix: hold backlight OFF until the first real UI
  // frame is on the panel. lcd.init() ends with
  // setBrightness(_brightness) (default 127), lighting up whatever
  // random GRAM / half-initialised frame the panel holds -- the
  // one-frame garble seen at power-up. Pre-setting brightness 0
  // makes init finish dark; GPIO41 held low covers the window
  // before the PWM channel is configured. displayBacklightOn()
  // (called from setup after the first lv_timer_handler +
  // displayTick) turns it on over a finished frame.
  pinMode(41, OUTPUT); digitalWrite(41, LOW); // LCD_BL, high = on
  lcd.setBrightness(0);
  lcd.init();
  lcd.setRotation(0); // native portrait, as in the official example
  canvas.setPsram(true);
  canvas.setColorDepth(16);
  if(!canvas.createSprite(lcd.width(), lcd.height())){
    Serial.println("FATAL: canvas sprite alloc failed - PSRAM (qio_opi) enabled?");
    delay(1000); ESP.restart();
  }
  // Clear canvas to the UI background (not black) and push it while
  // still dark, so even the pre-UI frame matches the home page.
  canvas.fillScreen(canvas.color565(0xE4, 0xE8, 0xEE));
  canvas.pushSprite(0, 0);
  lcd.waitDMA();
  Serial.printf("LCD %dx%d up, touch %s\n", lcd.width(), lcd.height(),
                lcd.touch() ? "configured" : "missing");
  lv_init();
  // LVGL tick source: without this lv_tick_get() stays 0 forever, so the
  // page fade-in animation never leaves LV_OPA_TRANSP (main area blank,
  // only the nav outside the page visible) and indev/refresh timers stall.
  // The PC sim had LV_TICK_CUSTOM, which masked this on-device.
  lv_tick_set_cb([]() -> uint32_t { return millis(); });
  // Partial rendering: LVGL redraws only dirty areas into a small
  // band buffer; flushCb rotates just the dirty rect into the canvas,
  // displayTick() pushes the full sprite once per change.
  // v34: band buffer (46 KB) moved from internal RAM to PSRAM to free
  // internal SRAM for WiFi/HTTP; falls back to internal RAM if the PSRAM
  // allocation fails.
  const size_t bandBytes = (size_t)W * 48 * sizeof(uint16_t);
  uint16_t *drawBuf = (uint16_t*)heap_caps_malloc(bandBytes, MALLOC_CAP_SPIRAM);
  if(!drawBuf) drawBuf = (uint16_t*)heap_caps_malloc(bandBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if(!drawBuf){ Serial.println("FATAL: LVGL band buffer alloc failed"); delay(1000); ESP.restart(); }
  frame = drawBuf;
  disp = lv_display_create(W, H);
  lv_display_set_flush_cb(disp, flushCb);
  lv_display_set_buffers(disp, frame, nullptr, (uint32_t)bandBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touchCb);
}

void displayBacklightOn(){
  // First UI frame already pushed by displayTick(); wait for its DMA
  // to land, only then light the panel (v25 boot-glitch fix).
  lcd.waitDMA();
  lcd.setBrightness(P.brightness);
}
