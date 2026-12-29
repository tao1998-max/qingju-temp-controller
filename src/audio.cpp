#include "audio.h"
#include <Arduino.h>
#include "board.h"
#include "params.h"
#include "display.h" // displayBusy(): stagger click vs QSPI push
#include <esp_heap_caps.h>
#include <LGFX_ES3C35P.hpp> // lgfx::i2c: share touch bus (port1) safely
#include <driver/i2s_std.h>
#include <math.h>

// ES8311 codec @0x18 on the shared touch I2C bus (SDA38/SCL39), I2S to
// SC8002B/FM8002E amp, amp enable IO1 active LOW. Board facts verified
// against schematic/community bring-up of ES3C35P: ESP32 is I2S master,
// 16 kHz 16-bit stereo slots, MCLK = 256*fs on IO17, codec slave.
// Register sequence follows Espressif's esp-adf/esp_codec_dev ES8311
// driver coefficients for MCLK=256fs (incl. analog power writes
// 0x45/0x0B/0x0C/0x10/0x11). Codec config MUST go through lgfx::i2c
// port1 like touch/expander: Arduino Wire.begin(38,39) re-routes the
// pins to I2C0 and kills touch (v9 bug).
static constexpr uint8_t ES8311_ADDR = 0x18;
// v25: back to the v21 sample rate (16 kHz, the last version the
// user reported as sounding right). v24's 24 kHz official-alignment
// change is reverted along with amp-always-on / register volume.
static constexpr int SAMPLE_RATE = 16000;

static i2s_chan_handle_t txChan = nullptr;
static QueueHandle_t sndQueue = nullptr;
static bool ready = false;

enum SoundId : uint8_t { SND_BOOT, SND_CLICK, SND_CONFIRM, SND_ALARM };
// v19 pleasant tones: lower musical pitches (no shrill 2kHz+ beeps),
// sine + soft 2nd/3rd harmonics, raised-cosine attack and exponential
// piano-like decay. gain = per-note level, decay = exp falloff rate
// (higher = faster fade; alarm sustains more so it still alerts).
struct Note { uint16_t freq; uint16_t ms; float gain; float decay; float harm=1.0f; }; // harm: harmonic mix (click=0 pure sine, v27)
// freq 0 = silence gap. Pitches: C5=523 E5=659 G5=784 A5=880 B5=988 C6=1047 D6=1175 E6=1319
// v34 refined tone set (one C-major motif across all four sounds):
//   boot    C5-E5-G5-C6 rising arpeggio, soft chime tail (welcoming)
//   click   single pure C6 sine tick, 90 ms low gain (soft on the small speaker;
//           v27 rules kept: no harmonics, no crackle, short clean tail)
//   confirm G5 -> C6 rising chime (fourth up, light harmonics, "saved" feel)
//   alarm   B5 -> E6 ascending double beep, urgent but not shrill
static const Note PAT_BOOT[]    = {{523,150,0.48f,1.8f,1.4f},{659,150,0.50f,1.8f,1.4f},{784,160,0.54f,1.7f,1.5f},{1047,420,0.62f,1.4f,1.6f}};
static const Note PAT_CLICK[]   = {{1175,75,0.20f,2.4f,0.0f}}; // v27: pure sine -- harmonics read as impure/crackly on the small speaker
static const Note PAT_CONFIRM[] = {{784,100,0.52f,2.0f,1.0f},{1047,280,0.62f,1.6f,1.4f}};
static const Note PAT_ALARM[]   = {{988,180,0.82f,1.2f,1.4f},{0,65,0,0},{1319,200,0.82f,1.1f,1.4f}};

