#include "display.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include "audio.h" // audioClickActive(): v34 click/DMA mutual exclusion
#include <Wire.h>
#include "board.h"
#include "params.h"
// v23: QSPI 40 MHz (library default 60, vendor 80 corrupts).
// r9: 20 MHz. Repo build (no WiFi) was clean at 40, but with WiFi
// running the MSPI bus (flash cache + PSRAM canvas) is contended
// and the QSPI DMA reading the 307 KB PSRAM canvas underruns:
// panel clock keeps running, rows byte-shift (r7 misalignment,
// r8 garble). waitDMA serialisation (r8) cannot fix an underrun
// DURING the transfer. 20 MHz = APB/4, push ~31 ms, only on
// change, with real DMA margin under WiFi load.
#define LCD_SPI_FREQ 40000000 // r15: back to 40 MHz (r14 was 32). r14's
 // chunked dirty-area push via internal-SRAM staging removed the
 // 307 KB PSRAM canvas DMA read, so retry 40 MHz for comparison;
 // if yellow stripes return, revert to 32 MHz.
#include <LGFX_ES3C35P.hpp>
#include <lvgl.h>

// Display path aligned with the ES3C35P library's official FingerPaint
// example: panel stays in native portrait (setRotation(0)), everything is
// drawn into a full-screen PSRAM sprite and pushSprite(0,0) once per frame.
// The ST77922 column-pair rule (even x / even width write windows) makes
// partial direct writes garble, and hardware rotation(1) remaps which axis
// the rule applies to -- so the 480x320 landscape UI is rotated in software
// into the 320x480 sprite instead of using MADCTL rotation.
// r11: LVGL memory pool allocator (LV_MEM_POOL_ALLOC in lv_conf.h).
// 384K pool lives in PSRAM; internal RAM fallback only if PSRAM fails.
extern "C" void *lvglPoolAlloc(unsigned int size){
  void *m = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!m) m = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  Serial.printf("lvgl pool: %u bytes at %p psram=%d\n", size, m,
                (int)esp_ptr_external_ram(m));
  return m;
}
static LGFX lcd;
// r14 chunked push: internal-SRAM staging sprite (max 320x60 portrait
// rows = 38.4 KB), reused per chunk via setBuffer. No full-screen
// PSRAM canvas and no 307 KB PSRAM DMA read any more (Espressif /
// xiaozhi ES3C35P guidance: LVGL buffer in internal SRAM, DMA direct,
// partial dirty-area transfer, small max transfer, x 4-aligned).
static LGFX_Sprite staging(&lcd);
static uint16_t *stageBuf = nullptr;
static int stageRows = 60; // portrait rows per chunk (official 20..60)
static lv_display_t *disp;
static uint16_t *frame = nullptr; // LVGL logical landscape framebuffer
static constexpr int W = 480, H = 320; // logical landscape

