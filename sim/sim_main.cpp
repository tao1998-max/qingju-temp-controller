#include <lvgl.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdint>
#include "params.h"
#include "state.h"
#include "ui.h"
#include "display.h"
#include <Arduino.h>
EspClass ESP;
Params P; State S;
void paramsLoad(){} void paramsSave(){} void paramsSaveNow(){} void paramsFactoryReset(){}
void displayInit(){} void displaySetBrightness(uint8_t){}
void audioInit(){} void audioBoot(){} void audioClick(){} void audioConfirm(){} void audioAlarm(){} bool audioReady(){return true;}
static uint32_t tick_ms=0;
extern "C" uint32_t sim_millis(void){ return tick_ms; }
static uint16_t fb[480*320];
static void flush(lv_display_t*disp,const lv_area_t*area,uint8_t*px){
  uint16_t*src=(uint16_t*)px;
  for(int y=area->y1;y<=area->y2;y++)
    for(int x=area->x1;x<=area->x2;x++)
      fb[y*480+x]=*src++;
  lv_display_flush_ready(disp);
}
static lv_indev_t* indev;
static lv_point_t pt={0,0}; static lv_indev_state_t st=LV_INDEV_STATE_RELEASED;
static void read_cb(lv_indev_t*,lv_indev_data_t*data){ data->point=pt; data->state=st; }
static void pump(int ms=400){
  for(int t=0;t<ms;t+=10){ tick_ms+=10; lv_tick_inc(10); lv_timer_handler(); }
  lv_refr_now(NULL);
}
static void save(const char*path){
  FILE*f=fopen(path,"wb"); fprintf(f,"P6\n480 320\n255\n");
  for(int i=0;i<480*320;i++){ uint16_t c=fb[i];
    uint8_t r=((c>>11)&31)*255/31, g=((c>>5)&63)*255/63, b=(c&31)*255/31;
    fputc(r,f);fputc(g,f);fputc(b,f); }
  fclose(f); printf("saved %s\n",path);
}
static void click(int x,int y){
  pt={(lv_coord_t)x,(lv_coord_t)y}; st=LV_INDEV_STATE_PRESSED; pump(80);
  st=LV_INDEV_STATE_RELEASED; pump(300);
}
static void pressHold(int x,int y,const char*path){
  pt={(lv_coord_t)x,(lv_coord_t)y}; st=LV_INDEV_STATE_PRESSED; pump(250);
  save(path);
  st=LV_INDEV_STATE_RELEASED; pump(300);
}
static void drag(int x,int y1,int y2){
  pt={(lv_coord_t)x,(lv_coord_t)y1}; st=LV_INDEV_STATE_PRESSED; pump(60);
  int step=(y2>y1)?12:-12;
  for(int y=y1;(step>0)?(y<=y2):(y>=y2);y+=step){ pt.y=y; pump(30); }
  st=LV_INDEV_STATE_RELEASED; pump(500);
}
static void flick(int x,int y1,int y2){ // fast swipe: momentum + elastic overshoot
  pt={(lv_coord_t)x,(lv_coord_t)y1}; st=LV_INDEV_STATE_PRESSED; pump(30);
  int step=(y2>y1)?36:-36;
  for(int y=y1;(step>0)?(y<=y2):(y>=y2);y+=step){ pt.y=y; pump(16); }
  st=LV_INDEV_STATE_RELEASED; pump(1200);
}
int main(){
  // simulated data
  P.setpoint=200.0f; P.alarmHi=220.0f; P.alarmLo=-50.0f; P.devAlarm=15;
  P.kp=18; P.ki=0.35f; P.kd=30; P.cycleSec=4; P.controlMode=0;
  P.slaveId=1; P.acqId=2; P.ioId=3; P.brightness=204;
  S.pv=186.5f; S.pvRaw=186.5f; S.sensorOk=true; S.sensorFault=false;
  S.output=72; S.outOn=true; S.faultCode=0; S.acqOkCnt=12345; S.acqErrCnt=3; S.uptimeSec=3600;
  for(int i=0;i<240;i++){ float t=i/239.0f; S.history[i]=60+126.5f/(1+expf(-(t-0.45f)*8)); }
  S.histHead=0;
  lv_init();
  lv_display_t*disp=lv_display_create(480,320);
  static uint8_t buf[480*48*2]; // v16: PARTIAL band like device, catches shadow dirty-area clipping
  lv_display_set_buffers(disp,buf,NULL,sizeof(buf),LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp,flush);
  indev=lv_indev_create(); lv_indev_set_type(indev,LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev,read_cb);
  uiInit();
  for(int i=0;i<8;i++){ uiTick(); pump(300); } // PV smoothing settle
  save("/tmp/sim-home.ppm");
  // v19: setpoint card whole-area touch (header text / value / corner)
  click(330,72); pump(400); save("/tmp/sim-sp-touch-hdr.ppm"); click(60,298); pump(400);
  click(360,102); pump(400); save("/tmp/sim-sp-touch-val.ppm"); click(60,298); pump(400);
  click(455,60); pump(400); save("/tmp/sim-sp-touch-corner.ppm"); click(60,298); pump(400);
  uiTick(); pump(400);
  click(144,294); uiTick(); pump(400); save("/tmp/sim-curve.ppm");
  click(240,294); uiTick(); pump(400); save("/tmp/sim-param-top.ppm");
  { static uint16_t before[480*320]; memcpy(before,fb,sizeof fb);
    click(200,92); pump(500); save("/tmp/sim-keypad.ppm");
    click(60,298); pump(400); uiTick(); pump(400);
    save("/tmp/sim-param-after-keypad.ppm");
    int diff=0,firstRow=-1,lastRow=-1;
    for(int y=0;y<320;y++)for(int x=0;x<480;x++)if(fb[y*480+x]!=before[y*480+x]){diff++;if(firstRow<0)firstRow=y;lastRow=y;}
    printf("param keypad-cancel diff px=%d rows %d..%d\n",diff,firstRow,lastRow);
  }
  drag(240,230,90); uiTick(); pump(400); save("/tmp/sim-param-scroll.ppm");
  click(336,294); uiTick(); pump(400); save("/tmp/sim-alarm.ppm");
  click(432,294); uiTick(); pump(400); save("/tmp/sim-comm.ppm");
  drag(240,230,120); uiTick(); pump(400); save("/tmp/sim-comm-sound.ppm"); // v18 sound rows
  drag(240,230,90); uiTick(); pump(400); save("/tmp/sim-comm-about.ppm"); // v18 about rows
  drag(240,90,230); drag(240,90,230); drag(240,90,230); uiTick(); pump(400);
  save("/tmp/sim-comm-backtop.ppm"); // v20: scrolled down then back to top, group title must be whole
  flick(240,230,60); uiTick(); pump(400); // flick down-list, then flick back to top
  flick(240,70,250); uiTick(); pump(400);
  save("/tmp/sim-comm-flicktop.ppm"); // v20: after momentum/elastic return, title must be whole
  flick(240,70,250); uiTick(); pump(400);
  save("/tmp/sim-comm-flicktop2.ppm");
  // v22: small residual offset -- drag up only ~14px and release; the
  // top group band must snap whole (scroll end + uiTick watchdog),
  // not rest half-occluded as on hardware.
  drag(240,170,134); uiTick(); pump(600); uiTick(); pump(400);
  save("/tmp/sim-comm-smalloffset.ppm");
  // v18 pressed-state audit: hold nav / row / keypad key / start-stop
  pressHold(240,294,"/tmp/sim-press-nav.ppm");
  click(240,294); uiTick(); pump(300);
  pressHold(240,92,"/tmp/sim-press-row.ppm"); // opens keypad on release
  pump(400); pressHold(180,190,"/tmp/sim-press-key.ppm");
  click(60,298); pump(400);
  click(48,294); uiTick(); pump(400);
  pressHold(372,238,"/tmp/sim-press-start.ppm");
  click(432,294); uiTick(); pump(400);
  // engineering mode: tap version label 5x -> confirm -> section visible
  for(int i=0;i<5;i++) click(452,24);
  pump(400); save("/tmp/sim-eng-confirm.ppm");
  click(330,214); uiTick(); pump(400); save("/tmp/sim-eng.ppm");
  click(240,294); uiTick(); pump(400); save("/tmp/sim-param-eng.ppm");
  drag(240,230,90); drag(240,230,90); drag(240,230,90); uiTick(); pump(400); save("/tmp/sim-param-eng-bottom.ppm");
  click(120,70); uiTick(); pump(600); save("/tmp/sim-param-after-exit.ppm");
  click(432,294); uiTick(); pump(400); save("/tmp/sim-comm-after-exit.ppm");
  // v26 long-scroll soak: 24 alternating flicks/drags on comm list,
  // rest must be row-aligned (snap), top band never half-occluded
  click(432,294); uiTick(); pump(400);
  for(int i=0;i<12;i++){ flick(240,230,60); uiTick(); pump(300); flick(240,70,250); uiTick(); pump(300); }
  save("/tmp/sim-comm-longscroll.ppm");
  drag(240,200,150); uiTick(); pump(800); uiTick(); pump(400);
  save("/tmp/sim-comm-longscroll2.ppm");
  // v27 params-page soak: user-mode content (180px) fits the viewport,
  // so drags/flicks must NOT rest snapped with the top band occluded
  // (pre-fix sim rested showing only the last row over a blank void).
  click(240,294); uiTick(); pump(400);
  for(int i=0;i<12;i++){ flick(240,230,60); uiTick(); pump(300); flick(240,70,250); uiTick(); pump(300); }
  drag(240,230,90); uiTick(); pump(600); uiTick(); pump(400);
  save("/tmp/sim-param-longscroll.ppm");
  // v28: params user mode is STATIC (not a scroll container at all);
  // extra drags/flicks must leave top=0, band whole. Log lines
  // "list param show/watchdog" print contentH/viewportH/top.
  drag(240,230,60); flick(240,230,60); drag(240,60,230); uiTick(); pump(600); uiTick(); pump(400);
  save("/tmp/sim-param-static.ppm");
  // v27 eng-mode params: tall list, long scroll + flick back to top
  click(432,294); uiTick(); pump(400);
  for(int i=0;i<5;i++) click(452,24);
  pump(400); click(330,214); uiTick(); pump(400);
  click(240,294); uiTick(); pump(400);
  for(int i=0;i<8;i++){ flick(240,230,60); uiTick(); pump(300); }
  flick(240,70,250); flick(240,70,250); flick(240,70,250); uiTick(); pump(600); uiTick(); pump(400);
  save("/tmp/sim-param-eng-longscroll.ppm");
  click(432,294); uiTick(); pump(400);
  for(int i=0;i<5;i++) click(452,24); // already eng: no-op confirm guard
  pump(300);
  click(48,294); uiTick(); pump(400);
  S.faultCode=3; S.sensorFault=true; S.outOn=false; S.output=0;
  uiTick(); pump(400); save("/tmp/sim-fault.ppm"); // centred alarm modal
  click(240,220); uiTick(); pump(400); save("/tmp/sim-fault-ack.ppm"); // acked: title-bar pill
  click(144,294); uiTick(); pump(400); save("/tmp/sim-fault-curve.ppm");
  click(432,294); uiTick(); pump(400); save("/tmp/sim-fault-comm.ppm");
  return 0;
}