static bool esWrite(uint8_t reg, uint8_t val){
  const uint8_t buf[2] = {reg, val};
  return lgfx::i2c::transactionWrite(1, ES8311_ADDR, buf, 2, 400000).has_value();
}
static bool es8311Init(){
  // reset pulse, then clock/format/power-up for MCLK-pin slave, 256fs
  static const uint8_t SEQ[][2] = {
    {0x00,0x1F},                    // CSM reset
    {0x45,0x00},{0x01,0x30},{0x02,0x00},{0x03,0x10},{0x16,0x24},
    {0x04,0x10},{0x05,0x00},{0x0B,0x00},{0x0C,0x00},{0x10,0x1F},
    {0x11,0x7F},                    // analog power (esp_codec_dev)
    {0x00,0x80},                    // state machine on, slave mode
    {0x01,0x3F},                    // MCLK from pin, all clocks on
    {0x02,0x00},{0x05,0x00},{0x03,0x10},{0x04,0x10},
    {0x07,0x00},{0x08,0xFF},{0x06,0x03}, // LRCK div 0xFF, BCLK div 4
    {0x09,0x0C},                    // DAC in: I2S 16-bit
    {0x0A,0x0C},                    // ADC out: I2S 16-bit (mic unused)
    {0x17,0xBF},{0x0E,0x02},{0x12,0x00},{0x13,0x10},{0x14,0x1A},{0x0D,0x01}, // 0x13: output driver on (v24, was missing)
    {0x15,0x40},{0x37,0x08},{0x45,0x00},
    {0x32,0xBF},                    // DAC volume 0 dB; level set in PCM
    {0x31,0x00},                    // DAC unmuted
  };
  for(auto &kv : SEQ){
    if(!esWrite(kv[0], kv[1])) return false;
    // v24: esp_codec_dev waits 20 ms after CSM reset (0x00=0x1F)
    // before clock config; we wrote straight through.
    if(kv[0]==0x00 && kv[1]==0x1F) vTaskDelay(pdMS_TO_TICKS(20));
  }
  return true;
}

// v23 precomputed PCM: patterns are synthesised ONCE at init into
// internal RAM. Playback is then integer scale+copy only -- no
// sinf/expf during a tap. Why: yellow stripes on rapid clicking.
// The old path ran 3x sinf + expf per sample on core0 while the
// QSPI DMA was reading the 307 KB canvas from PSRAM and LVGL was
// rotating the pressed-state frame into it; synthesis code/data
// fetches thrash the flash cache on the shared MSPI bus that also
// serves PSRAM, starving the panel DMA mid-frame (byte-shifted
// rows = yellow stripes; amp toggling was already fixed in v22
// and stripes remained, and I2S itself is only 64 KB/s from an
// internal buffer, so synthesis contention is the remaining
// variable). Precompute + click/display stagger + QSPI 40 MHz
// (platformio.ini) remove all three contention sources.
struct Pcm { int8_t* data=nullptr; int frames=0; }; // v34: 8-bit storage (half the RAM), expanded to 16-bit on playback
static Pcm pcmBoot, pcmClick, pcmConfirm, pcmAlarm;
static bool ampOn=false; // audio task only
static volatile bool clickPlaying=false; // v27: drop clicks while one plays (no stacked disjoint clicks)