static bool frameDirty = false;
// r14 rounder: landscape dirty area -> portrait write window must
// start at x multiple of 4 with width multiple of 4 (ST77922
// column-pair rule, xiaozhi x-4-align). Portrait x = 319 - ly2 and
// portrait width = landscape height, so align landscape y1 down to
// a multiple of 4 and y2 up to 3 mod 4 BEFORE rendering; LVGL then
// renders the expanded rows and flush strips (height multiple of 4
// via get_max_row rounding) all land 4-aligned.
static void rounderCb(lv_event_t *e){
  lv_area_t *a = lv_event_get_invalidated_area(e);
  if(!a) return;
  a->y1 &= ~3;
  a->y2 |= 3;
  if(a->y1 < 0) a->y1 = 0;
  if(a->y2 > H - 1) a->y2 = H - 1;
}
static void flushCb(lv_display_t *d, const lv_area_t *area, uint8_t *px){
  // r14: rotate the dirty rect into the internal-SRAM staging sprite
  // in chunks of <=60 portrait rows and push each chunk immediately
  // (partial dirty-area transfer, sprite path -- NOT the v10 raw
  // setAddrWindow+writePixels that garbled; library docs confirm
  // even-x/even-width sprite pushes, rounder gives 4-aligned).
  // waitDMA before rewriting staging: DMA must not read a buffer
  // being refilled. Synchronous per chunk = queue depth 1, small
  // max transfer, no PSRAM canvas DMA underrun.
  lcd.waitDMA();
  const uint16_t *src = (const uint16_t*)px;
  const int aw = area->x2 - area->x1 + 1;      // landscape width = portrait height
  const int pw = area->y2 - area->y1 + 1;      // landscape height = portrait width
  const int portX = (H - 1) - area->y2;        // 4-aligned by rounder
  static bool warnedAlign = false;
  if((portX & 3) || (pw & 3)){
    if(!warnedAlign){ warnedAlign = true;
      Serial.printf("display: WARN flush not 4-aligned portX=%d pw=%d y=%d..%d\n",
                    portX, pw, (int)area->y1, (int)area->y2); }
  }
  for(int cx1 = area->x1; cx1 <= area->x2; cx1 += stageRows){
    const int ch = min(stageRows, (int)area->x2 - cx1 + 1);
    staging.setBuffer(stageBuf, pw, ch, 16);
    for(int row = 0; row < ch; row++){
      const int lx = cx1 + row;
      uint16_t *dst = stageBuf + row * pw;
      for(int col = 0; col < pw; col++){
        const int ly = area->y2 - col;
        dst[col] = __builtin_bswap16(src[(ly - area->y1) * aw + (lx - area->x1)]);
      }
    }
    staging.pushSprite(&lcd, portX, cx1);
    lcd.waitDMA(); // staging reuse + render/DMA stagger
  }
  frameDirty = false;
  lv_display_flush_ready(d);
}
void displayTick(){
  // r14: flushCb pushes dirty chunks immediately; nothing deferred.
  // Kept for call-site compatibility (setup first-frame loop).
}
bool displayRenderBlockedByClick(){
  // r14 strict click/display stagger froze rendering for the whole
  // 75 ms click (+45 ms amp pre-roll on first tap) -- every tap-opened
  // popup felt slow. r16: cap the freeze at 30 ms. The QSPI DMA now
  // reads the internal-SRAM staging buffer (r14), not the PSRAM
  // canvas, so render/audio overlap no longer starves it the way
  // r12's PSRAM-canvas push did; if yellow stripes return on
  // hardware, raise this back toward the full click length.
  static uint32_t since = 0;
  if(!audioClickActive()){ since = 0; return false; }
  if(!since) since = millis();
  return millis() - since < 30;
}
bool displayBusy(){ return frameDirty || lcd.dmaBusy(); } // frameDirty kept for setup loop
bool displayDmaBusy(){ return lcd.dmaBusy(); }
void displayWaitDmaIdle(){
  // r14: main loop calls this before lv_timer_handler() so LVGL
  // rendering (object/style access in the PSRAM pool, r11) never
  // overlaps the QSPI DMA reading the PSRAM canvas. flushCb already
  // waited before canvas WRITES, but the render phase before it
  // still contended for MSPI/PSRAM during the transfer -- DMA
  // underrun rows on page switches. Cost: touch/render pacing waits
  // out one push (~19 ms at 32 MHz), i.e. a natural frame cap.
  if(lcd.dmaBusy()) lcd.waitDMA();
}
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
    data->point.x = constrain((int)ty, 0, W - 1); // raw coords can overshoot at the edges
    data->point.y = constrain((H - 1) - (int)tx, 0, H - 1);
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
  // r14: internal-SRAM staging sprite buffer, 320x60 portrait rows
  // max (38.4 KB). Fall back to 20 rows internal, then PSRAM staging
  // (still chunked) only if internal SRAM is exhausted by WiFi.
  staging.setColorDepth(16);
  stageBuf = (uint16_t*)heap_caps_malloc((size_t)320 * 60 * sizeof(uint16_t),
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if(!stageBuf){
    stageRows = 20;
    stageBuf = (uint16_t*)heap_caps_malloc((size_t)320 * 20 * sizeof(uint16_t),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if(!stageBuf){
    stageRows = 60;
    stageBuf = (uint16_t*)heap_caps_malloc((size_t)320 * 60 * sizeof(uint16_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if(!stageBuf){ Serial.println("FATAL: staging buffer alloc failed"); delay(1000); ESP.restart(); }
  Serial.printf("display: staging=%p internal=%d rows=%d\n", stageBuf,
                (int)esp_ptr_internal(stageBuf), stageRows);
  // Clear panel to UI background while still dark (even-aligned
  // full fill is library-safe), so pre-UI frame matches home page.
  lcd.fillScreen(lcd.color565(0xE4, 0xE8, 0xEE));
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
  // r12 fluency: band buffer back in INTERNAL RAM. LVGL renders into
  // it and flushCb rotates out of it every frame; in PSRAM both paths
  // paid MSPI latency on top of the PSRAM canvas + DMA read (triple
  // PSRAM traffic per frame). This was unsafe in r10 only because the
  // old 144K static LVGL pool also ate internal RAM and starved WiFi;
  // since r11 the pool lives in PSRAM, so internal RAM has room.
  // Guard: only take internal RAM if >200K stays free for WiFi/HTTP/
  // audio, else fall back to PSRAM (still correct, just slower).
  uint16_t *drawBuf = nullptr;
  if(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) > bandBytes + 200*1024)
    drawBuf = (uint16_t*)heap_caps_malloc(bandBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if(!drawBuf) drawBuf = (uint16_t*)heap_caps_malloc(bandBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  Serial.printf("display: band=%p internal=%d heap=%u psram=%u\n", drawBuf,
    (int)esp_ptr_internal(drawBuf), (unsigned)esp_get_free_heap_size(),
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  if(!drawBuf){ Serial.println("FATAL: LVGL band buffer alloc failed"); delay(1000); ESP.restart(); }
  frame = drawBuf;
  disp = lv_display_create(W, H);
  lv_display_set_flush_cb(disp, flushCb);
  lv_display_add_event_cb(disp, rounderCb, LV_EVENT_INVALIDATE_AREA, nullptr); // r14 x-4-align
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