static Pcm renderPattern(const Note* notes, int n){
  Pcm p; for(int i=0;i<n;i++) p.frames += SAMPLE_RATE*notes[i].ms/1000;
  p.data=(int8_t*)heap_caps_malloc(p.frames*sizeof(int8_t),
                                   MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
  if(!p.data){ p.frames=0; return p; }
  int at=0;
  for(int i=0;i<n;i++){
    int total=SAMPLE_RATE*notes[i].ms/1000;
    float phase=0, step=2*(float)M_PI*notes[i].freq/SAMPLE_RATE;
    int attack=SAMPLE_RATE*20/1000, release=SAMPLE_RATE*30/1000; // v27: 20ms attack / 30ms release, tail fully to zero (no truncation tick)
    for(int pos=0;pos<total;pos++,at++){
      float env=expf(-notes[i].decay*(float)pos/(float)total);
      if(pos<attack){ float a=(float)pos/attack; env*=0.5f-0.5f*cosf((float)M_PI*a); }
      if(total-pos<release){ float a=(float)(total-pos)/release; env*=0.5f-0.5f*cosf((float)M_PI*a); }
      float wave=(sinf(phase)+notes[i].harm*(0.14f*sinf(2*phase)+0.03f*sinf(3*phase)))/(1.0f+notes[i].harm*0.17f); // v26 fewer harmonics, renormalised // normalised: alarm gain 0.85 x unnormalised 1.29 peaked 1.10 FS -> int16 wrap = crackle
      float v=wave*notes[i].gain*env;
      if(v>0.95f)v=0.95f; if(v<-0.95f)v=-0.95f; // hard headroom clamp
      p.data[at]=notes[i].freq ? (int8_t)lroundf(v*127.0f) : 0; // v34: 8-bit PCM, ~48 dB SNR (inaudible on the small speaker)
      phase+=step; if(phase>2*(float)M_PI) phase-=2*(float)M_PI;
    }
  }
  if(p.frames>1){ p.data[0]=0; p.data[p.frames-1]=0; } // v27: exact-zero endpoints, no splice tick
  return p;
}
// Write ALL bytes: the old code ignored `written` on timeout and
// advanced anyway, silently dropping chunks (= truncated sound).
static void writeAll(const int16_t* buf, int frames){
  const uint8_t* b=(const uint8_t*)buf;
  size_t left=frames*2*sizeof(int16_t);
  while(left){
    size_t written=0;
    esp_err_t e=i2s_channel_write(txChan,b,left,&written,pdMS_TO_TICKS(500));
    if(e!=ESP_OK || written==0){
      Serial.printf("audio: i2s write err %d, %u bytes dropped\n",
                    (int)e,(unsigned)left);
      return;
    }
    b+=written; left-=written;
  }
}
static void playPcm(const Pcm& p){
  if(!p.data || !p.frames) return;
  static int16_t buf[256*2]; // internal RAM stereo staging
  if(!ampOn){
    // v23: amp turn-on takes tens of ms; starting samples the same
    // instant ate most of a short click (first tap after idle
    // sounded cut). Enable, then 45 ms of silence pre-roll while
    // the amp settles, THEN the pattern -- always complete.
    digitalWrite(board::AMP_EN, LOW); ampOn=true;
    memset(buf,0,sizeof(buf));
    writeAll(buf,256); writeAll(buf,256); writeAll(buf,208); // 45 ms
  }
  // v25: volume back to the v21 path (DAC reg fixed 0 dB, PCM
  // scaled 0.5*vol^1.5). v24 register volume + near-full-scale PCM
  // made every DMA-loop fragment loud; v21 levels were known good.
  const float vol=P.volume/100.0f;
  const int32_t scale=(int32_t)(0.5f*powf(vol,1.5f)*32768.0f);
  for(int at=0;at<p.frames;){
    int chunk=min(p.frames-at,256);
    for(int f=0;f<chunk;f++){
      int32_t s=((int32_t)p.data[at+f])<<8; // v34: int8 -> int16 (x256), then volume scale
      int16_t v=(int16_t)((s*scale)>>15);
      buf[f*2]=v; buf[f*2+1]=v;
    }
    writeAll(buf,chunk);
    at+=chunk;
  }
  // Silence tail (v27 shortened, see below). v25 root cause of the
  // endless beeping: I2S DMA defaults
  // to auto_clear=false, so with no new data the ring REPLAYS its
  // last contents forever; the old 256-frame tail left most of
  // the ring holding pattern fragments. v21-v23 hid this by
  // switching the amp off; v24 kept the amp on and the loop
  // became a continuous di-di-di. auto_clear (audioInit) + this
  // full-ring flush + amp-off-after-1s (v22) fix it three ways.
  memset(buf,0,sizeof(buf));
  for(int i=0;i<2;i++) writeAll(buf,256); // v27: 512-frame tail; auto_clear_after_cb already zeroes idle DMA, the old 3072-frame (192ms) flush only inserted an audible gap between queued sounds
}

static void audioTask(void*){
  SoundId id;
  for(;;){
    if(xQueueReceive(sndQueue, &id, pdMS_TO_TICKS(5000)) != pdTRUE){ // v27: amp holds 5s idle (was 1s) -- page switches spaced >1s no longer pop the amp on/off each tap
      // amp off after idle (v27: 5 s). Safe now: auto_clear zeroes
      // the DMA ring, so holding the amp on cannot replay fragments
      // (that was the v24 di-di-di, fixed in v25).
      digitalWrite(board::AMP_EN, HIGH); ampOn=false;
      continue;
    }
    if(id==SND_CONFIRM){
      // r14: confirm chime also starts only after the display is
      // idle-stable (save/start-stop frame pushed first, sound
      // after), instead of starting on top of that push. It does
      // not block later pushes (380 ms chime must not freeze UI);
      // the first, largest frame is already on the panel by then.
      int stable=0;
      for(int t=0;t<200 && stable<3;t+=4){
        if(displayBusy()) stable=0; else stable++;
        vTaskDelay(pdMS_TO_TICKS(4));
      }
    }
    if(id==SND_CLICK){
      // v34 mutual exclusion with the display DMA: mark busy FIRST so
      // displayTick defers any new push, wait for an already-running
      // QSPI push to finish, then play. The old "wait 12 ms idle, max
      // 80 ms" stagger timed out during a page-switch redraw (~75 ms
      // + 15 ms push) and started the click on top of the push -- the
      // occasional yellow-stripe row glitches. displayTick resumes
      // pushing as soon as clickPlaying is cleared below.
      clickPlaying=true;
      for(int t=0;t<40 && displayDmaBusy();t+=2) vTaskDelay(pdMS_TO_TICKS(2));
    }
    switch(id){
      case SND_BOOT:    playPcm(pcmBoot);    break;
      case SND_CLICK:   playPcm(pcmClick); clickPlaying=false; break;
      case SND_CONFIRM: playPcm(pcmConfirm); break;
      case SND_ALARM:   playPcm(pcmAlarm);   break;
    }
  }
}

void audioInit(){
  pinMode(board::AMP_EN, OUTPUT);
  digitalWrite(board::AMP_EN, HIGH); // amp off until first sound
  i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  // v22: larger DMA ring (6x512 frames = 192 ms) -> fewer I2S
  // interrupts/wakeups competing with QSPI display DMA on rapid taps
  chanCfg.dma_desc_num = 6; chanCfg.dma_frame_num = 512;
  // v25: auto-clear TX DMA buffer -> I2S sends zeros when idle
  // instead of replaying the ring (the endless di-di-di bug).
  chanCfg.auto_clear_after_cb = true;
  if(i2s_new_channel(&chanCfg, &txChan, nullptr) != ESP_OK){
    Serial.println("audio: I2S channel alloc failed"); return;
  }
  i2s_std_config_t stdCfg = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
                  I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)board::I2S_MCLK,
      .bclk = (gpio_num_t)board::I2S_BCLK,
      .ws   = (gpio_num_t)board::I2S_LRCK,
      .dout = (gpio_num_t)board::I2S_DOUT,
      .din  = I2S_GPIO_UNUSED, // mic not used by controller firmware
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  stdCfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  if(i2s_channel_init_std_mode(txChan, &stdCfg) != ESP_OK ||
     i2s_channel_enable(txChan) != ESP_OK){
    Serial.println("audio: I2S init failed"); return;
  }
  // I2S clocks must be running before codec clock config latches
  if(!es8311Init()){
    Serial.println("audio: ES8311 @0x18 no ACK, sounds disabled");
    return;
  }
  // v34: derive note counts from the arrays (the boot pattern grew to 4 notes
  // in the tuned sound set; the old hard-coded 3 silently dropped the last note)
  pcmBoot=renderPattern(PAT_BOOT,sizeof(PAT_BOOT)/sizeof(PAT_BOOT[0]));
  pcmClick=renderPattern(PAT_CLICK,sizeof(PAT_CLICK)/sizeof(PAT_CLICK[0]));
  pcmConfirm=renderPattern(PAT_CONFIRM,sizeof(PAT_CONFIRM)/sizeof(PAT_CONFIRM[0]));
  pcmAlarm=renderPattern(PAT_ALARM,sizeof(PAT_ALARM)/sizeof(PAT_ALARM[0]));
  if(!pcmBoot.data||!pcmClick.data||!pcmConfirm.data||!pcmAlarm.data){
    Serial.println("audio: PCM precompute alloc failed, sounds disabled");
    return;
  }
  sndQueue = xQueueCreate(6, sizeof(SoundId));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, nullptr, 3, nullptr, 0); // v25: priority 3 as in v21 (v22/v23=1 starved, v24=4)
  ready = true;
  Serial.println("audio: ES8311 up, speaker ready");
}
bool audioReady(){ return ready; }
bool audioClickActive(){ return clickPlaying; } // v34
static void enqueue(SoundId id){
  if(!ready || !P.soundOn || P.volume == 0) return;
  // Clicks coalesce if one is already queued (rapid taps play each
  // queued click COMPLETE instead of stacking seconds of stale
  // clicks). v23 removed the v22 100 ms rate limit: it silently
  // ate taps, which the user heard as truncated/missing sound;
  // yellow-bar contention is now handled by precomputed PCM +
  // display stagger + QSPI 40 MHz, not by dropping clicks.
  if(id==SND_CLICK && (clickPlaying || uxQueueMessagesWaiting(sndQueue)>0)) return; // v27: also drop while playing
  if(xQueueSend(sndQueue, &id, 0) != pdTRUE && id!=SND_CLICK){
    xQueueReset(sndQueue); // confirm/alarm must not be lost behind clicks
    xQueueSend(sndQueue, &id, 0);
  }
}
void audioBoot(){ enqueue(SND_BOOT); }
void audioClick(){ enqueue(SND_CLICK); }
void audioConfirm(){ enqueue(SND_CONFIRM); }
void audioAlarm(){ if(P.alarmBeep) enqueue(SND_ALARM); }
