#include "ui.h"
#include "params.h"
#include "state.h"
#include "display.h"
#include "audio.h"
#include "net.h"
#include "program.h"
#include "version.h"
#include <lvgl.h>

// 横版中文 UI 480x320, LVGL 9.x flex/grid 布局 (无绝对坐标硬编码)
//  主页: column flex [标题行][主区 row flex: 左大温度卡 flex-grow | 右列状态卡][底部导航]
//  曲线: column flex, 图表 lv_pct(100)+flex-grow
//  参数/设置: column flex 滚动列表 (v31 官方示例容器, 勿改结构)
//  报警: column flex + 卡片
// v32 设计语言 (五页+键盘+弹窗统一, 全部走下面令牌, 禁止散落字面量):
//  M新拟态浅灰底 BG, 卡片 CARD 白描边+柔影, 主色 PRIMARY 蓝,
//  ORANGE=设定/加热, GREEN=正常, RED=报警, TXT 正文, DIM 次要
//  圆角: 卡片/弹窗/图表/输入框 R_CARD, 按键 R_BTN, 胶囊=高/2
//  字号: 页标题/弹窗标题 20, 正文/行/按钮 16, 次要/分组/轴刻度 14,
//        大数值 montserrat 48/28, 键盘数字 20
//  边距: 页 PAGE_PAD, 页内行距 PAGE_GAP, 标题栏 HDR_H,
//        卡内 CARD_PAD, 弹窗 DIALOG_PAD, 列表行内 ROW_PAD
LV_FONT_DECLARE(font_cn_14);
LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_20);
// v34: tabular-digit number fonts (montserrat 28/48 copies with equal digit
// advances + centered glyphs, kerning disabled) -- PV/SP/OUT digits keep a
// constant width so they and the trailing unit never jitter.
LV_FONT_DECLARE(font_num_28);
LV_FONT_DECLARE(font_num_48);
static const lv_color_t BG=LV_COLOR_MAKE(0xE4,0xE8,0xEE);
static const lv_color_t CARD=LV_COLOR_MAKE(0xE8,0xEC,0xF2);
static const lv_color_t SUNKEN=LV_COLOR_MAKE(0xD9,0xDF,0xE8); // 输入框/分组色带
static const lv_color_t LINE=LV_COLOR_MAKE(0xC9,0xD2,0xDD);
static const lv_color_t PRIMARY=LV_COLOR_MAKE(0x3B,0x82,0xF6);
static const lv_color_t PRIMARY_DARK=LV_COLOR_MAKE(0x25,0x63,0xEB);
static const lv_color_t ORANGE=LV_COLOR_MAKE(0xF9,0x73,0x16);
static const lv_color_t GREEN=LV_COLOR_MAKE(0x16,0xA3,0x4A);
static const lv_color_t RED=LV_COLOR_MAKE(0xDC,0x26,0x26);
static const lv_color_t RED_DARK=LV_COLOR_MAKE(0xB9,0x1C,0x1C);
static const lv_color_t RED_BG=LV_COLOR_MAKE(0xFE,0xE2,0xE2);
static const lv_color_t RED_EDGE=LV_COLOR_MAKE(0xF8,0x71,0x71);
static const lv_color_t TXT=LV_COLOR_MAKE(0x2E,0x3A,0x47);
static const lv_color_t DIM=LV_COLOR_MAKE(0x7A,0x87,0x94);
static const lv_color_t WHITE=LV_COLOR_MAKE(0xFF,0xFF,0xFF);
static const lv_color_t SHADOW=LV_COLOR_MAKE(0xB4,0xBC,0xC8);
static const lv_color_t PRESSED=LV_COLOR_MAKE(0xC3,0xCB,0xD8); // 按键按下底
static const lv_color_t ROW_PRESSED=LV_COLOR_MAKE(0xD6,0xDC,0xE6); // 列表行按下/导航未选底
static const lv_color_t SCRIM=LV_COLOR_MAKE(0x1E,0x29,0x3B); // 弹窗遮罩 (40% 不透明)
// v29 unified margin system (all five pages + dialogs + keypad):
//   page pad 14, page row gap 6, header height 26 on every page
//   list row/band inner pad 16, dialog pad 16, keypad pad 14
//   nav side pad 14 (buttons align with page content edges)
// Shadow audit vs these margins: card reach 8 (6+2) < 14 page pad,
// top reach 4 < 6 header gap, button reach 7 < 8 keypad gap,
// nav button reach 5 < 6 nav vertical pad -- nothing clips.
static constexpr int PAGE_PAD=14, PAGE_GAP=6, HDR_H=26;
static constexpr int CARD_PAD=14, DIALOG_PAD=16, ROW_PAD=16;
static constexpr int R_CARD=20, R_BTN=14; // capsule radius = height/2
// v34 motion tokens (one time scale for every animation, cf. lvgl_fx):
//   T_FAST   120 ms  exits, tap feedback
//   T_NORMAL 200 ms  highlight changes, dialog enter, bars
//   T_SLOW   320 ms  nav indicator slide
static constexpr uint32_t T_FAST=90, T_NORMAL=150, T_SLOW=220; // r12: snappier (was 120/200/320); every anim frame is a full-canvas push

static lv_obj_t *pages[6],*navBtns[5];
static const int NAV_PAGES[5]={0,1,3,4,5}; // r4: five-page nav; 程序页(2) only via the home entry
static lv_obj_t *lblPv,*lblSp,*lblDelta,*barProg,*lblOut,*barOut,*lblHeat,*lblStatus,*faultBanner,*lblFault;
static lv_obj_t *heatDot=nullptr; // v34 heater-element status dot on the PV card header
static lv_obj_t *lblHomeTimer=nullptr; // v34 stop-timer remaining on the home header
static lv_obj_t *lblHomeProg=nullptr; // r4 program entry on the home header (switch on only)
static lv_obj_t *chart; static lv_chart_series_t *serPv,*serSp;
static lv_obj_t *lblYAxis[5]={nullptr};
static lv_obj_t *lblChartTitle=nullptr,*lblXAxis[5]={nullptr};
static lv_obj_t *legSwSp=nullptr,*legLblSp=nullptr; static bool legSwSpDash=false;
// program-profile overlay on the curve page: while 程序段开关 is on and the
// running/selected recipe has timed segments the curve page becomes a
// program-timeline view - dashed orange = programmed SP profile, solid blue
// = PV history mapped onto that timeline (program.cpp engine).
static bool chartProgOverlay=false;
static float chartProfT[PROG_SEGS+2],chartProfV[PROG_SEGS+2];
static int chartProfN=0;
static float chartProfTotal=0;
static float chartSampT[240]; static int32_t chartSampV[240]; // scratch: valid run samples oldest->newest
static int32_t gChartMn=0,gChartMx=120;
// finger drag on the normal 20-min chart pans back through the 2 h history
// ring (chartPan=true: fixed window right edge = ring index chartPanEdge);
// tap returns to live ("now"). Disabled in the program-curve view.
static bool chartPan=false;
static int32_t chartPanEdge=0;
static void chartUiTick(); // chart refresh block of uiTick (defined below, also called from touch drag)
// ring index of chart point i (i=0 oldest/left .. 119 newest/right) for the
// window whose newest sample is 'edge'
static inline int chartRingIdx(int32_t edge,int i){
  int idx=(int)(edge-238+i*2+State::HIST_N)%State::HIST_N;
  return idx<0?idx+State::HIST_N:idx;
}
static lv_obj_t *paramSc=nullptr,*commSc=nullptr;
static lv_obj_t *lblAlarmDetail;
static lv_obj_t *alarmModal=nullptr,*lblAlarmModalTitle=nullptr,*lblAlarmModalBody=nullptr;
static lv_obj_t* alarmBox=nullptr; // v34: dialog box for in/out animation
static lv_obj_t *otaModal=nullptr,*otaBox=nullptr,*lblOtaTitle=nullptr,*lblOtaPct=nullptr,*lblOtaInfo=nullptr,*lblOtaHint=nullptr,*barOta=nullptr; // OTA progress dialog
static char curFaultMsg[96]="", ackedFaultMsg[96]="";
// r13: ack suppression by fault SET, not by title string. The modal
// title shows only the highest-priority fault, so keying the ack on
// the title meant a priority flip (采集离线<->IO离线 with both
// modules unplugged) looked like a brand-new fault and re-popped
// after every 确认. Now: ack remembers which faults were present;
// only a fault bit that was NOT in the acked set re-pops/beeps.
// Bits: 1=sensor/acquisition, 2=IO, 4=alarmHi, 8=alarmLo.
static uint8_t curFaultMask=0, ackedFaultMask=0;
static bool alarmModalShown=false;
static lv_obj_t *engConfirm=nullptr,*lblCommTitle=nullptr;
static lv_obj_t* engBox=nullptr; // v34: dialog box for in/out animation
static lv_obj_t *engChildren[64]; static int nEngChildren=0; // v26 flattened eng rows (snap points)
static bool engMode=false; static uint32_t engEnterTick=0;
static void applyListScrollMode(lv_obj_t*sc); // v28: defined below
static void logListState(const char*why,lv_obj_t*sc);
static int32_t listVisibleContentH(lv_obj_t*sc);
static int curPage=0; static bool chartForce=false;
static float pvShown=NAN;
int32_t* g_scaleTmp=nullptr;
uint8_t g_autoTuneTmp=0,g_overCutTmp=1,g_alarmCoilTmp=0,g_formatTmp=0,g_coolingTmp=0;
uint8_t g_timerEnTmp=0; // v34 timer mode switch tmp (关/开)
uint8_t* g_ioFuncTmpPtr=nullptr; // r5 ioFunc choice tmp (0=FC5 1=FC6 2=FC15)
uint8_t g_progEnTmp=0; // r4 program master switch tmp (关/开)
uint8_t g_wifiEnTmp=1; // r17 WiFi master switch tmp (关/开), default on
uint8_t g_soundTmp=1,g_alarmBeepTmp=1; // v18 bool params via stepper map
int32_t g_slaveBaudTmp=0,g_acqBaudTmp=0,g_brightTmp=80;
static lv_obj_t *lblAlarmState=nullptr;
static lv_obj_t *lblWifiState=nullptr,*lblWifiIp=nullptr,*lblWifiAp=nullptr,*lblWifiProv=nullptr; // v1.34 WiFi rows; r17 provisioning action label
char* g_alarmHist=nullptr;

static lv_obj_t* colFlex(lv_obj_t*p,int pad,int gap){
  lv_obj_set_flex_flow(p,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(p,pad,0); lv_obj_set_style_pad_row(p,gap,0);
  return p;
}
// v33: shared card visual (bg/radius/border/shadow) for home cards and
// the param/settings list containers, so both read as the same surface.
// Visual only: callers keep their own pad/scrollable/structure.
static void cardVisual(lv_obj_t*c){
  lv_obj_set_style_bg_color(c,CARD,0);
  lv_obj_set_style_radius(c,R_CARD,0);
  lv_obj_set_style_border_color(c,WHITE,0);
  lv_obj_set_style_border_width(c,1,0);
  // neumorphic raised: dark shadow bottom-right (LVGL single shadow) +
  // white border simulates top-left highlight; pressed state inverts offset
  lv_obj_set_style_shadow_color(c,SHADOW,0);
  // v16: shadow 6/2, reach = width+offset = 8px right/bottom, 4px
  // left/top. v12's 8/3 (reach 11) fit the 16px page padding but NOT
  // the home right column's 10px card gap: the next card (drawn later)
  // covered the shadow tail, so it still looked clipped on hardware.
  // 8px reach now fits every gap/padding with >=4px clear (see audit
  // in buildHome). Smaller blur is also cheaper to redraw.
  lv_obj_set_style_shadow_width(c,4,0); // r12: blur 6->4, shadow redraw is the priciest software-draw op
  lv_obj_set_style_shadow_opa(c,LV_OPA_70,0);
  lv_obj_set_style_shadow_ofs_x(c,2,0);
  lv_obj_set_style_shadow_ofs_y(c,2,0);
}
static lv_obj_t* card(lv_obj_t*parent){
  lv_obj_t*c=lv_obj_create(parent);
  cardVisual(c);
  lv_obj_set_style_pad_all(c,CARD_PAD,0);
  lv_obj_clear_flag(c,LV_OBJ_FLAG_SCROLLABLE);
  return c;
}
// v14: dialog/keypad button edge fix. The cancel button used the same
// CARD fill as the dialog and had no border, so only the LVGL default
// theme shadow showed -- and the button row (exactly button height,
// default overflow hidden) clipped that shadow to a crescent at the
// bottom edge. Every raised button now gets an explicit border (so the
// edge reads even on a same-colour dialog), a small explicit shadow
// (width 6 + offset 2 = 8px reach, fits the 16px dialog padding and
// the 8px keypad gap), and callers set OVERFLOW_VISIBLE on the row /
// box ancestors so the shadow is never cut by a parent.
static void raisedBtn(lv_obj_t*b,lv_color_t bg,lv_color_t pressedBg,lv_color_t border){
  lv_obj_set_style_bg_color(b,bg,0);
  lv_obj_set_style_bg_color(b,pressedBg,LV_STATE_PRESSED);
  lv_obj_set_style_radius(b,R_BTN,0);
  lv_obj_set_style_border_color(b,border,0);
  lv_obj_set_style_border_width(b,1,0);
  lv_obj_set_style_shadow_color(b,SHADOW,0);
  lv_obj_set_style_shadow_width(b,3,0); // r12: blur 5->3 (reach 5 < 8px keypad gap)
  lv_obj_set_style_shadow_opa(b,LV_OPA_70,0);
  lv_obj_set_style_shadow_ofs_x(b,2,0);
  lv_obj_set_style_shadow_ofs_y(b,2,0);
  lv_obj_set_style_shadow_ofs_x(b,0,LV_STATE_PRESSED);
  lv_obj_set_style_shadow_ofs_y(b,0,LV_STATE_PRESSED);
  // v18 pressed-state clipping: LVGL default theme GROWs buttons by
  // +3px transform on every side while pressed; with the 5px shadow
  // that exceeds nav pad (6) / keypad half-gap (4) and the pressed
  // edge+shadow get cut by neighbours/parents. No grow, and the
  // sunken pressed shadow shrinks to width 2 (reach 2) so it fits
  // every gap. Applies to nav/keypad/dialog/alarm/start-stop alike.
  lv_obj_set_style_transform_width(b,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(b,0,LV_STATE_PRESSED);
  lv_obj_set_style_shadow_width(b,2,LV_STATE_PRESSED);
  lv_obj_set_style_pad_all(b,0,0);
}
static lv_obj_t* label(lv_obj_t*parent,const char*t,const lv_font_t*f,lv_color_t col){
  lv_obj_t*l=lv_label_create(parent);
  lv_label_set_text(l,t); lv_obj_set_style_text_font(l,f,0);
  lv_obj_set_style_text_color(l,col,0);
  return l;
}

// v34 compact-container in/out animation: slide a dialog box 18 px up into
// place on open / down on close (ease-out / ease-in). Only the box region is
// invalidated per frame (cheap; no full-page redraw). Used by the alarm modal,
// engineering-mode confirm and the option picker dialog.
static void animSlideY(void*var,int32_t v){ lv_obj_set_style_translate_y((lv_obj_t*)var,v,0); }
static void animIn(lv_obj_t*box){
  // r16: 150ms slide + full-screen scrim alpha blend per frame made
  // every popup feel slow; 70ms / 8px keeps the motion, halves latency
  lv_anim_del(box,animSlideY);
  lv_obj_set_style_translate_y(box,8,0);
  lv_anim_t a; lv_anim_init(&a);
  lv_anim_set_var(&a,box); lv_anim_set_exec_cb(&a,animSlideY);
  lv_anim_set_values(&a,8,0); lv_anim_set_duration(&a,70);
  lv_anim_set_path_cb(&a,lv_anim_path_overshoot); // v34 subtle pop-in bounce
  lv_anim_start(&a);
}
static void animOutHide(lv_obj_t*box){ // on completion hides box's full-screen parent
  lv_anim_del(box,animSlideY);
  lv_anim_t a; lv_anim_init(&a);
  lv_anim_set_var(&a,box); lv_anim_set_exec_cb(&a,animSlideY);
  lv_anim_set_values(&a,0,8); lv_anim_set_duration(&a,60);
  lv_anim_set_path_cb(&a,lv_anim_path_ease_in);
  lv_anim_set_completed_cb(&a,[](lv_anim_t*an){
    lv_obj_t*box=(lv_obj_t*)an->var;
    lv_obj_set_style_translate_y(box,0,0);
    lv_obj_t*par=lv_obj_get_parent(box);
    if(par) lv_obj_add_flag(par,LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(lv_screen_active());
  });
  lv_anim_start(&a);
}
// v14: fault warning pill resident in every page title bar (right side),
// so an offline module is visible on any page even after the alarm
// modal is acknowledged; hidden automatically when the fault clears.
static lv_obj_t *warnPills[6]={nullptr}; static lv_obj_t *warnLbls[6]={nullptr};
static lv_obj_t* makeWarnPill(lv_obj_t*hdr,int idx){
  lv_obj_set_style_pad_column(hdr,8,0);
  lv_obj_t*spacer=lv_obj_create(hdr); // pushes pill to the right side
  lv_obj_set_size(spacer,1,1); lv_obj_set_flex_grow(spacer,1);
  lv_obj_set_style_bg_opa(spacer,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_width(spacer,0,0);
  lv_obj_set_style_pad_all(spacer,0,0);
  lv_obj_clear_flag(spacer,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*pill=lv_obj_create(hdr);
  lv_obj_set_size(pill,LV_SIZE_CONTENT,26);
  lv_obj_set_style_bg_color(pill,RED_BG,0);
  lv_obj_set_style_radius(pill,13,0);
  lv_obj_set_style_border_color(pill,RED,0);
  lv_obj_set_style_border_width(pill,1,0);
  lv_obj_set_style_pad_left(pill,10,0); lv_obj_set_style_pad_right(pill,10,0);
  lv_obj_set_style_pad_top(pill,3,0); lv_obj_set_style_pad_bottom(pill,3,0);
  lv_obj_clear_flag(pill,LV_OBJ_FLAG_SCROLLABLE);
  warnLbls[idx]=label(pill,"",&font_cn_14,RED);
  lv_obj_add_flag(pill,LV_OBJ_FLAG_HIDDEN);
  warnPills[idx]=pill;
  return pill;
}
static lv_obj_t* pageHeader(lv_obj_t*pg,const char*title,lv_obj_t**titleOut){
  lv_obj_t*hdr=lv_obj_create(pg);
  // v29: identical to the comm-page header (26px, no OVERFLOW_VISIBLE).
  // Params used pageHeader (28px + overflow visible) while comm built
  // its own 26px header -- the two list pages must share one container
  // structure so a top-edge redraw bug cannot exist on one page only.
  lv_obj_set_width(hdr,lv_pct(100)); lv_obj_set_height(hdr,HDR_H);
  lv_obj_set_flex_flow(hdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(hdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(hdr,0,0);
  lv_obj_set_style_pad_all(hdr,0,0); lv_obj_clear_flag(hdr,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*t=label(hdr,title,&font_cn_20,TXT); // v32: page title 20 everywhere
  if(titleOut) *titleOut=t;
  return hdr;
}
static void showPage(int i){
  curPage=i; if(i==1) chartForce=true;
  for(int k=0;k<6;k++){
    // v12: no fade-in. Animating container opacity makes LVGL render the
    // whole page into a layer every frame -- the single most expensive
    // thing on this panel. Instant switch feels faster and is faster.
    if(k==i) lv_obj_clear_flag(pages[k],LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(pages[k],LV_OBJ_FLAG_HIDDEN);
  }
  for(int k=0;k<5;k++){
    // v34: touch only the buttons whose color changes; their bg/text color
    // has a T_NORMAL ease transition (set in uiInit) so the highlight glides.
    lv_color_t bgW=NAV_PAGES[k]==i?PRIMARY:ROW_PRESSED;
    if(!lv_color_eq(lv_obj_get_style_bg_color(navBtns[k],LV_PART_MAIN),bgW)) lv_obj_set_style_bg_color(navBtns[k],bgW,0);
    lv_obj_t*nl=lv_obj_get_child(navBtns[k],0);
    lv_color_t txW=NAV_PAGES[k]==i?WHITE:DIM;
    if(!lv_color_eq(lv_obj_get_style_text_color(nl,LV_PART_MAIN),txW)) lv_obj_set_style_text_color(nl,txW,0);
  }
  // v28: entering params/comm re-applies the scroll mode (params in
  // end-user mode is STATIC -- forced to top, not scrollable) and
  // logs content/viewport/offset so hardware reports are diagnosable.
  if(i==3&&paramSc){ applyListScrollMode(paramSc); logListState("show",paramSc); }
  if(i==5&&commSc){ applyListScrollMode(commSc); logListState("show",commSc); }
}
struct Stepper{ float*fp; int32_t*ip; uint16_t*up; uint8_t*bp; float step,lo,hi; lv_obj_t*lbl; const char*fmt; float lastShown=1e30f; const char* const*map=nullptr;
  // v34 dynamic limits: before editing, lo/hi are refreshed from *loRef+loOfs / *hiRef+hiOfs
  float*loRef=nullptr,*hiRef=nullptr; float loOfs=0,hiOfs=0; };
static constexpr int MAX_STEPPERS=64;
static Stepper steppers[MAX_STEPPERS]; static int nSteppers=0; // r5: one capacity constant (namePool used %64 against 48 slots)
static void stepperRefresh(Stepper*s){
  float v=s->fp?*s->fp:s->ip?(float)*s->ip:s->up?(float)*s->up:(float)*s->bp;
  if(v==s->lastShown) return; // uiTick refreshes all rows at 4 Hz; skip no-ops
  s->lastShown=v;
  if(s->map){ int idx=constrain((int)lroundf(v),(int)s->lo,(int)s->hi); lv_label_set_text(s->lbl,s->map[idx]); return; } // v21: clamp, garbage value must not read past map
  char buf[32];
  snprintf(buf,sizeof buf,s->fmt,v); lv_label_set_text(s->lbl,buf);
}
static void setTextIfChanged(lv_obj_t*l,const char*t){
  const char*cur=lv_label_get_text(l);
  if(!cur||strcmp(cur,t)) lv_label_set_text(l,t);
}
// setTextColor if changed: lv_obj_set_style_text_color unconditionally
// invalidates the object, which at 4 Hz caused a needless redraw + full
// frame push every tick on the home/alarm pages.
static void setTextColorIfChanged(lv_obj_t*l,lv_color_t col){
  if(!lv_color_eq(lv_obj_get_style_text_color(l,LV_PART_MAIN),col))
    lv_obj_set_style_text_color(l,col,0);
}
static void stepperBtn(lv_event_t*e){
  Stepper*s=(Stepper*)lv_event_get_user_data(e);
  float d=(intptr_t)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e))?s->step:-s->step;
  if(s->fp)*s->fp=constrain(*s->fp+d,s->lo,s->hi);
  else if(s->ip)*s->ip=constrain(*s->ip+(int32_t)d,(int32_t)s->lo,(int32_t)s->hi);
  else if(s->up)*s->up=constrain(*s->up+(int32_t)d,(int32_t)s->lo,(int32_t)s->hi);
  else *s->bp=(uint8_t)constrain(*s->bp+(int32_t)d,(int32_t)s->lo,(int32_t)s->hi);
  stepperRefresh(s); paramsSave();
}

static void openChoice(Stepper*sp,const char*title); // v34 option picker
static void (*g_editConfirmHook)()=nullptr; // program seg editor save hook
static void closeChoice();
static lv_obj_t* editOverlay=nullptr; static Stepper* editTarget=nullptr;
static lv_obj_t* editDotBtn=nullptr; static lv_obj_t* editMinusBtn=nullptr; // r16 reused keypad
static lv_obj_t* editValLbl=nullptr; static lv_obj_t* editHintLbl=nullptr;
static char editBuf[24]=""; static bool editFresh=false;
static float stepperVal(Stepper*sp){return sp->fp?*sp->fp:sp->ip?(float)*sp->ip:sp->up?(float)*sp->up:(float)*sp->bp;}
static int decimalsOf(const char*fmt){const char*d=strchr(fmt,'.');return d?atoi(d+1):0;}
static void keyCb(lv_event_t*e){
  audioClick();
  const char*k=(const char*)lv_event_get_user_data(e);
  // r5: fresh prefilled value + first key '-'/'.' must start a new
  // number ("-"/"0."), not append to the old value (60 -> 605).
  if(editFresh && !strcmp(k,"-")){ strcpy(editBuf,"-"); editFresh=false;
    lv_label_set_text(editValLbl,editBuf); return; }
  if(editFresh && !strcmp(k,".") && decimalsOf(editTarget->fmt)>0){
    strcpy(editBuf,"0."); editFresh=false;
    lv_label_set_text(editValLbl,editBuf); return; }
  if(editFresh && !(k[0]>='0'&&k[0]<='9')) editFresh=false;
  size_t n=strlen(editBuf);
  if(!strcmp(k,"C")){ editBuf[0]=0; }
  else if(!strcmp(k,"-")){ if(n==0) strcpy(editBuf,"-"); }
  else if(!strcmp(k,".")){
    if(!strchr(editBuf,'.') && decimalsOf(editTarget->fmt)>0){
      if(n==0||!strcmp(editBuf,"-")) strcat(editBuf,"0.");
      else if(n<sizeof(editBuf)-1) strcat(editBuf,".");
    }
  }else if(editFresh && k[0]>='0' && k[0]<='9'){
    strcpy(editBuf,k); editFresh=false;
  }else if(n<sizeof(editBuf)-1){
    // decimal-place validation
    const char*dot=strchr(editBuf,'.');
    if(dot && (int)strlen(dot+1)>=decimalsOf(editTarget->fmt)) return;
    strcat(editBuf,k);
  }
  lv_label_set_text(editValLbl,editBuf[0]?editBuf:"0");
}
static void closeEditor(bool clearHook=true){
  if(clearHook) g_editConfirmHook=nullptr; // cancelled keypad must not leave a hook for the next editor
  if(!editOverlay || lv_obj_has_flag(editOverlay,LV_OBJ_FLAG_HIDDEN)) return; // r16: already hidden, no full redraw
  // v29: delete ASYNC + invalidate the WHOLE screen. closeEditor runs
  // inside the cancel/confirm button's CLICKED event; deleting the
  // overlay synchronously mid-event (and relying on LVGL to invalidate
  // exactly the area it covered) left the top band occluded/garbled on
  // hardware after leaving a params row, while the sim (synchronous
  // copy) stayed pixel-perfect. Official msgbox close does the same:
  // lv_msgbox_close_async() -> lv_obj_delete_async(). The explicit
  // whole-screen invalidate guarantees every row incl. the top group
  // band is redrawn into the persistent canvas, whatever dirty-area
  // merging decided.
  // r16: keypad is pre-created and reused; hide instead of delete
  // (recreating ~30 objects/styles in the PSRAM pool on every open
  // was a visible chunk of the popup latency). Full invalidate
  // kept from v29 so the underlying list redraws completely.
  lv_obj_add_flag(editOverlay,LV_OBJ_FLAG_HIDDEN);
  lv_obj_invalidate(lv_screen_active());
}
static void confirmEditor(lv_event_t*){
  Stepper*sp=editTarget;
  if(!editBuf[0]||!strcmp(editBuf,"-")||!strcmp(editBuf,".")){
    lv_label_set_text(editHintLbl,"请输入数值"); return;
  }
  float v=strtof(editBuf,nullptr);
  if(v<sp->lo||v>sp->hi){
    char b[64]; snprintf(b,sizeof b,"超出范围 %.4g ~ %.4g",sp->lo,sp->hi);
    lv_label_set_text(editHintLbl,b);
    lv_obj_set_style_text_color(editHintLbl,RED,0); return;
  }
  if(sp->fp)*sp->fp=v;
  else if(sp->ip)*sp->ip=(int32_t)lroundf(v);
  else if(sp->up)*sp->up=(uint16_t)lroundf(v);
  else *sp->bp=(uint8_t)lroundf(v);
  paramsValidate(); // clamp setpoint etc. right away (e.g. setpoint range edits)
  if(g_editConfirmHook){ g_editConfirmHook(); g_editConfirmHook=nullptr; }
  stepperRefresh(sp);
  paramsSave(); // debounced NVS save; Modbus map reads P directly
  audioConfirm(); // setting saved (also previews new volume)
  closeEditor();
}
static lv_obj_t* keyBtn(lv_obj_t*grid,const char*txt,int col,int row,int cspan,lv_color_t bg,lv_color_t fg,lv_event_cb_t cb,const void*ud){
  lv_obj_t*b=lv_btn_create(grid);
  lv_obj_set_grid_cell(b,LV_GRID_ALIGN_STRETCH,col,cspan,LV_GRID_ALIGN_STRETCH,row,1);
  raisedBtn(b,bg,PRESSED,
            bg.red==PRIMARY.red&&bg.green==PRIMARY.green?PRIMARY_DARK:LINE);
  const lv_font_t*f=(txt[0]>='0'&&txt[0]<='9')?&lv_font_montserrat_20:&font_cn_16;
  lv_obj_t*t=label(b,txt,f,fg); lv_obj_center(t);
  lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,(void*)ud);
  return b;
}
static void buildEditorOnce(){
  if(editOverlay) return;
  editOverlay=lv_obj_create(lv_layer_top());
  lv_obj_set_size(editOverlay,lv_pct(100),lv_pct(100));
  lv_obj_set_style_bg_color(editOverlay,BG,0);
  lv_obj_set_style_border_width(editOverlay,0,0);
  lv_obj_clear_flag(editOverlay,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(editOverlay,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  colFlex(editOverlay,PAGE_PAD,PAGE_GAP);
  lv_obj_t*box=lv_obj_create(editOverlay);
  lv_obj_set_width(box,lv_pct(100)); lv_obj_set_height(box,64);
  lv_obj_set_style_bg_color(box,SUNKEN,0);
  lv_obj_set_style_radius(box,R_CARD,0);
  lv_obj_set_style_border_color(box,WHITE,0);
  lv_obj_set_style_border_width(box,1,0);
  lv_obj_set_style_shadow_color(box,SHADOW,0);
  lv_obj_set_style_shadow_width(box,6,0);
  lv_obj_set_style_shadow_ofs_x(box,-4,0); lv_obj_set_style_shadow_ofs_y(box,-4,0);
  colFlex(box,CARD_PAD,2); lv_obj_clear_flag(box,LV_OBJ_FLAG_SCROLLABLE);
  editHintLbl=label(box,"",&font_cn_14,DIM);
  editValLbl=label(box,"0",&font_num_28,TXT);
  static const int32_t cols[]={LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_TEMPLATE_LAST};
  static const int32_t rows[]={LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_TEMPLATE_LAST};
  lv_obj_t*grid=lv_obj_create(editOverlay);
  lv_obj_set_width(grid,lv_pct(100)); lv_obj_set_flex_grow(grid,1);
  lv_obj_set_grid_dsc_array(grid,cols,rows);
  lv_obj_set_style_pad_row(grid,8,0); lv_obj_set_style_pad_column(grid,8,0);
  lv_obj_set_style_bg_opa(grid,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(grid,0,0);
  lv_obj_set_style_pad_all(grid,0,0); lv_obj_clear_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(grid,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  const char*keys[3][4]={{"1","2","3","C"},{"4","5","6","-"},{"7","8","9","."}};
  for(int r=0;r<3;r++)for(int c=0;c<4;c++){
    lv_obj_t*b=keyBtn(grid,keys[r][c],c,r,1,CARD,TXT,keyCb,keys[r][c]);
    if(!strcmp(keys[r][c],".")) editDotBtn=b;
    if(!strcmp(keys[r][c],"-")) editMinusBtn=b;
  }
  keyBtn(grid,"取消",0,3,1,CARD,DIM,[](lv_event_t*){closeEditor();},nullptr);
  keyBtn(grid,"0",1,3,1,CARD,TXT,keyCb,"0");
  keyBtn(grid,"确定",2,3,2,PRIMARY,WHITE,confirmEditor,nullptr);
  lv_obj_add_flag(editOverlay,LV_OBJ_FLAG_HIDDEN);
}
static void openEditor(Stepper*sp,const char*name){
  editTarget=sp;
  if(sp->loRef) sp->lo=*sp->loRef+sp->loOfs;
  if(sp->hiRef) sp->hi=*sp->hiRef+sp->hiOfs;
  snprintf(editBuf,sizeof editBuf,sp->fmt,stepperVal(sp));
  { char*dot=strchr(editBuf,'.'); if(dot){ char*e=editBuf+strlen(editBuf)-1;
      while(e>dot && *e=='0') *e--=0; if(e==dot) *e=0; } }
  editFresh=true;
  closeChoice();
  buildEditorOnce();
  char hint[96];
  snprintf(hint,sizeof hint,"%s · 范围 %.4g~%.4g",name,sp->lo,sp->hi);
  lv_label_set_text(editHintLbl,hint);
  lv_obj_set_style_text_color(editHintLbl,DIM,0); // clear prior error red
  lv_label_set_text(editValLbl,editBuf);
  bool isInt=decimalsOf(sp->fmt)==0, allowNeg=sp->lo<0;
  if(isInt) lv_obj_add_flag(editDotBtn,LV_OBJ_FLAG_HIDDEN);
  else lv_obj_clear_flag(editDotBtn,LV_OBJ_FLAG_HIDDEN);
  if(allowNeg) lv_obj_clear_flag(editMinusBtn,LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(editMinusBtn,LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(editOverlay,LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(editOverlay);
}
static lv_obj_t* addActionRow(lv_obj_t*parent,const char*name,lv_event_cb_t cb,lv_color_t col=TXT){ // r17: was hardcoded RED, so WiFi配网 looked like an alarm; returns label for dynamic text
  lv_obj_t*row=lv_btn_create(parent);
  lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,48);
  lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
  lv_obj_set_style_bg_color(row,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_border_side(row,LV_BORDER_SIDE_BOTTOM,0);
  lv_obj_set_style_border_color(row,LINE,0); lv_obj_set_style_border_width(row,1,0);
  lv_obj_set_style_radius(row,0,0); lv_obj_set_style_shadow_width(row,0,0); // v19 flat
  lv_obj_set_style_pad_left(row,ROW_PAD,0); lv_obj_set_style_pad_right(row,ROW_PAD,0);
  lv_obj_set_style_pad_top(row,0,0); lv_obj_set_style_pad_bottom(row,0,0);
  lv_obj_set_style_transform_width(row,0,LV_STATE_PRESSED); // v18: no theme grow
  lv_obj_set_style_transform_height(row,0,LV_STATE_PRESSED);
  lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_on_focus(row,false); // v31 official snap example
  lv_obj_t*nm=label(row,name,&font_cn_16,col); lv_obj_align(nm,LV_ALIGN_LEFT_MID,0,0);
  lv_obj_add_event_cb(row,cb,LV_EVENT_CLICKED,nullptr);
  return nm;
}
static void addStepper(lv_obj_t*parent,const char*name,Stepper s){
  // phone-settings list row: [name 1fr | value | >], tap opens editor overlay
  static const int32_t cols[]={LV_GRID_FR(1),90,20,LV_GRID_TEMPLATE_LAST};
  static const int32_t rows[]={40,LV_GRID_TEMPLATE_LAST};
  lv_obj_t*row=lv_btn_create(parent);
  lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,48);
  lv_obj_set_grid_dsc_array(row,cols,rows);
  lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
  lv_obj_set_style_bg_color(row,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_border_side(row,LV_BORDER_SIDE_BOTTOM,0);
  lv_obj_set_style_border_color(row,LINE,0);
  lv_obj_set_style_border_width(row,1,0);
  lv_obj_set_style_radius(row,0,0); lv_obj_set_style_shadow_width(row,0,0); // v19 flat
  lv_obj_set_style_transform_width(row,0,LV_STATE_PRESSED); // v18: no theme grow
  lv_obj_set_style_transform_height(row,0,LV_STATE_PRESSED);
  lv_obj_set_style_translate_x(row,0,LV_STATE_PRESSED); // v29: no press shift
  lv_obj_set_style_translate_y(row,0,LV_STATE_PRESSED);
  lv_obj_set_style_pad_left(row,ROW_PAD,0); lv_obj_set_style_pad_right(row,ROW_PAD,0);
  lv_obj_set_style_pad_top(row,0,0); lv_obj_set_style_pad_bottom(row,0,0);
  lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_on_focus(row,false); // v31 official snap example
  lv_obj_t*nm=label(row,name,&font_cn_16,TXT);
  lv_obj_set_grid_cell(nm,LV_GRID_ALIGN_START,0,1,LV_GRID_ALIGN_CENTER,0,1);
  if(nSteppers>=MAX_STEPPERS) return; // fail closed, never overflow static arrays
  Stepper*sp=&steppers[nSteppers++]; *sp=s;
  sp->lbl=label(row,"",&font_cn_16,DIM);
  lv_obj_set_grid_cell(sp->lbl,LV_GRID_ALIGN_END,1,1,LV_GRID_ALIGN_CENTER,0,1);
  lv_obj_set_width(sp->lbl,90);
  lv_obj_set_style_text_align(sp->lbl,LV_TEXT_ALIGN_RIGHT,0);
  lv_obj_t*ar=label(row,">",&lv_font_montserrat_14,DIM);
  lv_obj_set_grid_cell(ar,LV_GRID_ALIGN_CENTER,2,1,LV_GRID_ALIGN_CENTER,0,1);
  stepperRefresh(sp);
  // store name for editor title via a static pool
  static char namePool[MAX_STEPPERS][48]; static int nameIdx=0;
  char*nmCopy=namePool[nameIdx++%MAX_STEPPERS]; strncpy(nmCopy,name,47); nmCopy[47]=0;
  struct RowCtx{ Stepper*sp; const char*name; };
  lv_obj_add_event_cb(row,[](lv_event_t*e){
    RowCtx*ctx=(RowCtx*)lv_event_get_user_data(e);
    // v34: enum rows (on/off, baud, parity, format ...) open a chooser
    // list instead of cycling blindly through the values on each tap.
    if(ctx->sp->map){ audioClick(); openChoice(ctx->sp,ctx->name); return; }
    audioClick();
    openEditor(ctx->sp,ctx->name);
  },LV_EVENT_CLICKED,new RowCtx{sp,nmCopy});
}
static void groupTitle(lv_obj_t*parent,const char*t){
  // v19: flat equal-height group band, no shadow/card look
  lv_obj_t*band=lv_obj_create(parent);
  lv_obj_set_width(band,lv_pct(100)); lv_obj_set_height(band,36);
  lv_obj_set_style_bg_color(band,SUNKEN,0);
  lv_obj_set_style_bg_opa(band,LV_OPA_COVER,0); // v21: opaque band, scroll redraw fully covers old text
  lv_obj_set_style_border_side(band,LV_BORDER_SIDE_BOTTOM,0);
  lv_obj_set_style_border_color(band,LINE,0); lv_obj_set_style_border_width(band,1,0);
  lv_obj_set_style_radius(band,10,0); lv_obj_set_style_shadow_width(band,0,0); // v33: soft band corners inside card container
  lv_obj_set_style_pad_left(band,ROW_PAD,0); lv_obj_set_style_pad_right(band,ROW_PAD,0);
  lv_obj_set_style_pad_top(band,0,0); lv_obj_set_style_pad_bottom(band,0,0);
  lv_obj_clear_flag(band,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(band,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t*l=label(band,t,&font_cn_14,PRIMARY);
  lv_obj_align(l,LV_ALIGN_LEFT_MID,0,0);
}
static lv_obj_t* scrollList(lv_obj_t*pg){
  // v31: list container rewritten to match the LVGL official examples
  // EXACTLY (lvgl 9.6.1 examples/scroll/lv_example_scroll_overview.c +
  // lv_example_scroll_snap.c). The official container is just:
  //   lv_obj_create + set_size + flex_flow COLUMN + pad_row 8
  //   (+ scroll_snap for the snap example)
  // Everything else is left at LVGL/theme defaults: card pad_all
  // (PAD_DEF), radius, border + border_post, bg, scrollbar AUTO with
  // default style, elastic + momentum ON, scroll chaining default.
  // All our previous customisations are REMOVED: pad_all=0, radius=16,
  // border 1px LINE, clip_corner, border_post override, shadow=0,
  // bg colour, scroll_dir, chain flags, custom scrollbar style/mode,
  // SCROLL_END handler + whole-screen invalidate.
  // Why this fixes the top occlusion: pad_all=0 + 1px border put the
  // first group band flush against the viewport top edge, so the
  // snap rest offset (top=1 = border width) clipped its top row --
  // the recurring "top partially occluded". The official container's
  // theme padding is the buffer that makes that impossible: the band
  // rests PAD_DEF below the top edge, never half-cut.
  lv_obj_t*sc=lv_obj_create(pg);
  lv_obj_set_width(sc,lv_pct(100)); lv_obj_set_flex_grow(sc,1);
  lv_obj_set_flex_flow(sc,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(sc,8,0);            // official overview/snap
  lv_obj_set_scroll_snap_y(sc,LV_SCROLL_SNAP_START); // official snap (x->y)
  // v33: container visual unified with home cards (CARD bg, R_CARD
  // radius, white border, same soft shadow) + token scrollbar.
  // Structure untouched: theme pad_all (PAD_DEF buffer), clip_corner/
  // border_post pair, elastic/momentum/snap all stay official-default.
  cardVisual(sc);
  lv_obj_set_style_bg_color(sc,ROW_PRESSED,LV_PART_SCROLLBAR);
  lv_obj_set_style_radius(sc,4,LV_PART_SCROLLBAR);
  return sc;
}

// v34: option picker for multi-option (map) parameters -- tapping a row opens
// a compact centred dialog (small container with slide in/out animation):
// options in a 2-column grid, current one highlighted blue; tap to select,
// 取消 keeps the old value.
// r16: choice dialog pre-created once (max 6 options) and reused;
// recreating overlay+buttons on every tap added popup latency.
static lv_obj_t* choiceOverlay=nullptr; static lv_obj_t* choiceBox=nullptr;
static lv_obj_t* choiceTitleLbl=nullptr; static lv_obj_t* choiceGrid=nullptr;
static lv_obj_t* choiceBtns[6]={nullptr}; static lv_obj_t* choiceBtnLbls[6]={nullptr};
static Stepper* choiceTarget=nullptr;
static void closeChoice(){
  if(!choiceOverlay) return;
  if(lv_obj_has_flag(choiceOverlay,LV_OBJ_FLAG_HIDDEN)) return;
  animOutHide(choiceBox); // hides overlay on completion, kept for reuse
}
static void buildChoiceOnce(){
  if(choiceOverlay) return;
  choiceOverlay=lv_obj_create(lv_layer_top());
  lv_obj_set_size(choiceOverlay,lv_pct(100),lv_pct(100));
  lv_obj_set_style_bg_color(choiceOverlay,SCRIM,0);
  lv_obj_set_style_bg_opa(choiceOverlay,LV_OPA_40,0);
  lv_obj_set_style_border_width(choiceOverlay,0,0);
  lv_obj_set_style_pad_all(choiceOverlay,0,0);
  lv_obj_clear_flag(choiceOverlay,LV_OBJ_FLAG_SCROLLABLE);
  choiceBox=lv_obj_create(choiceOverlay);
  lv_obj_t*box=choiceBox;
  cardVisual(box);
  lv_obj_set_size(box,320,200);
  lv_obj_center(box);
  colFlex(box,DIALOG_PAD,8);
  lv_obj_add_flag(box,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_clear_flag(box,LV_OBJ_FLAG_SCROLLABLE);
  choiceTitleLbl=label(box,"",&font_cn_20,TXT);
  lv_obj_set_width(choiceTitleLbl,lv_pct(100)); lv_obj_set_height(choiceTitleLbl,30);
  choiceGrid=lv_obj_create(box);
  lv_obj_set_width(choiceGrid,lv_pct(100)); lv_obj_set_height(choiceGrid,44);
  static const int32_t gcols[]={LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_TEMPLATE_LAST};
  static const int32_t grows[]={44,44,44,LV_GRID_TEMPLATE_LAST};
  lv_obj_set_grid_dsc_array(choiceGrid,gcols,grows);
  lv_obj_set_style_pad_row(choiceGrid,8,0); lv_obj_set_style_pad_column(choiceGrid,8,0);
  lv_obj_set_style_bg_opa(choiceGrid,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(choiceGrid,0,0);
  lv_obj_set_style_pad_all(choiceGrid,0,0); lv_obj_clear_flag(choiceGrid,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(choiceGrid,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  for(int i=0;i<6;i++){
    lv_obj_t*b=lv_btn_create(choiceGrid);
    lv_obj_set_grid_cell(b,LV_GRID_ALIGN_STRETCH,i%2,1,LV_GRID_ALIGN_STRETCH,i/2,1);
    raisedBtn(b,CARD,PRESSED,LINE);
    choiceBtnLbls[i]=label(b,"",&font_cn_16,TXT); lv_obj_center(choiceBtnLbls[i]);
    choiceBtns[i]=b;
    lv_obj_add_event_cb(b,[](lv_event_t*e){
      int i=(int)(intptr_t)lv_event_get_user_data(e);
      Stepper*sp=choiceTarget; if(!sp) return;
      float v=sp->lo+i;
      if(sp->fp)*sp->fp=v; else if(sp->ip)*sp->ip=(int32_t)v;
      else if(sp->up)*sp->up=(uint16_t)v; else *sp->bp=(uint8_t)v;
      stepperRefresh(sp); paramsSave(); audioConfirm();
      closeChoice();
    },LV_EVENT_CLICKED,(void*)(intptr_t)i);
  }
  lv_obj_t*cancel=lv_btn_create(box);
  lv_obj_set_width(cancel,lv_pct(100)); lv_obj_set_height(cancel,40);
  raisedBtn(cancel,CARD,PRESSED,LINE);
  lv_obj_t*ct=label(cancel,"取消",&font_cn_16,DIM); lv_obj_center(ct);
  lv_obj_add_event_cb(cancel,[](lv_event_t*){ audioClick(); closeChoice(); },LV_EVENT_CLICKED,nullptr);
  lv_obj_add_flag(choiceOverlay,LV_OBJ_FLAG_HIDDEN);
}
static void openChoice(Stepper*sp,const char*title){
  closeEditor();
  buildChoiceOnce();
  choiceTarget=sp;
  int n=(int)(sp->hi-sp->lo)+1; if(n>6) n=6;
  int rows=(n+1)/2;
  int gridH=rows*44+(rows-1)*8;
  int boxH=DIALOG_PAD*2+30+8+gridH+8+40;
  lv_obj_set_size(choiceBox,320,boxH); lv_obj_center(choiceBox);
  lv_obj_set_height(choiceGrid,gridH);
  lv_label_set_text(choiceTitleLbl,title);
  int ci=constrain((int)lroundf(stepperVal(sp)),(int)sp->lo,(int)sp->hi)-(int)sp->lo;
  for(int i=0;i<6;i++){
    if(i>=n){ lv_obj_add_flag(choiceBtns[i],LV_OBJ_FLAG_HIDDEN); continue; }
    lv_obj_clear_flag(choiceBtns[i],LV_OBJ_FLAG_HIDDEN);
    bool sel=(i==ci);
    lv_obj_set_style_bg_color(choiceBtns[i],sel?PRIMARY:CARD,0);
    lv_obj_set_style_bg_color(choiceBtns[i],sel?PRIMARY_DARK:PRESSED,LV_STATE_PRESSED);
    lv_obj_set_style_border_color(choiceBtns[i],sel?PRIMARY_DARK:LINE,0);
    lv_label_set_text(choiceBtnLbls[i],sp->map[i]);
    lv_obj_set_style_text_color(choiceBtnLbls[i],sel?WHITE:TXT,0);
  }
  lv_obj_clear_flag(choiceOverlay,LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(choiceOverlay);
  animIn(choiceBox);
}

// v34 stop-timer screen: opened from the home header entry (only shown when
// 定时模式 is on). One page for hours + minutes with big +/- spin controls
// (tap = +-1, press-and-hold repeats; no keypad needed); 启动 arms the
// countdown (0h0m cancels). Countdown itself is NOT persisted.
static lv_obj_t* timerOv=nullptr;
static uint16_t dlgTimerH=0,dlgTimerM=0;
static lv_obj_t* lblTimerH=nullptr; static lv_obj_t* lblTimerM=nullptr; static lv_obj_t* lblTimerTotal=nullptr;
static bool timerSelHour=true; // v37 selected segment of the unified HH:MM control
static void timerValsRefresh(){
  char b[8];
  if(lblTimerH){ snprintf(b,sizeof b,"%02u",(unsigned)dlgTimerH); setTextIfChanged(lblTimerH,b); }
  if(lblTimerM){ snprintf(b,sizeof b,"%02u",(unsigned)dlgTimerM); setTextIfChanged(lblTimerM,b); }
  if(lblTimerTotal){ char t[48];
    if(dlgTimerH||dlgTimerM) snprintf(t,sizeof t,"%u时%02u分后停止",(unsigned)dlgTimerH,(unsigned)dlgTimerM);
    else snprintf(t,sizeof t,"0时0分取消定时");
    setTextIfChanged(lblTimerTotal,t); }
}
static void timerStep(int code, bool sound){ // v37: 0=- 1=+ on selected segment
  bool hour=timerSelHour; int d=code?1:-1;
  if(hour){ int v=(int)dlgTimerH+d; if(v<0)v=23; if(v>23)v=0; dlgTimerH=(uint16_t)v; }
  else { int v=(int)dlgTimerM+d; if(v<0)v=59; if(v>59)v=0; dlgTimerM=(uint16_t)v; }
  if(sound) audioClick(); // hold-repeat ticks silently
  timerValsRefresh();
}
static lv_obj_t* timerSpinButton(lv_obj_t*parent,int code,const char*sign){
  lv_obj_t*b=lv_btn_create(parent);
  lv_obj_set_size(b,56,56);
  raisedBtn(b,ROW_PRESSED,PRESSED,LINE);
  lv_obj_t*t=label(b,sign,&lv_font_montserrat_28,TXT); lv_obj_center(t);
  lv_obj_add_event_cb(b,[](lv_event_t*e){
    lv_event_code_t ec=lv_event_get_code(e);
    if(ec==LV_EVENT_CLICKED||ec==LV_EVENT_LONG_PRESSED||ec==LV_EVENT_LONG_PRESSED_REPEAT)
      timerStep((int)(intptr_t)lv_event_get_user_data(e), ec==LV_EVENT_CLICKED);
  },LV_EVENT_ALL,(void*)(intptr_t)code);
  return b;
}
// v37 unified time input: ONE HH:MM control. Tap the hour or minute
// segment to select it (sunken highlight), the single - / + pair adjusts
// the selected segment (hold repeats). Replaces the two split spin cards.
static lv_obj_t* segH=nullptr; static lv_obj_t* segM=nullptr;
static void timerSegRefresh(){
  if(segH) lv_obj_set_style_bg_color(segH,timerSelHour?SUNKEN:CARD,0);
  if(segM) lv_obj_set_style_bg_color(segM,timerSelHour?CARD:SUNKEN,0);
  if(lblTimerH) lv_obj_set_style_text_color(lblTimerH,timerSelHour?PRIMARY:TXT,0);
  if(lblTimerM) lv_obj_set_style_text_color(lblTimerM,timerSelHour?TXT:PRIMARY,0);
}
static lv_obj_t* timerSegment(lv_obj_t*parent,bool hour,lv_obj_t**valOut){
  lv_obj_t*b=lv_btn_create(parent);
  lv_obj_set_size(b,104,76);
  lv_obj_set_style_radius(b,R_BTN,0);
  lv_obj_set_style_border_width(b,1,0);
  lv_obj_set_style_border_color(b,LINE,0);
  lv_obj_set_style_shadow_width(b,0,0);
  lv_obj_set_style_bg_color(b,CARD,0);
  lv_obj_set_style_bg_color(b,PRESSED,LV_STATE_PRESSED);
  lv_obj_t*v=label(b,"00",&font_num_48,TXT); lv_obj_center(v);
  *valOut=v;
  lv_obj_add_event_cb(b,[](lv_event_t*e){ audioClick();
    timerSelHour=(bool)(intptr_t)lv_event_get_user_data(e); timerSegRefresh();
  },LV_EVENT_CLICKED,(void*)(intptr_t)(hour?1:0));
  return b;
}
static lv_obj_t* timerUnified(lv_obj_t*parent){
  lv_obj_t*c=card(parent);
  lv_obj_set_width(c,lv_pct(100)); lv_obj_set_flex_grow(c,1);
  colFlex(c,CARD_PAD,6);
  lv_obj_set_flex_align(c,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  // the single HH:MM field: [ - ] [ HH ] : [ MM ] [ + ]
  lv_obj_t*r=lv_obj_create(c);
  lv_obj_set_width(r,lv_pct(100)); lv_obj_set_height(r,76);
  lv_obj_set_flex_flow(r,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(r,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(r,8,0);
  lv_obj_set_style_bg_opa(r,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(r,0,0);
  lv_obj_set_style_pad_all(r,0,0); lv_obj_clear_flag(r,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(r,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  timerSpinButton(r,0,"-"); // code remapped in timerStep via selection
  segH=timerSegment(r,true,&lblTimerH);
  lv_obj_t*colon=label(r,":",&font_num_48,DIM);
  lv_obj_set_width(colon,20); lv_obj_set_style_text_align(colon,LV_TEXT_ALIGN_CENTER,0);
  segM=timerSegment(r,false,&lblTimerM);
  timerSpinButton(r,1,"+");
  lv_obj_t*hint=label(c,"点选时或分",&font_cn_14,DIM);
  (void)hint;
  return c;
}
static void closeTimerScreen(){
  if(timerOv) lv_obj_add_flag(timerOv,LV_OBJ_FLAG_HIDDEN);
  lv_obj_invalidate(lv_screen_active());
}
static void openTimerScreen(){
  if(!timerOv){
    timerOv=lv_obj_create(lv_layer_top());
    lv_obj_set_size(timerOv,lv_pct(100),lv_pct(100));
    lv_obj_set_style_bg_color(timerOv,BG,0);
    lv_obj_set_style_border_width(timerOv,0,0);
    lv_obj_clear_flag(timerOv,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(timerOv,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    colFlex(timerOv,PAGE_PAD,8); // 8px gaps: card shadow reach is 8px
    lv_obj_t*hdr=lv_obj_create(timerOv);
    lv_obj_set_width(hdr,lv_pct(100)); lv_obj_set_height(hdr,HDR_H);
    lv_obj_set_style_bg_opa(hdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(hdr,0,0);
    lv_obj_set_style_pad_all(hdr,0,0); lv_obj_clear_flag(hdr,LV_OBJ_FLAG_SCROLLABLE);
    label(hdr,"定时停止",&font_cn_20,TXT);
    timerUnified(timerOv); // v37 one HH:MM control (00:00-23:59)
    { // v36 quick presets + live total (时/分 two-segment, range 0:00-23:59)
      lv_obj_t*prow=lv_obj_create(timerOv);
      lv_obj_set_width(prow,lv_pct(100)); lv_obj_set_height(prow,36);
      lv_obj_set_flex_flow(prow,LV_FLEX_FLOW_ROW);
      lv_obj_set_style_pad_column(prow,8,0);
      lv_obj_set_style_bg_opa(prow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(prow,0,0);
      lv_obj_set_style_pad_all(prow,0,0); lv_obj_clear_flag(prow,LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_add_flag(prow,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
      static const struct{const char*t;uint16_t m;} PRE[]={{"30分",30},{"1时",60},{"2时",120},{"4时",240},{"8时",480}};
      for(auto&pr:PRE){ lv_obj_t*chip=lv_btn_create(prow);
        lv_obj_set_flex_grow(chip,1); lv_obj_set_height(chip,36);
        raisedBtn(chip,CARD,PRESSED,LINE);
        lv_obj_t*ct=label(chip,pr.t,&font_cn_14,TXT); lv_obj_center(ct);
        lv_obj_add_event_cb(chip,[](lv_event_t*e){ audioClick();
          uint16_t m=(uint16_t)(intptr_t)lv_event_get_user_data(e);
          dlgTimerH=m/60; dlgTimerM=m%60; timerValsRefresh();
        },LV_EVENT_CLICKED,(void*)(intptr_t)pr.m); }
      lblTimerTotal=label(timerOv,"0时0分取消定时",&font_cn_14,DIM);
      lv_obj_set_style_pad_top(lblTimerTotal,2,0); }
    lv_obj_t*brow=lv_obj_create(timerOv);
    lv_obj_set_width(brow,lv_pct(100)); lv_obj_set_height(brow,44);
    lv_obj_set_flex_flow(brow,LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(brow,8,0);
    lv_obj_set_style_bg_opa(brow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(brow,0,0);
    lv_obj_set_style_pad_all(brow,0,0); lv_obj_clear_flag(brow,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(brow,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_t*cancel=lv_btn_create(brow); lv_obj_set_flex_grow(cancel,1); lv_obj_set_height(cancel,44);
    raisedBtn(cancel,CARD,PRESSED,LINE);
    lv_obj_t*ct=label(cancel,"取消",&font_cn_16,DIM); lv_obj_center(ct);
    lv_obj_add_event_cb(cancel,[](lv_event_t*){ audioClick(); closeTimerScreen(); },LV_EVENT_CLICKED,nullptr);
    lv_obj_t*ok=lv_btn_create(brow); lv_obj_set_flex_grow(ok,1); lv_obj_set_height(ok,44);
    raisedBtn(ok,PRIMARY,PRIMARY_DARK,PRIMARY_DARK);
    lv_obj_t*ot=label(ok,"启动定时",&font_cn_16,WHITE); lv_obj_center(ot);
    lv_obj_add_event_cb(ok,[](lv_event_t*){
      audioConfirm();
      S.timerSetReq=(int16_t)(dlgTimerH*60+dlgTimerM); // 0h0m cancels
      closeTimerScreen();
    },LV_EVENT_CLICKED,nullptr);
  }
  // seed from the active countdown's remaining time (or 00:00)
  uint16_t rem=S.timerMinShown;
  dlgTimerH=rem/60; dlgTimerM=rem%60; timerSelHour=true;
  timerValsRefresh(); timerSegRefresh();
  lv_obj_clear_flag(timerOv,LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(timerOv);
}

// v27: short-list snap trap (params page, end-user mode). Visible
// content there is 36+3*48=180px, SHORTER than the ~210px viewport,
// so the list cannot legitimately scroll at all -- yet elastic +
// momentum + snap let a drag rest snapped to a child start (36/84/
// 132), leaving the top band/rows occluded above a blank void
// (sim-reproduced: rests showing only 报警下限). Settings never hit
// it because its content is far taller than the viewport. Fix is
// structural: a list whose visible content fits its viewport is
// NOT scrollable (no elastic/momentum/snap, forced to top); a
// taller list gets the full v26 official config. Re-evaluated on
// engineering-mode toggle (params content grows past the viewport)
// and by the uiTick watchdog as a self-healing backstop.
static int32_t listVisibleContentH(lv_obj_t*sc){
  int32_t h=0;
  for(uint32_t c=0;c<lv_obj_get_child_count(sc);c++){
    lv_obj_t*ch=lv_obj_get_child(sc,c);
    if(!lv_obj_is_hidden(ch)) h+=lv_obj_get_height(ch);
  }
  return h;
}
static bool listFitsViewport(lv_obj_t*sc){
  lv_obj_update_layout(sc);
  return listVisibleContentH(sc)<=lv_obj_get_height(sc);
}
// v28: v27's height-based fit判定 still occluded on hardware. Two
// suspects, both removed structurally instead of re-tuned:
//  1. fit判定 depends on viewport height at build/toggle time; if
//     layout had not settled (or real viewport differs from sim),
//     params stayed scrollable in end-user mode.
//  2. exit-eng order: applyListScrollMode cleared SCROLLABLE first,
//     then scroll_to_y(0) -- bounded scroll on shrunken content can
//     refuse to return, leaving a residual offset frozen in place.
// Fix: params page in end-user mode is STATIC by mode, not by
// measurement -- never a scroll container; only engineering mode
// makes it scrollable. Residual offset is forced out BEFORE the
// scrollable flag is cleared, with an unbounded scroll_by fallback.
static void logListState(const char*why,lv_obj_t*sc){
  if(!sc) return;
  lv_obj_update_layout(sc);
  Serial.printf("list %s %s: contentH=%ld viewportH=%ld top=%ld scrollable=%d eng=%d\n",
                sc==paramSc?"param":sc==commSc?"comm":"list",why,
                (long)listVisibleContentH(sc),(long)lv_obj_get_height(sc),
                (long)lv_obj_get_scroll_top(sc),
                lv_obj_has_flag(sc,LV_OBJ_FLAG_SCROLLABLE)?1:0,engMode?1:0);
}
static void forceListTop(lv_obj_t*sc){
  if(!sc) return;
  int32_t top=lv_obj_get_scroll_top(sc);
  if(top==0) return;
  lv_obj_add_flag(sc,LV_OBJ_FLAG_SCROLLABLE); // bounded scroll needs it
  lv_obj_scroll_to_y(sc,0,LV_ANIM_OFF);
  lv_obj_update_layout(sc);
  top=lv_obj_get_scroll_top(sc);
  if(top!=0) lv_obj_scroll_by(sc,0,-top,LV_ANIM_OFF); // unbounded fallback
  lv_obj_update_layout(sc);
}
static void applyListScrollMode(lv_obj_t*sc){
  // v31 official alignment: lv_example_scroll_overview -- "a panel
  // becomes scrollable on its own when its children overflow it; no
  // scroll-specific API is used". Both lists therefore stay at the
  // default (scrollable, elastic, momentum, snap START) in every
  // mode. The v27/v28 static-lock for the short params list and the
  // snap/scrollbar toggling are removed: with the official padded
  // container the params content (band+3 rows+pad) slightly overflows
  // the viewport and simply scrolls a few px, top band buffered by
  // the theme padding, never occluded.
  if(!sc) return;
  lv_obj_set_scrollable(sc,true);
}
static void toggleBtn(lv_obj_t*parent,const char*name,bool*flag){
  lv_obj_t*b=lv_btn_create(parent);
  lv_obj_set_flex_grow(b,1); lv_obj_set_height(b,40);
  lv_obj_add_flag(b,LV_OBJ_FLAG_CHECKABLE);
  if(*flag) lv_obj_add_state(b,LV_STATE_CHECKED);
  lv_obj_set_style_bg_color(b,CARD,0);
  lv_obj_set_style_bg_color(b,PRIMARY,LV_STATE_CHECKED);
  lv_obj_set_style_radius(b,R_BTN,0);
  lv_obj_t*t=label(b,name,&font_cn_14,TXT); lv_obj_center(t);
  lv_obj_add_event_cb(b,[](lv_event_t*e){
    bool*f=(bool*)lv_event_get_user_data(e);
    *f=lv_obj_has_state((lv_obj_t*)lv_event_get_target(e),LV_STATE_CHECKED);
    paramsSave();
  },LV_EVENT_VALUE_CHANGED,flag);
}
static lv_obj_t* statCard(lv_obj_t*parent,const char*name,lv_obj_t**valOut,lv_color_t col){
  lv_obj_t*c=card(parent); colFlex(c,CARD_PAD,2);
  lv_obj_set_width(c,lv_pct(100)); lv_obj_set_flex_grow(c,1);
  label(c,name,&font_cn_14,DIM);
  *valOut=label(c,"--",&font_cn_20,col);
  return c;
}

static lv_obj_t* divider(lv_obj_t*parent){
  lv_obj_t*l=lv_obj_create(parent);
  lv_obj_set_width(l,lv_pct(100)); lv_obj_set_height(l,1);
  lv_obj_set_style_bg_color(l,LINE,0);
  lv_obj_set_style_border_width(l,0,0);
  lv_obj_set_style_pad_all(l,0,0);
  lv_obj_clear_flag(l,LV_OBJ_FLAG_SCROLLABLE);
  return l;
}
static void askEngMode(); static void setEngMode(bool);
static void buildHome(lv_obj_t*pg){
  // M新拟态: 左大温度卡 + 右列状态卡; 在线不显示模块状态,
  // 故障弹居中报警弹窗, 确认后主页保留红色提示条 (faultBanner)
  // v16 shadow audit (card reach 8 RB / 4 LT, button reach 7 RB):
  //  page pad 16, main column gap 16, right column gap 14, header gap 6
  //  (top reach 4) -- every side has >=2px clear beyond the shadow, so
  //  no neighbour card / screen edge / nav can cover or cut it. All
  //  ancestors (scr/body/page/main/right) get OVERFLOW_VISIBLE.
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  lv_obj_add_flag(pg,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_t*hdr=lv_obj_create(pg);
  lv_obj_set_width(hdr,lv_pct(100)); lv_obj_set_height(hdr,HDR_H);
  lv_obj_set_flex_flow(hdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(hdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(hdr,0,0);
  lv_obj_set_style_pad_all(hdr,0,0); lv_obj_clear_flag(hdr,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(hdr,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_t*titleRow=lv_obj_create(hdr);
  lv_obj_set_flex_flow(titleRow,LV_FLEX_FLOW_ROW);
  lv_obj_set_size(titleRow,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_set_style_pad_column(titleRow,12,0);
  lv_obj_set_style_bg_opa(titleRow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(titleRow,0,0);
  lv_obj_set_style_pad_all(titleRow,0,0); lv_obj_clear_flag(titleRow,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(titleRow,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  label(titleRow,"青桔温控",&font_cn_20,TXT);
  // v34 timer entry (only visible when 定时模式 is on): "定时" idle, "定时 HH:MM" while
  // counting down; tap opens the one-screen hours/minutes setup.
  lblHomeTimer=lv_btn_create(hdr);
  lv_obj_set_size(lblHomeTimer,LV_SIZE_CONTENT,26);
  lv_obj_set_style_bg_color(lblHomeTimer,SUNKEN,0);
  lv_obj_set_style_bg_color(lblHomeTimer,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_radius(lblHomeTimer,13,0);
  lv_obj_set_style_border_color(lblHomeTimer,LINE,0); lv_obj_set_style_border_width(lblHomeTimer,1,0);
  lv_obj_set_style_shadow_width(lblHomeTimer,0,0);
  lv_obj_set_style_pad_left(lblHomeTimer,10,0); lv_obj_set_style_pad_right(lblHomeTimer,10,0);
  lv_obj_set_style_pad_top(lblHomeTimer,0,0); lv_obj_set_style_pad_bottom(lblHomeTimer,0,0);
  lv_obj_set_style_transform_width(lblHomeTimer,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(lblHomeTimer,0,LV_STATE_PRESSED);
  lv_obj_clear_flag(lblHomeTimer,LV_OBJ_FLAG_SCROLLABLE);
  { lv_obj_t*tl=label(lblHomeTimer,"定时",&font_cn_14,DIM); lv_obj_center(tl); }
  lv_obj_set_ext_click_area(lblHomeTimer,8);
  lv_obj_add_event_cb(lblHomeTimer,[](lv_event_t*){ audioClick(); openTimerScreen(); },LV_EVENT_CLICKED,nullptr);
  lv_obj_add_flag(lblHomeTimer,LV_OBJ_FLAG_HIDDEN);
  // r4 program entry: only visible when the 设置页 program switch is on;
  // tap opens the program page (it has no nav tab). Blue while running.
  lblHomeProg=lv_btn_create(hdr);
  lv_obj_set_size(lblHomeProg,LV_SIZE_CONTENT,26);
  lv_obj_set_style_bg_color(lblHomeProg,SUNKEN,0);
  lv_obj_set_style_bg_color(lblHomeProg,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_radius(lblHomeProg,13,0);
  lv_obj_set_style_border_color(lblHomeProg,LINE,0); lv_obj_set_style_border_width(lblHomeProg,1,0);
  lv_obj_set_style_shadow_width(lblHomeProg,0,0);
  lv_obj_set_style_pad_left(lblHomeProg,10,0); lv_obj_set_style_pad_right(lblHomeProg,10,0);
  lv_obj_set_style_pad_top(lblHomeProg,0,0); lv_obj_set_style_pad_bottom(lblHomeProg,0,0);
  lv_obj_set_style_transform_width(lblHomeProg,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(lblHomeProg,0,LV_STATE_PRESSED);
  lv_obj_clear_flag(lblHomeProg,LV_OBJ_FLAG_SCROLLABLE);
  { lv_obj_t*pl=label(lblHomeProg,"程序 >",&font_cn_14,DIM); lv_obj_center(pl); }
  lv_obj_set_ext_click_area(lblHomeProg,8);
  lv_obj_add_event_cb(lblHomeProg,[](lv_event_t*){ audioClick(); showPage(2); },LV_EVENT_CLICKED,nullptr);
  lv_obj_add_flag(lblHomeProg,LV_OBJ_FLAG_HIDDEN);
  makeWarnPill(hdr,0);

  faultBanner=lv_obj_create(pg);
  lv_obj_set_width(faultBanner,448); lv_obj_set_height(faultBanner,34);
  lv_obj_set_style_bg_color(faultBanner,RED_BG,0);
  lv_obj_set_style_radius(faultBanner,17,0); // capsule = h/2
  lv_obj_set_style_border_color(faultBanner,RED,0);
  lv_obj_set_style_border_width(faultBanner,1,0);
  lv_obj_set_style_pad_all(faultBanner,8,0);
  lv_obj_clear_flag(faultBanner,LV_OBJ_FLAG_SCROLLABLE);
  lblFault=label(faultBanner,"",&font_cn_16,RED); lv_obj_center(lblFault);
  lv_obj_add_flag(faultBanner,LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(faultBanner,LV_OBJ_FLAG_FLOATING);
  lv_obj_align(faultBanner,LV_ALIGN_BOTTOM_MID,0,-58);

  lv_obj_t*main=lv_obj_create(pg);
  lv_obj_set_width(main,lv_pct(100)); lv_obj_set_flex_grow(main,1);
  lv_obj_set_flex_flow(main,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(main,16,0);
  lv_obj_set_style_bg_opa(main,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(main,0,0);
  lv_obj_set_style_pad_all(main,0,0); lv_obj_clear_flag(main,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(main,LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  lv_obj_t*left=card(main);
  lv_obj_set_flex_grow(left,3); lv_obj_set_height(left,lv_pct(100));
  colFlex(left,CARD_PAD,8);
  // v34 PV card header: heater-element status dot + "当前温度" on one row
  // (dot = orange while the SSR/relay is energised, follows the PWM pulses)
  lv_obj_t*pvHdrRow=lv_obj_create(left);
  lv_obj_set_width(pvHdrRow,lv_pct(100)); lv_obj_set_height(pvHdrRow,LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(pvHdrRow,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(pvHdrRow,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER); // v34: dot at row end (top-right)
  lv_obj_set_style_pad_column(pvHdrRow,6,0);
  lv_obj_set_style_bg_opa(pvHdrRow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(pvHdrRow,0,0);
  lv_obj_set_style_pad_all(pvHdrRow,0,0); lv_obj_clear_flag(pvHdrRow,LV_OBJ_FLAG_SCROLLABLE);
  label(pvHdrRow,"当前温度",&font_cn_14,DIM); // label first, dot last -> dot sits at the row's right end
  heatDot=lv_obj_create(pvHdrRow);
  lv_obj_set_size(heatDot,10,10);
  lv_obj_set_style_radius(heatDot,5,0);
  lv_obj_set_style_bg_color(heatDot,LINE,0); lv_obj_set_style_bg_opa(heatDot,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(heatDot,0,0); lv_obj_set_style_pad_all(heatDot,0,0);
  lv_obj_set_style_shadow_width(heatDot,0,0);
  lv_obj_clear_flag(heatDot,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(heatDot,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t*pvRow=lv_obj_create(left);
  lv_obj_set_width(pvRow,lv_pct(100)); lv_obj_set_height(pvRow,84);
  lv_obj_set_flex_flow(pvRow,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(pvRow,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
  lv_obj_set_style_bg_opa(pvRow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(pvRow,0,0);
  lv_obj_set_style_pad_all(pvRow,0,0); lv_obj_clear_flag(pvRow,LV_OBJ_FLAG_SCROLLABLE);
  lblPv=label(pvRow,"--.-",&font_num_48,TXT);
  // Fixed right-aligned number box + tabular-digit font (font_num_48):
  // digits keep constant width and the trailing unit never moves.
  lv_obj_set_width(lblPv,150); lv_obj_set_style_text_align(lblPv,LV_TEXT_ALIGN_RIGHT,0);
  label(pvRow," °C",&font_cn_20,PRIMARY);
  barProg=lv_bar_create(left); lv_obj_set_style_anim_duration(barProg,T_NORMAL,0); // v34 smooth glide
  lv_obj_set_width(barProg,lv_pct(100)); lv_obj_set_height(barProg,8);
  lv_obj_set_style_radius(barProg,4,LV_PART_MAIN); lv_obj_set_style_radius(barProg,4,LV_PART_INDICATOR);
  lv_bar_set_range(barProg,0,100);
  lv_obj_set_style_bg_color(barProg,LINE,LV_PART_MAIN);
  lv_obj_set_style_bg_color(barProg,PRIMARY,LV_PART_INDICATOR);
  lblDelta=label(left,"",&font_cn_16,DIM);


  // v15 home redesign: alarm limits removed from home (still in 参数页).
  // Right column = setpoint (tap to edit) / output+heating / run-stop.
  lv_obj_t*right=lv_obj_create(main);
  lv_obj_set_flex_grow(right,2); lv_obj_set_height(right,lv_pct(100));
  lv_obj_set_style_bg_opa(right,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(right,0,0);
  lv_obj_set_style_pad_all(right,0,0); lv_obj_clear_flag(right,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(right,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  colFlex(right,0,14); // v16: 14 > card shadow reach 8, tail fully visible

  // setpoint card: whole card is the touch target, opens numeric editor
  lv_obj_t*spCard=card(right); colFlex(spCard,CARD_PAD,2);
  lv_obj_set_width(spCard,lv_pct(100)); lv_obj_set_flex_grow(spCard,1);
  lv_obj_add_flag(spCard,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(spCard,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_shadow_width(spCard,2,LV_STATE_PRESSED); // v18 sunken
  lv_obj_set_style_shadow_ofs_x(spCard,0,LV_STATE_PRESSED);
  lv_obj_set_style_shadow_ofs_y(spCard,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_width(spCard,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(spCard,0,LV_STATE_PRESSED);
  lv_obj_t*spHdr=lv_obj_create(spCard);
  lv_obj_set_width(spHdr,lv_pct(100)); lv_obj_set_height(spHdr,LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(spHdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(spHdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(spHdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(spHdr,0,0);
  lv_obj_set_style_pad_all(spHdr,0,0); lv_obj_clear_flag(spHdr,LV_OBJ_FLAG_SCROLLABLE);
  label(spHdr,"设定温度",&font_cn_14,DIM);
  label(spHdr,"修改 >",&font_cn_14,PRIMARY);
  lv_obj_t*spRow=lv_obj_create(spCard);
  lv_obj_set_width(spRow,lv_pct(100)); lv_obj_set_height(spRow,LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(spRow,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(spRow,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
  lv_obj_set_style_bg_opa(spRow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(spRow,0,0);
  lv_obj_set_style_pad_all(spRow,0,0); lv_obj_clear_flag(spRow,LV_OBJ_FLAG_SCROLLABLE);
  lblSp=label(spRow,"--.-",&font_num_28,ORANGE);
  lv_obj_set_width(lblSp,90); lv_obj_set_style_text_align(lblSp,LV_TEXT_ALIGN_RIGHT,0); // fixed box, unit stays put
  label(spRow," °C",&font_cn_16,ORANGE);
  static Stepper homeSp;
  homeSp={&P.setpoint,nullptr,nullptr,nullptr,0.5f,-300,2000,lblSp,"%.1f"};
  homeSp.loRef=&P.spMin; homeSp.hiRef=&P.spMax; // v34: home setpoint card follows the configured range too
  // v19 touch fix: header/value child containers covered most of the
  // card and swallowed taps (no EVENT_BUBBLE), so only the card padding
  // ring responded. Make every descendant click-through to the card,
  // lock press so a slight finger drift still counts, and extend the
  // hit area a few px. Whole card is now one big target.
  lv_obj_add_flag(spCard,LV_OBJ_FLAG_PRESS_LOCK);
  lv_obj_set_ext_click_area(spCard,6);
  for(uint32_t i=0;i<lv_obj_get_child_count(spCard);i++){
    lv_obj_t*ch=lv_obj_get_child(spCard,i);
    lv_obj_clear_flag(ch,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ch,LV_OBJ_FLAG_EVENT_BUBBLE);
    for(uint32_t j=0;j<lv_obj_get_child_count(ch);j++){
      lv_obj_t*g=lv_obj_get_child(ch,j);
      lv_obj_clear_flag(g,LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_flag(g,LV_OBJ_FLAG_EVENT_BUBBLE);
    }
  }
  lv_obj_add_event_cb(spCard,[](lv_event_t*){
    audioClick();
    openEditor(&homeSp,"设定温度 ℃");
  },LV_EVENT_CLICKED,nullptr);

  // output card: percent + bar + heating state
  lv_obj_t*outCard=card(right); colFlex(outCard,CARD_PAD,4);
  lv_obj_swap(spCard,outCard); // v34: 输出功率 card on top, 设定温度 card below it
  lv_obj_set_width(outCard,lv_pct(100)); lv_obj_set_flex_grow(outCard,1);
  lv_obj_t*outHdr=lv_obj_create(outCard);
  lv_obj_set_width(outHdr,lv_pct(100)); lv_obj_set_height(outHdr,LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(outHdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(outHdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(outHdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(outHdr,0,0);
  lv_obj_set_style_pad_all(outHdr,0,0); lv_obj_clear_flag(outHdr,LV_OBJ_FLAG_SCROLLABLE);
  label(outHdr,"输出功率",&font_cn_14,DIM);
  lblHeat=label(outHdr,"运行中",&font_cn_14,DIM);
  lv_obj_t*outRow=lv_obj_create(outCard);
  lv_obj_set_width(outRow,lv_pct(100)); lv_obj_set_height(outRow,LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(outRow,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(outRow,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
  lv_obj_set_style_bg_opa(outRow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(outRow,0,0);
  lv_obj_set_style_pad_all(outRow,0,0); lv_obj_clear_flag(outRow,LV_OBJ_FLAG_SCROLLABLE);
  lblOut=label(outRow,"--",&font_num_28,PRIMARY);
  lv_obj_set_width(lblOut,62); lv_obj_set_style_text_align(lblOut,LV_TEXT_ALIGN_RIGHT,0); // fixed box, unit stays put (100=3x19px + margin)
  label(outRow," %",&font_cn_16,PRIMARY);
  barOut=lv_bar_create(outCard); lv_obj_set_style_anim_duration(barOut,T_NORMAL,0); // v34 smooth glide
  lv_obj_set_width(barOut,lv_pct(100)); lv_obj_set_height(barOut,8);
  lv_obj_set_style_radius(barOut,4,LV_PART_MAIN); lv_obj_set_style_radius(barOut,4,LV_PART_INDICATOR);
  lv_bar_set_range(barOut,0,100);
  lv_obj_set_style_bg_color(barOut,LINE,LV_PART_MAIN);
  lv_obj_set_style_bg_color(barOut,ORANGE,LV_PART_INDICATOR);

  // run/stop capsule: big touch target; also restarts a Modbus-stopped
  // controller from the panel without a PLC
  lv_obj_t*stBtn=lv_btn_create(right);
  lv_obj_set_width(stBtn,lv_pct(100)); lv_obj_set_height(stBtn,46);
  raisedBtn(stBtn,CARD,PRESSED,LINE);
  lv_obj_set_style_radius(stBtn,23,0);
  lblStatus=label(stBtn,"● 运行中",&font_cn_16,GREEN); lv_obj_center(lblStatus);
  lv_obj_add_event_cb(stBtn,[](lv_event_t*){
    P.runEnable=!P.runEnable; paramsSave(); audioConfirm();
  },LV_EVENT_CLICKED,nullptr);
}
static lv_obj_t *lblChartNow=nullptr;
// dashed swatch for the program-profile legend item (drawn over the
// transparent swatch box; the solid bg is used in normal chart mode)
static void legendSwDraw(lv_event_t*e){
  if(!legSwSpDash) return;
  lv_obj_t*sw=lv_event_get_target_obj(e);
  if(sw!=legSwSp) return;
  lv_layer_t*layer=lv_event_get_layer(e);
  if(!layer) return;
  lv_area_t c; lv_obj_get_coords(sw,&c);
  lv_draw_rect_dsc_t d; lv_draw_rect_dsc_init(&d);
  d.base.layer=layer; d.bg_color=ORANGE; d.bg_opa=LV_OPA_COVER; d.radius=2;
  for(int i=0;i<3;i++){
    lv_area_t a={c.x1+i*7,c.y1+1,c.x1+i*7+3,c.y2-1};
    lv_draw_rect(layer,&d,&a);
  }
}
static lv_obj_t* legendItem(lv_obj_t*row,lv_color_t col,const char*txt,lv_obj_t**swOut,lv_obj_t**lblOut){
  lv_obj_t*sw=lv_obj_create(row);
  lv_obj_set_size(sw,18,4); lv_obj_set_style_radius(sw,2,0);
  lv_obj_set_style_bg_color(sw,col,0); lv_obj_set_style_border_width(sw,0,0);
  lv_obj_set_style_pad_all(sw,0,0); lv_obj_clear_flag(sw,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(sw,legendSwDraw,LV_EVENT_DRAW_MAIN_END,nullptr);
  if(swOut) *swOut=sw;
  lv_obj_t*l=label(row,txt,&font_cn_14,DIM);
  if(lblOut) *lblOut=l;
  return l;
}
// ---- program-profile overlay helpers (curve page) ----
static float progClampSp(float v){ return constrain(v,P.spMin,P.spMax); }
static int progChartRecipe(){
  return (programActive()||S.progState==PROG_DONE)?(int)S.progRecipe:(int)PG.curRecipe;
}
// Build the programmed SP polyline (program seconds, degC). Start temp is
// the recorded program start while running/done (matches the controller
// ramp origin); in the idle preview it is the current PV (what a start
// would use). Returns false when the recipe has no timed segment.
static bool buildProgProfile(float*T,float*V,int&n,float&total,int&recipe){
  int ri=progChartRecipe();
  if(ri<0||ri>=PROG_RECIPES) return false;
  recipe=ri;
  const ProgRecipe&r=PG.recipes[ri];
  float t0;
  if(programActive()||S.progState==PROG_DONE){
    t0=programStartTemp();
    if(isnan(t0)||isinf(t0)) t0=(S.sensorOk&&!isnan(S.pv))?S.pv:P.setpoint;
  } else {
    t0=(S.sensorOk&&!isnan(S.pv))?S.pv:P.setpoint;
  }
  t0=progClampSp(t0);
  n=0; float t=0,cur=t0;
  T[n]=0; V[n]=cur; n++;
  for(int i=0;i<r.segCount&&i<PROG_SEGS;i++){
    uint16_t dm=r.segs[i].durMin;
    if(!dm) continue;
    t+=(float)dm*60.0f;
    cur=progClampSp(r.segs[i].target);
    if(n<PROG_SEGS+2){ T[n]=t; V[n]=cur; n++; }
  }
  total=t;
  return n>=2&&total>0;
}
// cheap change signature over everything the program view depends on
static uint32_t progChartSig(){
  uint32_t h=PG.enabled?1u:0u;
  int ri=progChartRecipe();
  h=h*31u+(uint32_t)S.progState;
  h=h*31u+(uint32_t)PG.curRecipe;
  h=h*31u+(uint32_t)ri;
  if(ri>=0&&ri<PROG_RECIPES){
    const ProgRecipe&r=PG.recipes[ri];
    h=h*31u+r.segCount;
    for(int i=0;i<r.segCount&&i<PROG_SEGS;i++){
      uint32_t tb; memcpy(&tb,&r.segs[i].target,4);
      h=h*31u+tb; h=h*31u+r.segs[i].durMin;
    }
  }
  return h;
}
// dashed programmed profile drawn over the chart (after its series lines):
// dashes are generated in pixel space along the polyline (LVGL's SW line
// renderer only dashes axis-aligned lines, ramps would come out solid)
static void chartProgOverlayDraw(lv_event_t*e){
  if(!chartProgOverlay||chartProfN<2||chartProfTotal<=0) return;
  lv_obj_t*o=lv_event_get_target_obj(e);
  lv_layer_t*layer=lv_event_get_layer(e);
  if(!o||!layer||gChartMx<=gChartMn) return;
  lv_area_t c; lv_obj_get_coords(o,&c);
  int32_t bw=lv_obj_get_style_border_width(o,LV_PART_MAIN);
  int32_t padL=lv_obj_get_style_pad_left(o,LV_PART_MAIN)+bw;
  int32_t padT=lv_obj_get_style_pad_top(o,LV_PART_MAIN)+bw;
  int32_t w=lv_obj_get_content_width(o),h=lv_obj_get_content_height(o);
  if(w<4||h<4) return;
  int32_t x_ofs=c.x1+padL-lv_obj_get_scroll_left(o);
  int32_t y_ofs=c.y1+padT-lv_obj_get_scroll_top(o);
  lv_point_precise_t px[PROG_SEGS+2];
  int32_t pn=chartProfN; if(pn>PROG_SEGS+2) pn=PROG_SEGS+2;
  for(int i=0;i<pn;i++){
    float fx=chartProfT[i]/chartProfTotal;
    if(fx<0) fx=0; if(fx>1) fx=1;
    px[i].x=(lv_value_precise_t)(int32_t)lroundf((float)x_ofs+(float)w*fx);
    int32_t vy=(int32_t)lroundf(chartProfV[i]);
    px[i].y=(lv_value_precise_t)lv_map(vy,gChartMn,gChartMx,y_ofs+h,y_ofs);
  }
  // clip to the plot content area like the chart's own series
  lv_area_t clip_ori=layer->_clip_area;
  lv_area_t plot={x_ofs-2,y_ofs-2,x_ofs+w+2,y_ofs+h+2};
  lv_area_t clip={clip_ori.x1>plot.x1?clip_ori.x1:plot.x1, clip_ori.y1>plot.y1?clip_ori.y1:plot.y1,
                  clip_ori.x2<plot.x2?clip_ori.x2:plot.x2, clip_ori.y2<plot.y2?clip_ori.y2:plot.y2};
  if(clip.x1>clip.x2||clip.y1>clip.y2) return;
  layer->_clip_area=clip;
  const float ON=7.0f,OFF=5.0f;
  static lv_point_precise_t buf[3*120];
  int32_t np=0;
  lv_draw_line_dsc_t d; lv_draw_line_dsc_init(&d);
  d.base.layer=layer; d.color=ORANGE; d.width=3; d.round_start=1; d.round_end=1; d.opa=LV_OPA_COVER;
  bool inDash=true; float rem=ON;
  for(int i=0;i<pn-1;i++){
    float x0=(float)px[i].x,y0=(float)px[i].y,x1=(float)px[i+1].x,y1=(float)px[i+1].y;
    float dx=x1-x0,dy=y1-y0,len=sqrtf(dx*dx+dy*dy);
    if(len<0.05f) continue;
    float ux=dx/len,uy=dy/len,t=0;
    while(t<len-0.02f){
      if(rem<0.05f){ inDash=!inDash; rem=inDash?ON:OFF; continue; }
      float step=len-t<rem?len-t:rem;
      if(inDash){
        if(np+3>(int32_t)(sizeof(buf)/sizeof(buf[0]))){
          d.points=buf; d.point_cnt=np; lv_draw_line(layer,&d); np=0;
        }
        buf[np].x=(lv_value_precise_t)(int32_t)lroundf(x0+ux*t);
        buf[np].y=(lv_value_precise_t)(int32_t)lroundf(y0+uy*t);
        np++;
        buf[np].x=(lv_value_precise_t)(int32_t)lroundf(x0+ux*(t+step));
        buf[np].y=(lv_value_precise_t)(int32_t)lroundf(y0+uy*(t+step));
        np++;
        buf[np].x=LV_DRAW_LINE_POINT_NONE; buf[np].y=LV_DRAW_LINE_POINT_NONE;
        np++;
      }
      t+=step; rem-=step;
    }
  }
  if(np>0){ d.points=buf; d.point_cnt=np; lv_draw_line(layer,&d); }
  layer->_clip_area=clip_ori;
}
// finger drag pan / tap-to-now on the temperature chart (normal 20-min view)
static void chartTouchCb(lv_event_t*e){
  lv_event_code_t code=lv_event_get_code(e);
  if(code==LV_EVENT_PRESSED && chartProgOverlay) return; // program-curve view: live only
  lv_indev_t*ind=lv_indev_active();
  if(!ind) return;
  lv_point_t p; lv_indev_get_point(ind,&p);
  static int32_t pressX=0,startEdge=0; static bool moved=false;
  int32_t cw=lv_obj_get_content_width(chart); if(cw<4) cw=4;
  int32_t live=((int32_t)S.histHead-2+State::HIST_N)%State::HIST_N;
  if(code==LV_EVENT_PRESSED){
    pressX=p.x; moved=false;
    startEdge=chartPan?chartPanEdge:live;
  } else if(code==LV_EVENT_PRESSING){
    if(chartProgOverlay) return;
    int32_t dx=p.x-pressX;
    if(dx>6||dx<-6) moved=true;
    int32_t dp=(int32_t)((int64_t)dx*119/cw); // chart points dragged (positive = to the right = older)
    int32_t base=((int32_t)live-startEdge)%State::HIST_N; if(base<0) base+=State::HIST_N;
    int32_t na=base+dp*2; // samples back from live
    int32_t maxAge=State::HIST_N-240;
    int32_t avail=(S.histPushes>=(uint32_t)State::HIST_N?State::HIST_N:(int32_t)S.histPushes)-240;
    if(avail<0) avail=0;
    if(avail<maxAge) maxAge=avail;
    if(na<0) na=0; if(na>maxAge) na=maxAge;
    bool wantPan=na>0;
    int32_t ne=(live-na+State::HIST_N)%State::HIST_N;
    if(wantPan!=chartPan || (wantPan && ne!=chartPanEdge)){
      chartPan=wantPan; chartPanEdge=ne;
      chartForce=true; if(curPage==1) chartUiTick(); // immediate feedback while dragging
    }
  } else if(code==LV_EVENT_RELEASED || code==LV_EVENT_PRESS_LOST){
    if(!moved && chartPan && !chartProgOverlay){ // tap: back to live now
      chartPan=false; chartForce=true; if(curPage==1) chartUiTick();
    }
  }
}
static void buildChart(lv_obj_t*pg){
  // v17: axes with tick labels + units. LVGL 9 chart has no axis-tick
  // API, so labels are plain flex rows/columns aligned to the grid:
  // 5 horizontal grid lines <-> 5 Y labels (degC), 5 vertical grid
  // lines <-> -20/-15/-10/-5/0 minute labels. Chart plot area is
  // inset by its 10px padding; label rows use the same 10px inset and
  // the Y column pads 1px so label centres sit on the grid lines.
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  lv_obj_t*chdr=lv_obj_create(pg);
  lv_obj_set_width(chdr,lv_pct(100)); lv_obj_set_height(chdr,HDR_H);
  lv_obj_set_flex_flow(chdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(chdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(chdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(chdr,0,0);
  lv_obj_set_style_pad_all(chdr,0,0); lv_obj_clear_flag(chdr,LV_OBJ_FLAG_SCROLLABLE);
  lblChartTitle=label(chdr,"温度曲线（20分钟）",&font_cn_20,TXT);
  makeWarnPill(chdr,1);
  lblChartNow=label(chdr,"",&font_cn_14,DIM);
  // legend row: Y unit at axis column, colour swatches + series names
  lv_obj_t*leg=lv_obj_create(pg);
  lv_obj_set_width(leg,lv_pct(100)); lv_obj_set_height(leg,20);
  lv_obj_set_flex_flow(leg,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(leg,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(leg,6,0);
  lv_obj_set_style_bg_opa(leg,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(leg,0,0);
  lv_obj_set_style_pad_all(leg,0,0); lv_obj_clear_flag(leg,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*unit=label(leg,"℃",&font_cn_14,DIM);
  lv_obj_set_width(unit,46); lv_obj_set_style_text_align(unit,LV_TEXT_ALIGN_RIGHT,0);
  legendItem(leg,PRIMARY,"当前温度",nullptr,nullptr);
  legendItem(leg,ORANGE,"设定温度",&legSwSp,&legLblSp);
  // plot row: Y tick labels + chart
  lv_obj_t*plot=lv_obj_create(pg);
  lv_obj_set_width(plot,lv_pct(100)); lv_obj_set_flex_grow(plot,1);
  lv_obj_set_flex_flow(plot,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(plot,8,0);
  lv_obj_set_style_bg_opa(plot,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(plot,0,0);
  lv_obj_set_style_pad_all(plot,0,0); lv_obj_clear_flag(plot,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*ycol=lv_obj_create(plot);
  lv_obj_set_width(ycol,46); lv_obj_set_height(ycol,lv_pct(100));
  lv_obj_set_flex_flow(ycol,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(ycol,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
  lv_obj_set_style_bg_opa(ycol,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(ycol,0,0);
  lv_obj_set_style_pad_all(ycol,0,0);
  lv_obj_set_style_pad_top(ycol,1,0); lv_obj_set_style_pad_bottom(ycol,1,0);
  lv_obj_clear_flag(ycol,LV_OBJ_FLAG_SCROLLABLE);
  const char*yInit[5]={"120","90","60","30","0"};
  for(int i=0;i<5;i++){
    lblYAxis[i]=label(ycol,yInit[i],&font_cn_14,DIM);
    lv_obj_set_width(lblYAxis[i],46);
    lv_obj_set_style_text_align(lblYAxis[i],LV_TEXT_ALIGN_RIGHT,0);
  }
  chart=lv_chart_create(plot);
  lv_obj_set_flex_grow(chart,1); lv_obj_set_height(chart,lv_pct(100));
  lv_chart_set_type(chart,LV_CHART_TYPE_LINE);
  lv_chart_set_point_count(chart,120);
  lv_chart_set_range(chart,LV_CHART_AXIS_PRIMARY_Y,0,120);
  lv_obj_set_style_bg_color(chart,CARD,0);
  lv_obj_set_style_radius(chart,R_CARD,0);
  lv_obj_set_style_border_color(chart,WHITE,0);
  lv_obj_set_style_border_width(chart,1,0);
  lv_obj_set_style_pad_all(chart,10,0);
  lv_obj_set_style_line_width(chart,3,LV_PART_ITEMS);
  lv_obj_set_style_size(chart,0,0,LV_PART_INDICATOR);
  lv_chart_set_div_line_count(chart,5,5); // 5x5 grid = tick positions
  lv_obj_set_style_line_color(chart,LINE,LV_PART_MAIN);
  lv_obj_set_style_line_width(chart,1,LV_PART_MAIN);
  serPv=lv_chart_add_series(chart,PRIMARY,LV_CHART_AXIS_PRIMARY_Y);
  serSp=lv_chart_add_series(chart,ORANGE,LV_CHART_AXIS_PRIMARY_Y);
  lv_obj_add_event_cb(chart,chartProgOverlayDraw,LV_EVENT_DRAW_MAIN_END,nullptr); // dashed program profile on top
  lv_obj_add_flag(chart,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(chart,chartTouchCb,LV_EVENT_ALL,nullptr); // finger drag pans history, tap returns to now
  // X tick labels under the plot (spacer = Y column + gap)
  lv_obj_t*xrow=lv_obj_create(pg);
  lv_obj_set_width(xrow,lv_pct(100)); lv_obj_set_height(xrow,20);
  lv_obj_set_flex_flow(xrow,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_bg_opa(xrow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(xrow,0,0);
  lv_obj_set_style_pad_all(xrow,0,0); lv_obj_clear_flag(xrow,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*xsp=lv_obj_create(xrow);
  lv_obj_set_size(xsp,54,1); lv_obj_set_style_bg_opa(xsp,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_width(xsp,0,0); lv_obj_set_style_pad_all(xsp,0,0);
  lv_obj_clear_flag(xsp,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*xticks=lv_obj_create(xrow);
  lv_obj_set_flex_grow(xticks,1); lv_obj_set_height(xticks,20);
  lv_obj_set_flex_flow(xticks,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(xticks,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(xticks,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(xticks,0,0);
  lv_obj_set_style_pad_all(xticks,0,0);
  lv_obj_set_style_pad_left(xticks,10,0); lv_obj_set_style_pad_right(xticks,10,0);
  lv_obj_clear_flag(xticks,LV_OBJ_FLAG_SCROLLABLE);
  const char*xLbl[5]={"-20分","-15分","-10分","-5分","0分"};
  for(int i=0;i<5;i++) lblXAxis[i]=label(xticks,xLbl[i],&font_cn_14,DIM);
}
// v26: engineering rows are FLAT children of the list (registered
// here, hidden by default) instead of one nested container, so each
// row is a direct snap point for LV_SCROLL_SNAP_START. A container
// would be a single huge snap child and throws inside it would jump.
static uint32_t engMark(lv_obj_t*sc){ return lv_obj_get_child_count(sc); }
static void engCollect(lv_obj_t*sc,uint32_t from){
  for(uint32_t i=from;i<lv_obj_get_child_count(sc);i++){
    lv_obj_t*ch=lv_obj_get_child(sc,i);
    if(nEngChildren<64) engChildren[nEngChildren++]=ch;
    lv_obj_add_flag(ch,LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(ch,LV_OBJ_FLAG_SNAPPABLE); // v27: hidden rows must not be snap targets
  }
}
static void addEngEntry(lv_obj_t*title){
  // long-press a page title 3 s -> engineering mode confirm
  lv_obj_add_flag(title,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(title,[](lv_event_t*e){
    static uint32_t pressTick=0;
    if(lv_event_get_code(e)==LV_EVENT_PRESSED) pressTick=lv_tick_get();
    else if(lv_event_get_code(e)==LV_EVENT_RELEASED &&
            lv_tick_elaps(pressTick)>=3000) askEngMode();
  },LV_EVENT_ALL,nullptr);
}
// ---- 程序段 (ramp/soak) page ----
// Recipe chips + run controls + segment list (tap a segment to edit
// target temperature and HH:MM duration). Engine in program.cpp.
static lv_obj_t* lblProgState=nullptr,*lblProgDetail=nullptr,*barProgSeg=nullptr;
static lv_obj_t* progRecipeBtns[PROG_RECIPES]={nullptr};
static lv_obj_t* progSegBadges[PROG_SEGS]={nullptr};
static lv_obj_t* progSegTargets[PROG_SEGS]={nullptr};
static lv_obj_t* progSegMetas[PROG_SEGS]={nullptr};
static lv_obj_t* progSegRows[PROG_SEGS]={nullptr};
static uint8_t g_waitTmp=0, g_resumeTmp=1, g_segCountTmp=4;
static int progEditSeg=-1;
static lv_obj_t* progEditOv=nullptr;
static lv_obj_t* lblProgEditTitle=nullptr,*lblProgEditTarget=nullptr;
static lv_obj_t* lblProgEditH=nullptr,*lblProgEditM=nullptr;
static lv_obj_t* progEditSegH=nullptr,*progEditSegM=nullptr;
static uint16_t progEditDurH=0,progEditDurM=0;
static bool progEditSelHour=true;
static Stepper progTargetStepper;
static float progEditTargetTmp=0; // staged: 取消 discards target too, 保存 commits both
static const char* progTypeText(int8_t t){ return t>0?"升温":t<0?"降温":"保温"; }
static void progSegRowsRefresh(){
  const ProgRecipe&r=PG.recipes[PG.curRecipe];
  // r5: style writes invalidate; only touch rows/buttons whose
  // active/selected state actually changed since last refresh.
  static int lastActive=-2,lastRecipe=-2;
  int activeIdx=programActive()&&S.progRecipe==PG.curRecipe?(int)S.progSeg:-1;
  bool styleDirty=(activeIdx!=lastActive||PG.curRecipe!=lastRecipe);
  lastActive=activeIdx; lastRecipe=PG.curRecipe;
  for(int i=0;i<PROG_SEGS;i++){
    if(!progSegRows[i]) continue;
    if(i>=r.segCount){ lv_obj_add_flag(progSegRows[i],LV_OBJ_FLAG_HIDDEN); continue; }
    lv_obj_clear_flag(progSegRows[i],LV_OBJ_FLAG_HIDDEN);
    float start=i==0?P.setpoint:r.segs[i-1].target;
    int8_t ty=r.segs[i].target>start+0.05f?1:(r.segs[i].target<start-0.05f?-1:0);
    bool active=programActive()&&S.progRecipe==PG.curRecipe&&S.progSeg==i;
    char b[48];
    snprintf(b,sizeof b,"%.1f℃",r.segs[i].target);
    setTextIfChanged(progSegTargets[i],b);
    snprintf(b,sizeof b,"%02u:%02u · %s",r.segs[i].durMin/60,r.segs[i].durMin%60,progTypeText(ty));
    setTextIfChanged(progSegMetas[i],b);
    if(styleDirty){ // active segment: sunken row + blue number badge, others flat
      lv_obj_set_style_bg_opa(progSegRows[i],active?LV_OPA_COVER:LV_OPA_TRANSP,0);
      lv_obj_set_style_bg_color(progSegRows[i],SUNKEN,0);
      lv_obj_set_style_bg_color(progSegBadges[i],active?PRIMARY:ROW_PRESSED,0);
      lv_obj_set_style_text_color(lv_obj_get_child(progSegBadges[i],0),active?WHITE:DIM,0);
    }
    setTextColorIfChanged(progSegTargets[i],active?PRIMARY:ORANGE);
  }
  if(styleDirty) for(int i=0;i<PROG_RECIPES;i++) if(progRecipeBtns[i]){
    bool sel=i==PG.curRecipe;
    lv_obj_set_style_bg_color(progRecipeBtns[i],sel?PRIMARY:CARD,0);
    lv_obj_set_style_text_color(lv_obj_get_child(progRecipeBtns[i],0),sel?WHITE:TXT,0);
  }
}
static void progEditRefresh(){
  char b[48];
  if(lblProgEditTitle){ snprintf(b,sizeof b,"配方%d · 第%d段",PG.curRecipe+1,progEditSeg+1);
    setTextIfChanged(lblProgEditTitle,b); }
  if(lblProgEditTarget){ snprintf(b,sizeof b,"%.1f ℃",progEditTargetTmp);
    setTextIfChanged(lblProgEditTarget,b); }
  if(lblProgEditH){ snprintf(b,sizeof b,"%02u",progEditDurH); setTextIfChanged(lblProgEditH,b); }
  if(lblProgEditM){ snprintf(b,sizeof b,"%02u",progEditDurM); setTextIfChanged(lblProgEditM,b); }
  if(progEditSegH) lv_obj_set_style_bg_color(progEditSegH,progEditSelHour?SUNKEN:CARD,0);
  if(progEditSegM) lv_obj_set_style_bg_color(progEditSegM,progEditSelHour?CARD:SUNKEN,0);
}
static void progEditStep(int code){
  int d=code?1:-1;
  if(progEditSelHour){ int v=(int)progEditDurH+d; progEditDurH=(uint16_t)(v<0?23:v>23?0:v); }
  else { int v=(int)progEditDurM+d; progEditDurM=(uint16_t)(v<0?59:v>59?0:v); }
  progEditRefresh();
}
static void openProgSegEditor(int seg){
  progEditSeg=seg;
  uint16_t dur=PG.recipes[PG.curRecipe].segs[seg].durMin;
  progEditDurH=dur/60; progEditDurM=dur%60; progEditSelHour=true;
  progEditTargetTmp=PG.recipes[PG.curRecipe].segs[seg].target;
  if(!progEditOv){
    progEditOv=lv_obj_create(lv_layer_top());
    lv_obj_set_size(progEditOv,lv_pct(100),lv_pct(100));
    lv_obj_set_style_bg_color(progEditOv,BG,0);
    lv_obj_set_style_border_width(progEditOv,0,0);
    lv_obj_clear_flag(progEditOv,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(progEditOv,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    colFlex(progEditOv,PAGE_PAD,8);
    lblProgEditTitle=label(progEditOv,"", &font_cn_20,TXT);
    // target temperature row: tap value -> numeric keypad
    lv_obj_t*tc=card(progEditOv); lv_obj_set_width(tc,lv_pct(100)); lv_obj_set_height(tc,76);
    lv_obj_set_flex_flow(tc,LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tc,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    label(tc,"目标温度",&font_cn_16,TXT);
    lv_obj_t*tv=lv_btn_create(tc); lv_obj_set_size(tv,150,48);
    raisedBtn(tv,SUNKEN,PRESSED,LINE);
    lblProgEditTarget=label(tv,"",&font_cn_20,ORANGE); lv_obj_center(lblProgEditTarget);
    lv_obj_add_event_cb(tv,[](lv_event_t*){ audioClick();
      progTargetStepper={&progEditTargetTmp,
        nullptr,nullptr,nullptr,0.5f,P.spMin,P.spMax,nullptr,"%.1f"};
      g_editConfirmHook=[](){ progEditRefresh(); }; // staged only; 保存 commits
      openEditor(&progTargetStepper,"目标温度 ℃");
    },LV_EVENT_CLICKED,nullptr);
    // duration: one HH:MM control, tap segment then -/+ (hold repeats)
    lv_obj_t*dc=card(progEditOv); lv_obj_set_width(dc,lv_pct(100)); lv_obj_set_flex_grow(dc,1);
    colFlex(dc,10,4);
    lv_obj_set_flex_align(dc,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    label(dc,"段时长（时:分，00:00 跳过此段）",&font_cn_14,DIM);
    lv_obj_t*r=lv_obj_create(dc);
    lv_obj_set_width(r,lv_pct(100)); lv_obj_set_height(r,64);
    lv_obj_set_flex_flow(r,LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r,8,0);
    lv_obj_set_style_bg_opa(r,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(r,0,0);
    lv_obj_set_style_pad_all(r,0,0); lv_obj_clear_flag(r,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    auto spin=[&](int code,const char*sign){
      lv_obj_t*b=lv_btn_create(r); lv_obj_set_size(b,56,56);
      raisedBtn(b,ROW_PRESSED,PRESSED,LINE);
      lv_obj_t*t=label(b,sign,&lv_font_montserrat_28,TXT); lv_obj_center(t);
      lv_obj_add_event_cb(b,[](lv_event_t*e){
        lv_event_code_t ec=lv_event_get_code(e);
        if(ec==LV_EVENT_CLICKED||ec==LV_EVENT_LONG_PRESSED||ec==LV_EVENT_LONG_PRESSED_REPEAT){
          if(ec==LV_EVENT_CLICKED) audioClick();
          progEditStep((int)(intptr_t)lv_event_get_user_data(e));
        }
      },LV_EVENT_ALL,(void*)(intptr_t)code);
    };
    auto segBtn=[&](bool hour,lv_obj_t**box,lv_obj_t**val){
      lv_obj_t*b=lv_btn_create(r); lv_obj_set_size(b,104,64);
      lv_obj_set_style_radius(b,R_BTN,0);
      lv_obj_set_style_border_width(b,1,0);
      lv_obj_set_style_border_color(b,LINE,0);
      lv_obj_set_style_shadow_width(b,0,0);
      lv_obj_set_style_bg_color(b,CARD,0);
      lv_obj_set_style_bg_color(b,PRESSED,LV_STATE_PRESSED);
      *val=label(b,"00",&font_num_48,TXT); lv_obj_center(*val);
      *box=b;
      lv_obj_add_event_cb(b,[](lv_event_t*e){ audioClick();
        progEditSelHour=(bool)(intptr_t)lv_event_get_user_data(e); progEditRefresh();
      },LV_EVENT_CLICKED,(void*)(intptr_t)(hour?1:0));
    };
    spin(0,"-");
    segBtn(true,&progEditSegH,&lblProgEditH);
    lv_obj_t*colon=label(r,":",&font_num_48,DIM);
    lv_obj_set_width(colon,20); lv_obj_set_style_text_align(colon,LV_TEXT_ALIGN_CENTER,0);
    segBtn(false,&progEditSegM,&lblProgEditM);
    spin(1,"+");
    lv_obj_t*brow=lv_obj_create(progEditOv);
    lv_obj_set_width(brow,lv_pct(100)); lv_obj_set_height(brow,44);
    lv_obj_set_flex_flow(brow,LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(brow,8,0);
    lv_obj_set_style_bg_opa(brow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(brow,0,0);
    lv_obj_set_style_pad_all(brow,0,0); lv_obj_clear_flag(brow,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(brow,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_t*cancel=lv_btn_create(brow); lv_obj_set_flex_grow(cancel,1); lv_obj_set_height(cancel,44);
    raisedBtn(cancel,CARD,PRESSED,LINE);
    lv_obj_t*ct=label(cancel,"取消",&font_cn_16,DIM); lv_obj_center(ct);
    lv_obj_add_event_cb(cancel,[](lv_event_t*){ audioClick();
      lv_obj_add_flag(progEditOv,LV_OBJ_FLAG_HIDDEN); lv_obj_invalidate(lv_screen_active());
    },LV_EVENT_CLICKED,nullptr);
    lv_obj_t*ok=lv_btn_create(brow); lv_obj_set_flex_grow(ok,1); lv_obj_set_height(ok,44);
    raisedBtn(ok,PRIMARY,PRIMARY_DARK,PRIMARY_DARK);
    lv_obj_t*ot=label(ok,"保存",&font_cn_16,WHITE); lv_obj_center(ot);
    lv_obj_add_event_cb(ok,[](lv_event_t*){ audioConfirm();
      PG.recipes[PG.curRecipe].segs[progEditSeg].target=progEditTargetTmp;
      PG.recipes[PG.curRecipe].segs[progEditSeg].durMin=progEditDurH*60+progEditDurM;
      programSave(); progSegRowsRefresh();
      lv_obj_add_flag(progEditOv,LV_OBJ_FLAG_HIDDEN); lv_obj_invalidate(lv_screen_active());
    },LV_EVENT_CLICKED,nullptr);
  }
  progEditRefresh();
  lv_obj_clear_flag(progEditOv,LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(progEditOv);
}
static lv_obj_t* progCtlBtn(lv_obj_t*row,const char*txt,int8_t cmd,bool primary,bool danger=false){
  lv_obj_t*b=lv_btn_create(row); lv_obj_set_flex_grow(b,1); lv_obj_set_height(b,42);
  raisedBtn(b,primary?PRIMARY:CARD,primary?PRIMARY_DARK:PRESSED,primary?PRIMARY_DARK:LINE);
  lv_obj_t*t=label(b,txt,&font_cn_16,primary?WHITE:(danger?RED:TXT)); lv_obj_center(t);
  lv_obj_add_event_cb(b,[](lv_event_t*e){
    int8_t cmd=(int8_t)(intptr_t)lv_event_get_user_data(e);
    // state-aware: no silent no-ops with a confirm chime, and 启动
    // while running/paused does not restart the profile by accident
    bool ok = cmd==PROG_CMD_START ? !programActive() :
              cmd==PROG_CMD_PAUSE ? S.progState==PROG_RUN :
              cmd==PROG_CMD_RESUME ? S.progState==PROG_PAUSE :
              programActive(); // skip/stop
    if(!ok){ audioClick(); return; }
    audioConfirm();
    programRequest(cmd,PG.curRecipe);
  },LV_EVENT_CLICKED,(void*)(intptr_t)cmd);
  return b;
}
static void buildProgram(lv_obj_t*pg){
  // r4 layout: [标题+返回] / [左:状态卡+配方2x2 | 右:段列表滚动] / [控制栏]
  // Hierarchy: state first, recipe second, segments are the main
  // content, run controls pinned at the bottom (启动 primary, 停止 red).
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  lv_obj_add_flag(pg,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_t*hdr=pageHeader(pg,"程序段",nullptr);
  lv_obj_t*back=lv_btn_create(hdr);
  lv_obj_set_size(back,LV_SIZE_CONTENT,26);
  lv_obj_set_style_bg_color(back,SUNKEN,0);
  lv_obj_set_style_bg_color(back,ROW_PRESSED,LV_STATE_PRESSED);
  lv_obj_set_style_radius(back,13,0);
  lv_obj_set_style_border_color(back,LINE,0); lv_obj_set_style_border_width(back,1,0);
  lv_obj_set_style_shadow_width(back,0,0);
  lv_obj_set_style_pad_left(back,10,0); lv_obj_set_style_pad_right(back,10,0);
  lv_obj_set_style_pad_top(back,0,0); lv_obj_set_style_pad_bottom(back,0,0);
  lv_obj_set_style_transform_width(back,0,LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(back,0,LV_STATE_PRESSED);
  lv_obj_clear_flag(back,LV_OBJ_FLAG_SCROLLABLE);
  { lv_obj_t*bl=label(back,"< 主页",&font_cn_14,DIM); lv_obj_center(bl); } // 返回 not in font subset
  lv_obj_set_ext_click_area(back,8);
  lv_obj_add_event_cb(back,[](lv_event_t*){ audioClick(); showPage(0); },LV_EVENT_CLICKED,nullptr);
  makeWarnPill(hdr,2);
  lv_obj_t*main=lv_obj_create(pg);
  lv_obj_set_width(main,lv_pct(100)); lv_obj_set_flex_grow(main,1);
  lv_obj_set_flex_flow(main,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(main,12,0);
  lv_obj_set_style_bg_opa(main,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(main,0,0);
  lv_obj_set_style_pad_all(main,0,0); lv_obj_clear_flag(main,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(main,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  // left column: status card (state + detail + segment progress), recipe grid
  lv_obj_t*left=lv_obj_create(main);
  lv_obj_set_width(left,148); lv_obj_set_height(left,lv_pct(100));
  lv_obj_set_flex_flow(left,LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(left,8,0);
  lv_obj_set_style_bg_opa(left,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(left,0,0);
  lv_obj_set_style_pad_all(left,0,0); lv_obj_clear_flag(left,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(left,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_t*stCard=card(left); colFlex(stCard,8,3);
  lv_obj_set_width(stCard,lv_pct(100)); lv_obj_set_flex_grow(stCard,1);
  lblProgState=label(stCard,"未运行",&font_cn_20,TXT);
  lblProgDetail=label(stCard,"",&font_cn_14,DIM);
  lv_obj_set_width(lblProgDetail,lv_pct(100));
  lv_label_set_long_mode(lblProgDetail,LV_LABEL_LONG_WRAP);
  lv_obj_set_flex_grow(lblProgDetail,1);
  barProgSeg=lv_bar_create(stCard); lv_obj_set_style_anim_duration(barProgSeg,T_NORMAL,0);
  lv_obj_set_width(barProgSeg,lv_pct(100)); lv_obj_set_height(barProgSeg,8);
  lv_obj_set_style_radius(barProgSeg,4,LV_PART_MAIN); lv_obj_set_style_radius(barProgSeg,4,LV_PART_INDICATOR);
  lv_bar_set_range(barProgSeg,0,100); lv_bar_set_value(barProgSeg,0,LV_ANIM_OFF);
  lv_obj_set_style_bg_color(barProgSeg,LINE,LV_PART_MAIN);
  lv_obj_set_style_bg_color(barProgSeg,PRIMARY,LV_PART_INDICATOR);
  lv_obj_t*rgrid=lv_obj_create(left);
  lv_obj_set_width(rgrid,lv_pct(100)); lv_obj_set_height(rgrid,64);
  static const int32_t rcols[]={LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_TEMPLATE_LAST};
  static const int32_t rrows[]={28,28,LV_GRID_TEMPLATE_LAST};
  lv_obj_set_grid_dsc_array(rgrid,rcols,rrows);
  lv_obj_set_style_pad_row(rgrid,8,0); lv_obj_set_style_pad_column(rgrid,8,0);
  lv_obj_set_style_bg_opa(rgrid,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(rgrid,0,0);
  lv_obj_set_style_pad_all(rgrid,0,0); lv_obj_clear_flag(rgrid,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(rgrid,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  for(int i=0;i<PROG_RECIPES;i++){
    char b[16]; snprintf(b,sizeof b,"配方%d",i+1);
    lv_obj_t*chip=lv_btn_create(rgrid);
    lv_obj_set_grid_cell(chip,LV_GRID_ALIGN_STRETCH,i%2,1,LV_GRID_ALIGN_STRETCH,i/2,1);
    raisedBtn(chip,CARD,PRESSED,LINE);
    lv_obj_t*t=label(chip,b,&font_cn_16,TXT); lv_obj_center(t);
    progRecipeBtns[i]=chip;
    lv_obj_add_event_cb(chip,[](lv_event_t*e){ audioClick();
      if(programActive()) return; // locked while running: list must match the running recipe
      PG.curRecipe=(uint8_t)(intptr_t)lv_event_get_user_data(e);
      programSave(); progSegRowsRefresh();
    },LV_EVENT_CLICKED,(void*)(intptr_t)i);
  }
  // right column: segment list + program settings (official scroll container)
  lv_obj_t*sc=scrollList(main);
  lv_obj_set_width(sc,200); lv_obj_set_flex_grow(sc,1); lv_obj_set_height(sc,lv_pct(100));
  groupTitle(sc,"段设置（点段编辑）");
  for(int i=0;i<PROG_SEGS;i++){
    lv_obj_t*row=lv_btn_create(sc);
    lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,40); // 2 rows + peek of 3rd = scroll hint
    lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row,8,0);
    lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
    lv_obj_set_style_bg_color(row,ROW_PRESSED,LV_STATE_PRESSED);
    lv_obj_set_style_border_side(row,LV_BORDER_SIDE_BOTTOM,0);
    lv_obj_set_style_border_color(row,LINE,0); lv_obj_set_style_border_width(row,1,0);
    lv_obj_set_style_radius(row,10,0); lv_obj_set_style_shadow_width(row,0,0);
    lv_obj_set_style_transform_width(row,0,LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(row,0,LV_STATE_PRESSED);
    lv_obj_set_style_pad_left(row,10,0); lv_obj_set_style_pad_right(row,10,0);
    lv_obj_set_style_pad_top(row,0,0); lv_obj_set_style_pad_bottom(row,0,0);
    lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_on_focus(row,false);
    lv_obj_t*badge=lv_obj_create(row);
    lv_obj_set_size(badge,26,26);
    lv_obj_set_style_radius(badge,13,0);
    lv_obj_set_style_bg_color(badge,ROW_PRESSED,0); lv_obj_set_style_bg_opa(badge,LV_OPA_COVER,0);
    lv_obj_set_style_border_width(badge,0,0); lv_obj_set_style_pad_all(badge,0,0);
    lv_obj_set_style_shadow_width(badge,0,0);
    lv_obj_clear_flag(badge,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(badge,LV_OBJ_FLAG_CLICKABLE);
    char nb[8]; snprintf(nb,sizeof nb,"%d",i+1);
    lv_obj_t*nl=label(badge,nb,&lv_font_montserrat_14,DIM); lv_obj_center(nl);
    progSegBadges[i]=badge;
    progSegTargets[i]=label(row,"",&font_cn_16,ORANGE);
    lv_obj_set_width(progSegTargets[i],72);
    lv_obj_clear_flag(progSegTargets[i],LV_OBJ_FLAG_CLICKABLE);
    progSegMetas[i]=label(row,"",&font_cn_14,DIM);
    lv_obj_set_flex_grow(progSegMetas[i],1);
    lv_obj_clear_flag(progSegMetas[i],LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t*ar=label(row,">",&lv_font_montserrat_14,DIM);
    lv_obj_clear_flag(ar,LV_OBJ_FLAG_CLICKABLE);
    progSegRows[i]=row;
    lv_obj_add_event_cb(row,[](lv_event_t*e){ audioClick();
      if(programActive()&&S.progRecipe==PG.curRecipe) return; // running recipe is read-only
      openProgSegEditor((int)(intptr_t)lv_event_get_user_data(e));
    },LV_EVENT_CLICKED,(void*)(intptr_t)i);
  }
  groupTitle(sc,"程序设置");
  g_segCountTmp=PG.recipes[PG.curRecipe].segCount;
  addStepper(sc,"段数",{nullptr,nullptr,nullptr,&g_segCountTmp,1,1,16,nullptr,"%.0f"});
  g_waitTmp=PG.waitEnable?1:0; g_resumeTmp=PG.resumeEnable?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_waitTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffW[]={"关","开"}; st.map=onOffW;
    addStepper(sc,"等待带",st); }
  addStepper(sc,"等待带宽 ℃",{&PG.waitBand,nullptr,nullptr,nullptr,0.5f,0.5f,50,nullptr,"%.1f"});
  { Stepper st{nullptr,nullptr,nullptr,&g_resumeTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffR[]={"关","开"}; st.map=onOffR;
    addStepper(sc,"断电恢复",st); }
  // bottom control bar: 启动 primary (double width), 停止 red
  lv_obj_t*crow=lv_obj_create(pg);
  lv_obj_set_width(crow,lv_pct(100)); lv_obj_set_height(crow,42);
  lv_obj_set_flex_flow(crow,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(crow,8,0);
  lv_obj_set_style_bg_opa(crow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(crow,0,0);
  lv_obj_set_style_pad_all(crow,0,0); lv_obj_clear_flag(crow,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(crow,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_set_flex_grow(progCtlBtn(crow,"启动",PROG_CMD_START,true),2);
  progCtlBtn(crow,"暂停",PROG_CMD_PAUSE,false);
  progCtlBtn(crow,"继续",PROG_CMD_RESUME,false);
  progCtlBtn(crow,"跳段",PROG_CMD_SKIP,false);
  progCtlBtn(crow,"停止",PROG_CMD_STOP,false,true);
  progSegRowsRefresh();
}
static void progUiTick(){
  // tmp sync (segCount follows selected recipe; wait/resume -> PG)
  { static int pSeg=-1,pWait=-1,pRes=-1; static float pBand=-1;
    if(pSeg<0){ pSeg=g_segCountTmp; pWait=g_waitTmp; pRes=g_resumeTmp; pBand=PG.waitBand; }
    if(g_segCountTmp!=pSeg){ pSeg=g_segCountTmp;
      PG.recipes[PG.curRecipe].segCount=g_segCountTmp; programSave(); }
    else { g_segCountTmp=PG.recipes[PG.curRecipe].segCount; pSeg=g_segCountTmp; }
    if(g_waitTmp!=pWait){ pWait=g_waitTmp; PG.waitEnable=g_waitTmp!=0; programSave(); }
    else { g_waitTmp=PG.waitEnable?1:0; pWait=g_waitTmp; }
    if(g_resumeTmp!=pRes){ pRes=g_resumeTmp; PG.resumeEnable=g_resumeTmp!=0; programSave(); }
    else { g_resumeTmp=PG.resumeEnable?1:0; pRes=g_resumeTmp; }
    if(PG.waitBand!=pBand){ pBand=PG.waitBand; programSave(); } }
  if(curPage!=2||!lblProgState) return;
  char b[128];
  int32_t barV=0;
  if(S.progState==PROG_RUN||S.progState==PROG_PAUSE){
    uint32_t rs=S.progSegRemainSec, ts=S.progTotalRemainSec;
    setTextIfChanged(lblProgState,S.progState==PROG_PAUSE?"已暂停":"运行中");
    setTextColorIfChanged(lblProgState,S.progState==PROG_PAUSE?ORANGE:GREEN);
    snprintf(b,sizeof b,"第%d/%d段 · %s%s\n本段 %lu:%02lu · 总 %lu:%02lu",
      S.progSeg+1,PG.recipes[S.progRecipe].segCount,
      progTypeText(S.progSegType),S.progWaiting?" 等待到温":"",
      (unsigned long)(rs/3600),(unsigned long)((rs/60)%60),
      (unsigned long)(ts/3600),(unsigned long)((ts/60)%60));
    uint32_t dur=(uint32_t)PG.recipes[S.progRecipe].segs[S.progSeg].durMin*60;
    barV=dur?constrain((int32_t)(100-(int64_t)rs*100/dur),0,100):100;
  } else if(S.progState==PROG_DONE){
    setTextIfChanged(lblProgState,"已完成");
    setTextColorIfChanged(lblProgState,PRIMARY);
    snprintf(b,sizeof b,"输出已关");
    barV=100;
  } else {
    setTextIfChanged(lblProgState,"未运行");
    setTextColorIfChanged(lblProgState,TXT);
    int tot=programTotalMin(PG.curRecipe);
    snprintf(b,sizeof b,"共%d段\n总时长 %d:%02d",
      PG.recipes[PG.curRecipe].segCount,tot/60,tot%60);
  }
  setTextIfChanged(lblProgDetail,b);
  { static int32_t lastBar=-1;
    if(barV!=lastBar){ lastBar=barV; lv_bar_set_value(barProgSeg,barV,LV_ANIM_OFF); } } // r12: no bar anim (continuous redraw+full push)
  progSegRowsRefresh();
}

static void buildParams(lv_obj_t*pg){
  // v12 simplified product: end user sees setpoint + alarm limits only.
  // PID/autotune/calibration live in hidden engineering mode.
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  lv_obj_t*phdr=pageHeader(pg,"参数设置",nullptr);
  lv_obj_t*title=lv_obj_get_child(phdr,0);
  makeWarnPill(phdr,3);
  addEngEntry(title);
  lv_obj_t*sc=scrollList(pg); paramSc=sc;
  groupTitle(sc,"温度");
  { Stepper st{&P.setpoint,nullptr,nullptr,nullptr,0.5f,-300,2000,nullptr,"%.1f"};
    st.loRef=&P.spMin; st.hiRef=&P.spMax; // v34: setpoint range is configurable
    addStepper(sc,"设定温度 ℃",st); }
  { Stepper st{&P.alarmHi,nullptr,nullptr,nullptr,1,-100,900,nullptr,"%.1f"};
    st.loRef=&P.alarmLo; st.loOfs=1.0f; addStepper(sc,"报警上限 ℃",st); } // cross-checked: no silent rewrite
  { Stepper st{&P.alarmLo,nullptr,nullptr,nullptr,1,-100,900,nullptr,"%.1f"};
    st.hiRef=&P.alarmHi; st.hiOfs=-1.0f; addStepper(sc,"报警下限 ℃",st); }
  groupTitle(sc,"功能"); // r16: functional items live on 参数 page
  g_timerEnTmp=P.timerEnable?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_timerEnTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffT[]={"关","开"}; st.map=onOffT;
    addStepper(sc,"定时模式",st); } // v34: on -> home timer entry appears
  // r16: program master switch moved from settings to 参数 功能 group;
  // turning it on puts the 程序 entry on the home header (no nav tab)
  g_progEnTmp=PG.enabled?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_progEnTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffP[]={"关","开"}; st.map=onOffP;
    addStepper(sc,"程序段开关",st); }
  uint32_t engFrom=engMark(sc);
  lv_obj_t*es=sc;
  groupTitle(es,"工程模式 · PID 参数");
  addStepper(es,"比例 P",{&P.kp,nullptr,nullptr,nullptr,0.1f,0,200,nullptr,"%.2f"}); // edit precision matches API: confirming must not silently round gains
  addStepper(es,"积分 I",{&P.ki,nullptr,nullptr,nullptr,0.01f,0,10,nullptr,"%.3f"});
  addStepper(es,"微分 D",{&P.kd,nullptr,nullptr,nullptr,1,0,500,nullptr,"%.0f"});
  addStepper(es,"控制周期 秒",{nullptr,nullptr,&P.cycleSec,nullptr,1,2,60,nullptr,"%.0f"});
  { Stepper st{&P.outMax,nullptr,nullptr,nullptr,5,0,100,nullptr,"%.0f"};
    st.loRef=&P.outMin; addStepper(es,"输出上限 %",st); }
  { Stepper st{&P.outMin,nullptr,nullptr,nullptr,5,0,100,nullptr,"%.0f"};
    st.hiRef=&P.outMax; addStepper(es,"输出下限 %",st); } // r7: was Modbus-only
  g_coolingTmp=P.coolingMode?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_coolingTmp,1,0,1,nullptr,"%.0f"};
    static const char* const heatCool[]={"加热","制冷"}; st.map=heatCool;
    addStepper(es,"控制模式",st); } // r7: cooling was Modbus-only despite README claiming dual mode
  g_autoTuneTmp=0;
  { Stepper st{nullptr,nullptr,nullptr,&g_autoTuneTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOff[]={"关","开"}; st.map=onOff;
    addStepper(es,"自整定",st); }
  groupTitle(es,"工程模式 · 保护与校准");
  { Stepper st{&P.spMin,nullptr,nullptr,nullptr,0.5f,-300,1999,nullptr,"%.1f"};
    st.hiRef=&P.spMax; st.hiOfs=-1.0f; // v34 setpoint lower limit (< upper)
    addStepper(es,"设定下限 ℃",st); }
  { Stepper st{&P.spMax,nullptr,nullptr,nullptr,0.5f,-299,2000,nullptr,"%.1f"};
    st.loRef=&P.spMin; st.loOfs=1.0f; // v34 setpoint upper limit (> lower)
    addStepper(es,"设定上限 ℃",st); }
  g_overCutTmp=P.overTempCut?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_overCutTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOff2[]={"关","开"}; st.map=onOff2;
    addStepper(es,"超温断电",st); }
  g_alarmCoilTmp=P.alarmCoil?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_alarmCoilTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOff3[]={"关","开"}; st.map=onOff3;
    addStepper(es,"报警线圈",st); } // optional IO alarm output, default off
  addStepper(es,"温度修正 ℃",{&P.sensorOffset,nullptr,nullptr,nullptr,0.1f,-10,10,nullptr,"%.1f"});
  addStepper(es,"滤波系数",{&P.filterK,nullptr,nullptr,nullptr,0.05f,0.05f,1,nullptr,"%.2f"});
  addActionRow(es,"退出工程模式",[](lv_event_t*){ setEngMode(false); });
  engCollect(sc,engFrom);
  applyListScrollMode(sc); logListState("build",sc); // v28: static in user mode
}
static void buildAlarm(lv_obj_t*pg){
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  lv_obj_t*ahdr2=pageHeader(pg,"报警状态",nullptr);
  makeWarnPill(ahdr2,4);
  lv_obj_t*c=card(pg); lv_obj_set_width(c,lv_pct(100)); lv_obj_set_flex_grow(c,1);
  colFlex(c,CARD_PAD,8);
  lblAlarmState=label(c,"● 无报警",&font_cn_20,GREEN);
  divider(c);
  lblAlarmDetail=label(c,"",&font_cn_16,TXT);
  lv_obj_set_width(lblAlarmDetail,lv_pct(100));
  lv_label_set_long_mode(lblAlarmDetail,LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_line_space(lblAlarmDetail,6,0);
}
// ---- 工程模式 (hidden engineering settings) ----
// Master-side acquisition/IO-module parameters are engineering settings
// and are NOT shown by default. Entry: long-press the 设置 page title
// for 3 s, or tap the version label 5 times, then confirm. Exit via the
// 退出工程模式 row or automatically after 5 minutes.
static void setEngMode(bool on){
  if(!on){
    closeEditor(); closeChoice(); // v21/r7: editor AND choice picker must not outlive engineering mode
    // v28: return to top WHILE eng rows are still visible (content
    // tall, bounded scroll can reach 0), then hide + lock static.
    // v27 hid first / cleared SCROLLABLE first and could freeze a
    // residual offset with the top band occluded.
    forceListTop(paramSc); forceListTop(commSc);
  }
  engMode=on;
  for(int i=0;i<nEngChildren;i++){
    if(on){ lv_obj_clear_flag(engChildren[i],LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(engChildren[i],LV_OBJ_FLAG_SNAPPABLE); }
    else{ lv_obj_add_flag(engChildren[i],LV_OBJ_FLAG_HIDDEN);
          lv_obj_clear_flag(engChildren[i],LV_OBJ_FLAG_SNAPPABLE); }
  }
  if(lblCommTitle) lv_label_set_text(lblCommTitle,on?"系统设置 · 工程模式":"系统设置");
  applyListScrollMode(paramSc); applyListScrollMode(commSc);
  logListState(on?"eng-on":"eng-off",paramSc);
  logListState(on?"eng-on":"eng-off",commSc);
  lv_obj_invalidate(lv_screen_active());
  if(on) engEnterTick=lv_tick_get();
}
static void buildEngConfirm(){
  engConfirm=lv_obj_create(lv_layer_top());
  lv_obj_set_size(engConfirm,lv_pct(100),lv_pct(100));
  lv_obj_set_style_bg_color(engConfirm,SCRIM,0);
  lv_obj_set_style_bg_opa(engConfirm,LV_OPA_40,0);
  lv_obj_set_style_border_width(engConfirm,0,0);
  lv_obj_set_style_pad_all(engConfirm,0,0);
  lv_obj_clear_flag(engConfirm,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*box=card(engConfirm); engBox=box;
  lv_obj_set_size(box,300,190); lv_obj_center(box); colFlex(box,DIALOG_PAD,8);
  lv_obj_set_style_radius(box,R_CARD,0);
  lv_obj_add_flag(box,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  label(box,"进入工程模式？",&font_cn_20,TXT);
  lv_obj_t*body=label(box,"将显示采集与IO模块的工程参数。\n改错会导致采不到温度或加热失控。",&font_cn_14,DIM);
  lv_obj_set_width(body,lv_pct(100)); lv_label_set_long_mode(body,LV_LABEL_LONG_WRAP);
  lv_obj_set_flex_grow(body,1);
  lv_obj_t*row=lv_obj_create(box);
  lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,44);
  lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(row,8,0);
  lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(row,0,0);
  lv_obj_set_style_pad_all(row,0,0); lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_t*cancel=lv_btn_create(row);
  lv_obj_set_flex_grow(cancel,1); lv_obj_set_height(cancel,44);
  raisedBtn(cancel,CARD,PRESSED,LINE);
  lv_obj_t*ct=label(cancel,"取消",&font_cn_16,DIM); lv_obj_center(ct);
  lv_obj_add_event_cb(cancel,[](lv_event_t*){ animOutHide(engBox); },
                      LV_EVENT_CLICKED,nullptr);
  lv_obj_t*ok=lv_btn_create(row);
  lv_obj_set_flex_grow(ok,1); lv_obj_set_height(ok,44);
  raisedBtn(ok,PRIMARY,PRIMARY_DARK,PRIMARY_DARK);
  lv_obj_t*ot=label(ok,"进入",&font_cn_16,WHITE); lv_obj_center(ot);
  lv_obj_add_event_cb(ok,[](lv_event_t*){
    animOutHide(engBox); setEngMode(true);
  },LV_EVENT_CLICKED,nullptr);
  lv_obj_add_flag(engConfirm,LV_OBJ_FLAG_HIDDEN);
}
static void askEngMode(){
  if(engMode) return;
  if(!engConfirm) buildEngConfirm();
  lv_obj_clear_flag(engConfirm,LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(engConfirm);
  animIn(engBox); // v34: dialog slides up into place
}
static lv_obj_t* addInfoRow(lv_obj_t*parent,const char*name,const char*val){
  // read-only row (version info): same list look, no editor, no arrow
  lv_obj_t*row=lv_obj_create(parent);
  lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,48);
  lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_side(row,LV_BORDER_SIDE_BOTTOM,0);
  lv_obj_set_style_border_color(row,LINE,0); lv_obj_set_style_border_width(row,1,0);
  lv_obj_set_style_radius(row,0,0); lv_obj_set_style_shadow_width(row,0,0);
  lv_obj_set_style_pad_left(row,ROW_PAD,0); lv_obj_set_style_pad_right(row,ROW_PAD,0);
  lv_obj_set_style_pad_top(row,0,0); lv_obj_set_style_pad_bottom(row,0,0);
  lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
  label(row,name,&font_cn_16,TXT);
  return label(row,val,&font_cn_16,DIM); // v32: same size as stepper values
}
static void buildComm(lv_obj_t*pg){
  colFlex(pg,PAGE_PAD,PAGE_GAP);
  // title row: long-press title 3s / tap version 5x -> engineering mode
  lv_obj_t*hdr=lv_obj_create(pg);
  lv_obj_set_width(hdr,lv_pct(100)); lv_obj_set_height(hdr,HDR_H);
  lv_obj_set_flex_flow(hdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_bg_opa(hdr,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(hdr,0,0);
  lv_obj_set_style_pad_all(hdr,0,0); lv_obj_clear_flag(hdr,LV_OBJ_FLAG_SCROLLABLE);
  lblCommTitle=label(hdr,"系统设置",&font_cn_20,TXT);
  addEngEntry(lblCommTitle);
  makeWarnPill(hdr,5);
  lv_obj_t*ver=label(hdr,FW_VERSION_STR,&lv_font_montserrat_14,DIM);
  lv_obj_add_flag(ver,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(ver,14);
  lv_obj_add_event_cb(ver,[](lv_event_t*){
    static int taps=0; static uint32_t firstTap=0;
    uint32_t now=lv_tick_get();
    if(now-firstTap>3000){ taps=0; firstTap=now; }
    if(++taps>=5){ taps=0; askEngMode(); }
  },LV_EVENT_CLICKED,nullptr);
  lv_obj_t*sc=scrollList(pg); commSc=sc;
  groupTitle(sc,"对外通讯（改后重启生效）");
  addStepper(sc,"从站地址",{nullptr,nullptr,nullptr,&P.slaveId,1,1,247,nullptr,"%.0f"});
  g_slaveBaudTmp=P.slaveBaud==19200?1:P.slaveBaud==38400?2:P.slaveBaud==57600?3:P.slaveBaud==115200?4:0;
  static const char* const baudMap[]={"9600","19200","38400","57600","115200"};
  static const char* const parityMap[]={"无校验","偶校验","奇校验"};
  { Stepper st{nullptr,&g_slaveBaudTmp,nullptr,nullptr,1,0,4,nullptr,"%.0f"}; st.map=baudMap;
    addStepper(sc,"波特率",st); }
  { Stepper st{nullptr,nullptr,nullptr,&P.slaveParity,1,0,2,nullptr,"%.0f"}; st.map=parityMap;
    addStepper(sc,"校验位",st); }
  // ---- hidden engineering section: master bus / acquisition / IO ----
  uint32_t engFrom=engMark(sc);
  lv_obj_t*es=sc;
  groupTitle(es,"工程模式 · 采集总线（主站）");
  g_acqBaudTmp=P.acqBaud==19200?1:P.acqBaud==38400?2:P.acqBaud==57600?3:P.acqBaud==115200?4:0;
  { Stepper st{nullptr,&g_acqBaudTmp,nullptr,nullptr,1,0,4,nullptr,"%.0f"};
    static const char* const baudMap2[]={"9600","19200","38400","57600","115200"}; st.map=baudMap2;
    addStepper(es,"采集波特率",st); }
  { Stepper st{nullptr,nullptr,nullptr,&P.acqParity,1,0,2,nullptr,"%.0f"};
    static const char* const parityMap2[]={"无校验","偶校验","奇校验"}; st.map=parityMap2;
    addStepper(es,"采集校验位",st); }
  addStepper(es,"采集模块地址",{nullptr,nullptr,nullptr,&P.acqId,1,1,247,nullptr,"%.0f"});
  addStepper(es,"功能码 3/4",{nullptr,nullptr,nullptr,&P.acqFunc,1,3,4,nullptr,"%.0f"});
  addStepper(es,"温度寄存器地址",{nullptr,nullptr,&P.acqRegAddr,nullptr,1,0,9999,nullptr,"%.0f"});
  g_formatTmp=P.acqFormat;
  { Stepper st{nullptr,nullptr,nullptr,&g_formatTmp,1,0,4,nullptr,"%.0f"};
    static const char* const fmtMap[]={"整数÷10","整数÷100","整数","浮点","无符号÷10"}; st.map=fmtMap;
    addStepper(es,"数据格式",st); }
  addStepper(es,"字节序 0=ABCD 1=CDAB 2=BADC 3=DCBA",{nullptr,nullptr,nullptr,&P.acqByteOrder,1,0,3,nullptr,"%.0f"});
  static int32_t scaleTmp; scaleTmp=P.acqScaleDiv; g_scaleTmp=&scaleTmp;
  addStepper(es,"缩放除数",{nullptr,&scaleTmp,nullptr,nullptr,1,1,1000,nullptr,"%.0f"});
  addStepper(es,"轮询周期 毫秒",{nullptr,nullptr,&P.acqPollMs,nullptr,100,100,5000,nullptr,"%.0f"});
  addStepper(es,"超时 毫秒",{nullptr,nullptr,&P.acqTimeoutMs,nullptr,50,50,5000,nullptr,"%.0f"});
  addStepper(es,"采集重发",{nullptr,nullptr,nullptr,&P.acqRetries,1,0,5,nullptr,"%.0f"});
  groupTitle(es,"工程模式 · 输出 485 IO模块");
  addStepper(es,"IO模块地址",{nullptr,nullptr,nullptr,&P.ioId,1,1,247,nullptr,"%.0f"});
  addStepper(es,"加热线圈地址",{nullptr,nullptr,&P.ioCoilAddr,nullptr,1,0,9999,nullptr,"%.0f"});
  addStepper(es,"报警线圈地址",{nullptr,nullptr,&P.ioAlarmAddr,nullptr,1,0,9999,nullptr,"%.0f"});
  { static uint8_t ioFuncTmp; ioFuncTmp=P.ioFunc==6?1:P.ioFunc==15?2:0;
    Stepper st{nullptr,nullptr,nullptr,&ioFuncTmp,1,0,2,nullptr,"%.0f"};
    static const char* const ioFuncMap[]={"5","6","15"}; st.map=ioFuncMap;
    addStepper(es,"写功能码",st);
    // tmp->P sync in uiTick via g_ioFuncTmp
    g_ioFuncTmpPtr=&ioFuncTmp; }
  addActionRow(es,"退出工程模式",[](lv_event_t*){ setEngMode(false); });
  engCollect(sc,engFrom); // hidden by default
  groupTitle(sc,"WiFi设置");
  g_wifiEnTmp=P.wifiEnable?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_wifiEnTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffW[]={"关","开"}; st.map=onOffW;
    addStepper(sc,"WiFi开关",st); } // r17: off = no AP/STA/Web/mDNS, radio down (no-wireless sites)
  lblWifiState=addInfoRow(sc,"WiFi状态","--");
  lblWifiIp=addInfoRow(sc,"IP","--");
  lblWifiAp=addInfoRow(sc,"配网热点","--"); // r5: name+password visible on-device
  lblWifiProv=addActionRow(sc,"WiFi配网",[](lv_event_t*){ audioClick();
    if(netProvisioning()) netCancelProvisioning(); else netStartProvisioning(); }); // r17: label flips to 取消WiFi配网 while provisioning
  groupTitle(sc,"显示与系统");
  g_brightTmp=constrain((int32_t)lroundf(P.brightness*100.0f/255.0f),10,100);
  addStepper(sc,"屏幕亮度 %",{nullptr,&g_brightTmp,nullptr,nullptr,5,10,100,nullptr,"%.0f"});
  addStepper(sc,"息屏时间 分钟",{nullptr,nullptr,&P.sleepMin,nullptr,1,0,120,nullptr,"%.0f"});
  groupTitle(sc,"声音");
  g_soundTmp=P.soundOn?1:0; g_alarmBeepTmp=P.alarmBeep?1:0;
  { Stepper st{nullptr,nullptr,nullptr,&g_soundTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffS[]={"关","开"}; st.map=onOffS;
    addStepper(sc,"提示声音",st); }
  { Stepper st{nullptr,nullptr,nullptr,&g_alarmBeepTmp,1,0,1,nullptr,"%.0f"};
    static const char* const onOffA[]={"关","开"}; st.map=onOffA;
    addStepper(sc,"报警蜂鸣",st); }
  addStepper(sc,"音量 %",{nullptr,nullptr,nullptr,&P.volume,5,0,100,nullptr,"%.0f"});
  groupTitle(sc,"关于");
  addInfoRow(sc,"固件版本",FW_VERSION_STR);
  addInfoRow(sc,"硬件",FW_HW_NAME);
  addInfoRow(sc,"编译日期",FW_BUILD_DATE);
  addActionRow(sc,"恢复出厂设置",[](lv_event_t*){
    static lv_obj_t*fc=nullptr;
    if(!fc){
      fc=lv_obj_create(lv_layer_top());
      lv_obj_set_size(fc,lv_pct(100),lv_pct(100));
      lv_obj_set_style_bg_color(fc,SCRIM,0);
      lv_obj_set_style_bg_opa(fc,LV_OPA_40,0);
      lv_obj_set_style_border_width(fc,0,0); lv_obj_set_style_pad_all(fc,0,0);
      lv_obj_clear_flag(fc,LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_t*box=card(fc);
      lv_obj_set_size(box,300,190); lv_obj_center(box); colFlex(box,DIALOG_PAD,8);
      lv_obj_set_style_radius(box,R_CARD,0);
      lv_obj_add_flag(box,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
      label(box,"恢复出厂设置？",&font_cn_20,TXT);
      lv_obj_t*body=label(box,"全部参数将恢复默认值，\n设备将重新启动。WiFi 与\n管理密码保留。",&font_cn_14,DIM);
      lv_obj_set_width(body,lv_pct(100)); lv_label_set_long_mode(body,LV_LABEL_LONG_WRAP);
      lv_obj_set_flex_grow(body,1);
      lv_obj_t*row=lv_obj_create(box);
      lv_obj_set_width(row,lv_pct(100)); lv_obj_set_height(row,44);
      lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
      lv_obj_set_style_pad_column(row,8,0);
      lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(row,0,0);
      lv_obj_set_style_pad_all(row,0,0); lv_obj_clear_flag(row,LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_add_flag(row,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
      lv_obj_t*cancel=lv_btn_create(row);
      lv_obj_set_flex_grow(cancel,1); lv_obj_set_height(cancel,44);
      raisedBtn(cancel,CARD,PRESSED,LINE);
      lv_obj_t*ct=label(cancel,"取消",&font_cn_16,DIM); lv_obj_center(ct);
      lv_obj_add_event_cb(cancel,[](lv_event_t*){ lv_obj_add_flag(fc,LV_OBJ_FLAG_HIDDEN); lv_obj_invalidate(lv_screen_active()); },
                          LV_EVENT_CLICKED,nullptr);
      lv_obj_t*ok=lv_btn_create(row);
      lv_obj_set_flex_grow(ok,1); lv_obj_set_height(ok,44);
      raisedBtn(ok,RED,RED_DARK,RED_DARK);
      lv_obj_t*ot=label(ok,"恢复",&font_cn_16,WHITE); lv_obj_center(ot);
      lv_obj_add_event_cb(ok,[](lv_event_t*){ paramsFactoryReset(); ESP.restart(); },
                          LV_EVENT_CLICKED,nullptr);
    }
    lv_obj_clear_flag(fc,LV_OBJ_FLAG_HIDDEN); lv_obj_move_foreground(fc);
  },RED); // destructive action keeps the red label
  applyListScrollMode(sc); logListState("build",sc); // comm is tall, stays scrollable
}
void uiInit(){
  lv_obj_t*scr=lv_screen_active();
  lv_obj_set_style_bg_color(scr,BG,0);
  colFlex(scr,0,0);
  lv_obj_clear_flag(scr,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(scr,LV_OBJ_FLAG_OVERFLOW_VISIBLE); // v16: shadow chain
  lv_obj_t*body=lv_obj_create(scr);
  lv_obj_set_width(body,lv_pct(100)); lv_obj_set_flex_grow(body,1);
  lv_obj_set_style_bg_opa(body,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(body,0,0);
  lv_obj_set_style_pad_all(body,0,0); lv_obj_clear_flag(body,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(body,LV_OBJ_FLAG_OVERFLOW_VISIBLE); // v16: was clipping card shadows
  for(int i=0;i<6;i++){
    pages[i]=lv_obj_create(body);
    lv_obj_set_size(pages[i],lv_pct(100),lv_pct(100));
    lv_obj_set_style_bg_opa(pages[i],LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(pages[i],0,0);
    lv_obj_set_style_pad_all(pages[i],0,0);
    lv_obj_clear_flag(pages[i],LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pages[i],LV_OBJ_FLAG_OVERFLOW_VISIBLE); // v16
  }
  buildHome(pages[0]); buildChart(pages[1]); buildProgram(pages[2]);
  buildParams(pages[3]); buildAlarm(pages[4]); buildComm(pages[5]);
  lv_obj_t*nav=lv_obj_create(scr);
  lv_obj_set_width(nav,lv_pct(100)); lv_obj_set_height(nav,52);
  lv_obj_set_flex_flow(nav,LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_left(nav,PAGE_PAD,0); lv_obj_set_style_pad_right(nav,PAGE_PAD,0);
  lv_obj_set_style_pad_top(nav,6,0); lv_obj_set_style_pad_bottom(nav,6,0);
  lv_obj_set_style_pad_column(nav,8,0);
  lv_obj_set_style_bg_opa(nav,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(nav,0,0);
  lv_obj_clear_flag(nav,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(nav,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  const char*names[5]={"主页","曲线","参数","报警","设置"}; // r4: 程序页不在导航
  for(int i=0;i<5;i++){
    navBtns[i]=lv_btn_create(nav);
    lv_obj_set_flex_grow(navBtns[i],1); lv_obj_set_height(navBtns[i],lv_pct(100));
    raisedBtn(navBtns[i],ROW_PRESSED,
              PRESSED,LINE);
    lv_obj_set_style_radius(navBtns[i],20,0);
    lv_obj_set_style_shadow_width(navBtns[i],2,0); // r12: blur 4->2 (reach 3 < 6px nav pad)
    lv_obj_set_style_shadow_ofs_x(navBtns[i],1,0);
    lv_obj_set_style_shadow_ofs_y(navBtns[i],1,0);
    lv_obj_t*t=label(navBtns[i],names[i],&font_cn_16,DIM); lv_obj_center(t);
    // v34 smooth highlight: T_NORMAL ease transition on the nav bg/text color
    static const lv_style_prop_t navBgProps[]={LV_STYLE_BG_COLOR,LV_STYLE_PROP_INV};
    static const lv_style_prop_t navTxProps[]={LV_STYLE_TEXT_COLOR,LV_STYLE_PROP_INV};
    static lv_style_transition_dsc_t navBgTrans,navTxTrans; static bool navTransInit=false;
    if(!navTransInit){ navTransInit=true;
      lv_style_transition_dsc_init(&navBgTrans,navBgProps,lv_anim_path_ease_in_out,T_NORMAL,0,NULL);
      lv_style_transition_dsc_init(&navTxTrans,navTxProps,lv_anim_path_ease_in_out,T_NORMAL,0,NULL); }
    lv_obj_set_style_transition(navBtns[i],&navBgTrans,0);
    lv_obj_set_style_transition(t,&navTxTrans,0);
    lv_obj_add_event_cb(navBtns[i],[](lv_event_t*e){
      audioClick();
      showPage((int)(intptr_t)lv_event_get_user_data(e));
    },LV_EVENT_CLICKED,(void*)(intptr_t)NAV_PAGES[i]);
  }
  // ---- centred alarm modal (v13): compact 300x190 neumorphic dialog ----
  alarmModal=lv_obj_create(lv_layer_top());
  lv_obj_set_size(alarmModal,lv_pct(100),lv_pct(100));
  lv_obj_set_style_bg_color(alarmModal,SCRIM,0);
  lv_obj_set_style_bg_opa(alarmModal,LV_OPA_40,0);
  lv_obj_set_style_border_width(alarmModal,0,0);
  lv_obj_set_style_pad_all(alarmModal,0,0);
  lv_obj_clear_flag(alarmModal,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*abox=card(alarmModal); alarmBox=abox;
  lv_obj_set_size(abox,300,190); lv_obj_center(abox); colFlex(abox,DIALOG_PAD,8);
  lv_obj_set_flex_align(abox,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_radius(abox,R_CARD,0);
  lv_obj_set_style_border_color(abox,RED_EDGE,0);
  lv_obj_set_style_border_width(abox,1,0);
  lv_obj_add_flag(abox,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  // header: red circular warning icon + title, centred as one row
  lv_obj_t*ahdr=lv_obj_create(abox);
  lv_obj_set_size(ahdr,LV_SIZE_CONTENT,36);
  lv_obj_set_flex_flow(ahdr,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(ahdr,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(ahdr,0,0); lv_obj_set_style_pad_column(ahdr,9,0);
  lv_obj_set_style_bg_opa(ahdr,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_width(ahdr,0,0);
  lv_obj_clear_flag(ahdr,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*aicon=lv_obj_create(ahdr);
  lv_obj_set_size(aicon,34,34);
  lv_obj_set_style_radius(aicon,17,0);
  lv_obj_set_style_bg_color(aicon,RED,0);
  lv_obj_set_style_border_width(aicon,0,0);
  lv_obj_set_style_pad_all(aicon,0,0);
  lv_obj_set_style_shadow_color(aicon,SHADOW,0);
  lv_obj_set_style_shadow_width(aicon,4,0); // r12: blur 6->4
  lv_obj_set_style_shadow_opa(aicon,LV_OPA_60,0);
  lv_obj_set_style_shadow_ofs_x(aicon,2,0);
  lv_obj_set_style_shadow_ofs_y(aicon,2,0);
  lv_obj_clear_flag(aicon,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t*aiconTxt=label(aicon,"!",&font_cn_20,WHITE);
  lv_obj_center(aiconTxt);
  label(ahdr,"报警",&font_cn_20,RED);
  lblAlarmModalTitle=label(abox,"",&font_cn_20,TXT);
  lv_obj_set_width(lblAlarmModalTitle,lv_pct(100));
  lv_obj_set_style_text_align(lblAlarmModalTitle,LV_TEXT_ALIGN_CENTER,0);
  lblAlarmModalBody=label(abox,"",&font_cn_14,DIM);
  lv_obj_set_width(lblAlarmModalBody,lv_pct(100));
  lv_label_set_long_mode(lblAlarmModalBody,LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(lblAlarmModalBody,LV_TEXT_ALIGN_CENTER,0);
  lv_obj_set_style_text_line_space(lblAlarmModalBody,4,0);
  lv_obj_t*okBtn=lv_btn_create(abox);
  lv_obj_set_size(okBtn,140,42);
  raisedBtn(okBtn,RED,RED_DARK,RED_DARK);
  lv_obj_set_style_align(okBtn,LV_ALIGN_CENTER,0);
  lv_obj_t*okTxt=label(okBtn,"确认",&font_cn_16,WHITE);
  lv_obj_center(okTxt);
  lv_obj_add_event_cb(okBtn,[](lv_event_t*){
    // acknowledge: close dialog, keep fault record; home hint bar stays
    // visible while the fault persists (see uiTick)
    strncpy(ackedFaultMsg,curFaultMsg,sizeof(ackedFaultMsg)-1);
    ackedFaultMask=curFaultMask; // r13: ack the whole current fault set
    alarmModalShown=false;
    animOutHide(alarmBox); // v34: slide the dialog out, then hide the overlay
    // title-bar warning pill stays until the fault clears
  },LV_EVENT_CLICKED,nullptr);
  lv_obj_add_flag(alarmModal,LV_OBJ_FLAG_HIDDEN);
  // ---- OTA update dialog (firmware upload progress / result) ----
  otaModal=lv_obj_create(lv_layer_top());
  lv_obj_set_size(otaModal,lv_pct(100),lv_pct(100));
  lv_obj_set_style_bg_color(otaModal,SCRIM,0);
  lv_obj_set_style_bg_opa(otaModal,LV_OPA_50,0);
  lv_obj_set_style_border_width(otaModal,0,0);
  lv_obj_set_style_pad_all(otaModal,0,0);
  lv_obj_clear_flag(otaModal,LV_OBJ_FLAG_SCROLLABLE);
  otaBox=card(otaModal);
  lv_obj_set_size(otaBox,340,196); lv_obj_center(otaBox); colFlex(otaBox,DIALOG_PAD,8);
  lv_obj_set_flex_align(otaBox,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_radius(otaBox,R_CARD,0);
  lv_obj_add_flag(otaBox,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lblOtaTitle=label(otaBox,"固件传输中",&font_cn_20,PRIMARY);
  lv_obj_t*prow=lv_obj_create(otaBox);
  lv_obj_set_size(prow,LV_SIZE_CONTENT,52);
  lv_obj_set_flex_flow(prow,LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(prow,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
  lv_obj_set_style_pad_all(prow,0,0); lv_obj_set_style_pad_column(prow,4,0);
  lv_obj_set_style_bg_opa(prow,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(prow,0,0);
  lv_obj_clear_flag(prow,LV_OBJ_FLAG_SCROLLABLE);
  lblOtaPct=label(prow,"0",&font_num_48,PRIMARY);
  label(prow,"%",&font_cn_20,PRIMARY);
  barOta=lv_bar_create(otaBox);
  lv_obj_set_width(barOta,lv_pct(100)); lv_obj_set_height(barOta,10);
  lv_obj_set_style_radius(barOta,5,LV_PART_MAIN); lv_obj_set_style_radius(barOta,5,LV_PART_INDICATOR);
  lv_bar_set_range(barOta,0,100); lv_bar_set_value(barOta,0,LV_ANIM_OFF);
  lv_obj_set_style_bg_color(barOta,LINE,LV_PART_MAIN);
  lv_obj_set_style_bg_color(barOta,PRIMARY,LV_PART_INDICATOR);
  lblOtaInfo=label(otaBox,"",&font_cn_14,DIM);
  lv_obj_set_width(lblOtaInfo,lv_pct(100));
  lv_obj_set_style_text_align(lblOtaInfo,LV_TEXT_ALIGN_CENTER,0);
  lblOtaHint=label(otaBox,"请不要断电，完成后自动重启",&font_cn_14,DIM);
  lv_obj_set_width(lblOtaHint,lv_pct(100));
  lv_obj_set_style_text_align(lblOtaHint,LV_TEXT_ALIGN_CENTER,0);
  lv_obj_add_flag(otaModal,LV_OBJ_FLAG_HIDDEN);
  showPage(0);
  // r16: pre-build every popup once at boot (hidden) so first open
  // never pays object/style creation in the PSRAM pool
  buildEditorOnce(); buildChoiceOnce(); buildEngConfirm();
  openTimerScreen(); lv_obj_add_flag(timerOv,LV_OBJ_FLAG_HIDDEN);
  openProgSegEditor(0); lv_obj_add_flag(progEditOv,LV_OBJ_FLAG_HIDDEN);
}
// OTA progress dialog: mirrors gOtaState from the net task (1 uploading,
// 2 done -> rebooting, 3 failed shown 8 s). Runs on top of every page and
// swallows touches while visible.
static void otaUiTick(){
  if(!otaModal) return;
  static uint8_t stShown=0, pctShown=255; static uint32_t bytesShown=0xFFFFFFFFu,totalShown=0xFFFFFFFFu;
  static uint32_t failAt=0;
  uint8_t st=gOtaState;
  if(st==0){
    if(stShown!=0){ stShown=0; lv_obj_add_flag(otaModal,LV_OBJ_FLAG_HIDDEN); }
    return;
  }
  if(st==3 && stShown==3 && lv_tick_elaps(failAt)>8000){ // failure dialog auto-dismiss
    gOtaState=0; stShown=0; lv_obj_add_flag(otaModal,LV_OBJ_FLAG_HIDDEN); return;
  }
  if(st!=stShown){
    stShown=st;
    if(st==3) failAt=lv_tick_get();
    lv_obj_clear_flag(otaModal,LV_OBJ_FLAG_HIDDEN);
    animIn(otaBox);
    pctShown=255; bytesShown=0xFFFFFFFFu; totalShown=0xFFFFFFFFu;
    lv_color_t col=st==3?RED:(st==2?GREEN:PRIMARY);
    lv_obj_set_style_bg_color(barOta,col,LV_PART_INDICATOR);
    setTextColorIfChanged(lblOtaPct,col);
    setTextColorIfChanged(lblOtaTitle,col);
    setTextIfChanged(lblOtaTitle, st==1?"固件传输中":(st==2?"传输完成，正在重启…":"固件传输错误"));
    setTextIfChanged(lblOtaHint, st==1?"请不要断电，完成后自动重启":(st==2?"校验通过，设备正在重启":"请检查固件文件后重新上传"));
  }
  lv_obj_move_foreground(otaModal);
  if(st==1||st==2){
    uint8_t pct=gOtaPct; if(pct>100) pct=100;
    if(pct!=pctShown){ pctShown=pct; char b[8]; snprintf(b,sizeof b,"%u",(unsigned)pct);
      setTextIfChanged(lblOtaPct,b); lv_bar_set_value(barOta,(int32_t)pct,LV_ANIM_OFF); }
    uint32_t by=gOtaBytes, tot=gOtaTotal;
    if(by!=bytesShown||tot!=totalShown){ bytesShown=by; totalShown=tot; char b[96];
      if(tot>0) snprintf(b,sizeof b,"%s  %.2f / %.2f MB",gOtaName[0]?gOtaName:"firmware",(double)by/1048576.0,(double)tot/1048576.0);
      else snprintf(b,sizeof b,"%s  %.2f MB",gOtaName[0]?gOtaName:"firmware",(double)by/1048576.0);
      setTextIfChanged(lblOtaInfo,b); }
  } else {
    if(pctShown!=254){ pctShown=254; setTextIfChanged(lblOtaInfo,gOtaErr[0]?gOtaErr:"系统错误"); }
  }
}
static void chartUiTick(){
  // chart data only changes when a new history sample is pushed (1/5 s)
  // or the setpoint moves -- refreshing at 1 Hz redrew the full chart 4 of
  // 5 times for nothing (14-27 ms each). Program config/state changes also
  // force a refresh (program-curve view switch, edits, start/stop/skip).
  { static uint32_t lastSigP=0xFFFFFFFFu; uint32_t sigP=progChartSig();
    if(sigP!=lastSigP){ lastSigP=sigP; if(curPage==1) chartForce=true; } }
  static uint16_t lastHistShown=0xFFFF; static float lastChartSp=1e30f;
  if(curPage==1 && (chartForce || S.histHead!=lastHistShown || fabsf(programEffectiveSp()-lastChartSp)>0.5f)){
    chartForce=false; lastHistShown=S.histHead; lastChartSp=programEffectiveSp();
    int32_t edge=chartPan?chartPanEdge:(((int32_t)S.histHead-2+State::HIST_N)%State::HIST_N); // window right-edge sample
    // Program-curve view: 程序段开关 on + recipe has timed segments ->
    // X axis = program time 0..total, dashed orange = programmed SP
    // profile, blue = PV history mapped onto the program timeline. When
    // idle it is a preview (start temp = current PV, what a start uses).
    bool pm=false; int pRi=-1;
    { float pT[PROG_SEGS+2],pV[PROG_SEGS+2]; int pn=0; float pTot=0;
      if(PG.enabled) pm=buildProgProfile(pT,pV,pn,pTot,pRi);
      if(pm){ chartProfN=pn; chartProfTotal=pTot;
        for(int i=0;i<pn;i++){ chartProfT[i]=pT[i]; chartProfV[i]=pV[i]; } } }
    chartProgOverlay=pm;
    if(pm) chartPan=false; // program-curve view is live only (no history pan)
    bool pvLive=pm&&(programActive()||S.progState==PROG_DONE);
    if(pm){
      char tb[32]; snprintf(tb,sizeof tb,"程序曲线 · 配方%d",pRi+1);
      setTextIfChanged(lblChartTitle,tb);
      for(int i=0;i<5;i++){ char xb[16]; int sec=(int)(chartProfTotal*(float)i/4.0f+0.5f);
        if(sec>=3600) snprintf(xb,sizeof xb,"%d:%02d:%02d",sec/3600,(sec/60)%60,sec%60);
        else snprintf(xb,sizeof xb,"%d:%02d",sec/60,sec%60);
        setTextIfChanged(lblXAxis[i],xb); }
      setTextIfChanged(legLblSp,"程序设定");
      if(!legSwSpDash&&legSwSp){ legSwSpDash=true;
        lv_obj_set_style_bg_opa(legSwSp,LV_OPA_TRANSP,0); lv_obj_invalidate(legSwSp); }
    } else {
      setTextIfChanged(lblChartTitle,"温度曲线（20分钟）");
      static const char* const xLbl[5]={"-20分","-15分","-10分","-5分","0分"};
      for(int i=0;i<5;i++) setTextIfChanged(lblXAxis[i],xLbl[i]);
      setTextIfChanged(legLblSp,"设定温度");
      if(legSwSpDash&&legSwSp){ legSwSpDash=false;
        lv_obj_set_style_bg_opa(legSwSp,LV_OPA_COVER,0); lv_obj_invalidate(legSwSp); }
    }
    int32_t pvVals[120];
    for(int i=0;i<120;i++) pvVals[i]=LV_CHART_POINT_NONE;
    if(pm&&pvLive){
      // Map history samples onto the program-time axis by their stored
      // program stamp (S.progHistory, oldest->newest). The past curve is a
      // pure function of the stored samples, so it never moves; only newly
      // pushed samples extend the tail. (The old age-based index
      // k=(elapsed-tp)/5 re-quantized half of the curve on every refresh
      // -- SP-change redraws came between sample instants -- so the whole
      // line jumped each redraw.)
      int n=0;
      for(int j=0;j<State::HIST_N;j++){
        int idx=((int)S.histHead+j)%State::HIST_N; // oldest -> newest
        float pt=S.progHistory[idx];
        if(pt<0.0f) continue;
        float v=S.history[idx];
        if(isnan(v)) continue;
        chartSampT[n]=pt; chartSampV[n]=(int32_t)lroundf(v); n++;
      }
      if(n>0){
        int cur=0;
        for(int i=0;i<120;i++){
          float tp=chartProfTotal*(float)i/119.0f;
          while(cur+1<n && fabsf(chartSampT[cur+1]-tp)<=fabsf(chartSampT[cur]-tp)) cur++;
          if(fabsf(chartSampT[cur]-tp)>3.0f) continue; // no sample near this point
          pvVals[i]=chartSampV[cur];
        }
      }
    }
    // v17 adaptive range: round steps over 4 intervals (5 tick
    // labels), expands immediately when data leaves the range, but
    // shrinks/recentres at most every 30 s so the axis does not jitter
    // while temperature wobbles around a step boundary.
    float mn=1e9,mx=-1e9;
    if(pm){
      for(int i=0;i<chartProfN;i++){ if(chartProfV[i]<mn) mn=chartProfV[i]; if(chartProfV[i]>mx) mx=chartProfV[i]; }
      for(int i=0;i<120;i++) if(pvVals[i]!=LV_CHART_POINT_NONE){ float v=(float)pvVals[i];
        if(v<mn) mn=v; if(v>mx) mx=v; }
    } else {
      for(int i=0;i<120;i++){ int idx=chartRingIdx(edge,i); float v=S.history[idx];
        if(!isnan(v)){ mn=min(mn,v); mx=max(mx,v); }
        float sv=S.spHistory[idx];
        if(!isnan(sv)){ mn=min(mn,sv); mx=max(mx,sv); } }
      if(mn>mx){ mn=mx=programEffectiveSp(); }
      mn=min(mn,programEffectiveSp()); mx=max(mx,programEffectiveSp());
    }
    if(mn>mx){ float v=programEffectiveSp(); mn=v-2; mx=v+2; }
    float margin=max(2.0f,(mx-mn)*0.05f); mn-=margin; mx+=margin;
    // step: whole degrees when zoomed in, multiples of 5 when wide;
    // axis anchored to a multiple of 5 so labels stay round numbers
    // without the waste of a pure 1/2/5 ladder (60..200 -> 50..210).
    float raw=(mx-mn)/4;
    float step=raw<=5?ceilf(raw):ceilf(raw/5)*5;
    float tMn,tMx;
    for(;;){ tMn=step>=20?floorf(mn/10)*10:step>=10?floorf(mn/5)*5:floorf(mn/step)*step; tMx=tMn+4*step;
      if(tMx>=mx) break; step+=step>=10?5:1; }
    static float curMn=0,curMx=120; static uint32_t lastRangeTick=0;
    static bool rangeInit=false; static uint32_t lastViewSig=0xFFFFFFFFu;
    uint32_t viewSig=pm?progChartSig():(0xA5u^(chartPan?((uint32_t)(chartPanEdge+1)*2654435761u):0u)); // view/edits/pan re-fit the axis immediately
    bool viewChanged=viewSig!=lastViewSig; lastViewSig=viewSig;
    bool outside=!rangeInit||viewChanged||mn<curMn||mx>curMx;
    if(outside || ((tMn!=curMn||tMx!=curMx)&&lv_tick_elaps(lastRangeTick)>30000)){
      curMn=tMn; curMx=tMx; rangeInit=true; lastRangeTick=lv_tick_get();
      gChartMn=(int32_t)curMn; gChartMx=(int32_t)curMx;
      lv_chart_set_range(chart,LV_CHART_AXIS_PRIMARY_Y,(int32_t)curMn,(int32_t)curMx);
      for(int i=0;i<5;i++){ char yb[16];
        snprintf(yb,sizeof yb,"%.0f",curMx-i*step);
        if(lblYAxis[i]) setTextIfChanged(lblYAxis[i],yb); }
    }
    if(pm){
      for(int i=0;i<120;i++){
        lv_chart_set_value_by_id(chart,serPv,i,pvVals[i]);
        lv_chart_set_value_by_id(chart,serSp,i,LV_CHART_POINT_NONE);
      }
    } else {
      for(int i=0;i<120;i++){
        int idx=chartRingIdx(edge,i);
        float v=S.history[idx];
        lv_chart_set_value_by_id(chart,serPv,i,isnan(v)?LV_CHART_POINT_NONE:(int32_t)lroundf(v));
        { float sv=S.spHistory[idx];
          lv_chart_set_value_by_id(chart,serSp,i,isnan(sv)?LV_CHART_POINT_NONE:(int32_t)lroundf(sv)); }
      }
    }
    lv_chart_refresh(chart);
  }
}
void uiTick(){
  // v31: scroll watchdog REMOVED. Official LVGL scroll/snap examples
  // have no watchdog, no residual-offset forcing, no re-snap loop --
  // the v22-v30 watchdog/snap hacks were compensating for our custom
  // pad_all=0 + border container, which v31 replaced with the
  // official padded container. Resting alignment is LVGL snap's job.
  // v21: tmp->P sync only when the tmp changed locally since last tick.
  // Previously every tick forced tmp into P, silently reverting any
  // Modbus write to brightness/baud/format/sound/etc within 250 ms.
  static int32_t pBright,pScale,pSlaveBaud,pAcqBaud;
  static int pOver,pAlarmCoil,pSound,pBeep,pFmt,pCool;
  static bool tmpInit=false;
  if(!tmpInit){ tmpInit=true; // seed from current tmp: no boot-time rewrite
    pBright=g_brightTmp; pScale=g_scaleTmp?*g_scaleTmp:0;
    pSlaveBaud=g_slaveBaudTmp; pAcqBaud=g_acqBaudTmp;
    pOver=g_overCutTmp; pAlarmCoil=g_alarmCoilTmp; pSound=g_soundTmp; pBeep=g_alarmBeepTmp; pFmt=g_formatTmp; pCool=g_coolingTmp; }
  if(g_brightTmp!=pBright){ pBright=g_brightTmp;
    P.brightness=(uint8_t)constrain((int32_t)lroundf(g_brightTmp*255.0f/100.0f),16,255); paramsSave(); }
  else g_brightTmp=constrain((int32_t)lroundf(P.brightness*100.0f/255.0f),10,100), pBright=g_brightTmp;
  for(int i=0;i<nSteppers;i++) if(steppers[i].lbl) stepperRefresh(&steppers[i]);
  if(g_scaleTmp && *g_scaleTmp!=pScale){ pScale=*g_scaleTmp; P.acqScaleDiv=(int16_t)*g_scaleTmp; paramsSave(); }
  else if(g_scaleTmp){ *g_scaleTmp=P.acqScaleDiv; pScale=*g_scaleTmp; }
  if(g_autoTuneTmp){ P.autoTuneReq=true; g_autoTuneTmp=0; }
  if(g_overCutTmp!=pOver){ pOver=g_overCutTmp; P.overTempCut=g_overCutTmp!=0; paramsSave(); }
  else { g_overCutTmp=P.overTempCut?1:0; pOver=g_overCutTmp; }
  if(g_alarmCoilTmp!=pAlarmCoil){ pAlarmCoil=g_alarmCoilTmp; P.alarmCoil=g_alarmCoilTmp!=0; paramsSave(); }
  else { g_alarmCoilTmp=P.alarmCoil?1:0; pAlarmCoil=g_alarmCoilTmp; }
  if(g_coolingTmp!=pCool){ pCool=g_coolingTmp; P.coolingMode=g_coolingTmp!=0; paramsSave(); }
  else { g_coolingTmp=P.coolingMode?1:0; pCool=g_coolingTmp; }
  if(g_soundTmp!=pSound){ pSound=g_soundTmp; P.soundOn=g_soundTmp!=0; paramsSave(); }
  else { g_soundTmp=P.soundOn?1:0; pSound=g_soundTmp; }
  if(g_alarmBeepTmp!=pBeep){ pBeep=g_alarmBeepTmp; P.alarmBeep=g_alarmBeepTmp!=0; paramsSave(); }
  else { g_alarmBeepTmp=P.alarmBeep?1:0; pBeep=g_alarmBeepTmp; }
  if(g_formatTmp!=pFmt){ pFmt=g_formatTmp; P.acqFormat=g_formatTmp;
    P.acqDataType=g_formatTmp==3?2:(g_formatTmp==4?1:0);
    P.acqScaleDiv=g_formatTmp==1?100:(g_formatTmp==2||g_formatTmp==3?1:10);
    if(g_scaleTmp){ *g_scaleTmp=P.acqScaleDiv; pScale=*g_scaleTmp; } paramsSave(); }
  else { g_formatTmp=P.acqFormat; pFmt=g_formatTmp; }
  if(g_ioFuncTmpPtr){ static int pIoF=-1;
    if(pIoF<0) pIoF=*g_ioFuncTmpPtr;
    if(*g_ioFuncTmpPtr!=pIoF){ pIoF=*g_ioFuncTmpPtr;
      P.ioFunc=pIoF==1?6:pIoF==2?15:5; paramsSave(); }
    else { *g_ioFuncTmpPtr=P.ioFunc==6?1:P.ioFunc==15?2:0; pIoF=*g_ioFuncTmpPtr; } }
  { static const uint32_t bauds[5]={9600,19200,38400,57600,115200};
    if(g_slaveBaudTmp!=pSlaveBaud){ pSlaveBaud=g_slaveBaudTmp; P.slaveBaud=bauds[constrain(g_slaveBaudTmp,0,4)]; paramsSave(); }
    else { g_slaveBaudTmp=P.slaveBaud==19200?1:P.slaveBaud==38400?2:P.slaveBaud==57600?3:P.slaveBaud==115200?4:0; pSlaveBaud=g_slaveBaudTmp; }
    if(g_acqBaudTmp!=pAcqBaud){ pAcqBaud=g_acqBaudTmp; P.acqBaud=bauds[constrain(g_acqBaudTmp,0,4)]; paramsSave(); }
    else { g_acqBaudTmp=P.acqBaud==19200?1:P.acqBaud==38400?2:P.acqBaud==57600?3:P.acqBaud==115200?4:0; pAcqBaud=g_acqBaudTmp; } }
  // v34 timer mode switch (定时模式 row): tmp -> P.timerEnable; turning off
  // cancels any running countdown and closes the timer screen
  { static int pTEn=-1;
    if(pTEn<0) pTEn=g_timerEnTmp;
    if(g_timerEnTmp!=pTEn){ pTEn=g_timerEnTmp; P.timerEnable=g_timerEnTmp!=0; paramsSave();
      if(!P.timerEnable){ S.timerSetReq=0; if(timerOv) lv_obj_add_flag(timerOv,LV_OBJ_FLAG_HIDDEN); } }
    else { g_timerEnTmp=P.timerEnable?1:0; pTEn=g_timerEnTmp; } }
  // r4 program master switch sync (settings row <-> PG.enabled, also
  // picks up Web/Modbus flips); disabling stops a running program
  { static int pPEn=-1;
    if(pPEn<0) pPEn=g_progEnTmp;
    if(g_progEnTmp!=pPEn){ pPEn=g_progEnTmp; programSetEnabled(g_progEnTmp!=0); }
    else { g_progEnTmp=PG.enabled?1:0; pPEn=g_progEnTmp; } }
  // r17 WiFi master switch sync: instant effect via netSetEnabled
  { static int pWEn=-1;
    if(pWEn<0) pWEn=g_wifiEnTmp;
    if(g_wifiEnTmp!=pWEn){ pWEn=g_wifiEnTmp; netSetEnabled(g_wifiEnTmp!=0); }
    else { g_wifiEnTmp=P.wifiEnable?1:0; pWEn=g_wifiEnTmp; } }
  if(!PG.enabled && curPage==2) showPage(0); // entry gone: leave program page
  progUiTick();
  // screen sleep by inactivity; a fault wakes the panel so the alarm
  // modal is actually seen instead of glowing behind a dark screen
  static bool wasFault=false;
  bool faultNow=(S.faultCode!=0||S.alarmAny);
  if(faultNow && !wasFault) lv_display_trigger_activity(nullptr);
  wasFault=faultNow;
  if(P.sleepMin && !faultNow && lv_display_get_inactive_time(nullptr)>(uint32_t)P.sleepMin*60000)
    displaySetBrightness(0);
  else displaySetBrightness(P.brightness);
  char buf[192];
  // PV display smoothing (exponential, ~1s time constant at 4Hz refresh)
  if(!S.sensorOk) pvShown=NAN; // v21: no stale temperature during fault; r5: IO-offline alone keeps PV visible
  else if(!isnan(S.pv)) pvShown=isnan(pvShown)?S.pv:pvShown+(S.pv-pvShown)*0.25f;
  // v34: home-page widgets are only updated while page 0 is visible.
  // On other pages the old unconditional updates invalidated hidden
  // widgets (bar animations / changing labels) and forced ~45 fps small
  // frames (4-6 ms lv + 15 ms full push) for nothing.
  if(curPage==0){
  if(isnan(pvShown)) setTextIfChanged(lblPv,"--.-"); // unconditional set invalidated the card at 4 Hz during faults
  else { snprintf(buf,sizeof buf,"%.1f",pvShown); setTextIfChanged(lblPv,buf); }
  setTextColorIfChanged(lblPv,!S.sensorOk?RED:TXT);
  snprintf(buf,sizeof buf,"%.1f",programEffectiveSp()); setTextIfChanged(lblSp,buf);
  // progress across the alarm band (works for negative SP and cooling too)
  float span=P.alarmHi-P.alarmLo;
  float prog = (span>0&&!isnan(pvShown))? constrain((pvShown-P.alarmLo)/span*100,0,100):0;
  { static int32_t lastProg=-1; if((int32_t)prog!=lastProg){ lastProg=(int32_t)prog;
    lv_bar_set_value(barProg,lastProg,LV_ANIM_OFF); } } // r12: instant, uiTick 4Hz already smooths PV
  if(programActive()){ uint32_t rs=S.progSegRemainSec;
    snprintf(buf,sizeof buf,"程序 配方%d 第%d段 %s%s 剩余 %lu:%02lu",S.progRecipe+1,S.progSeg+1,
      progTypeText(S.progSegType),S.progWaiting?" 等待到温":(S.progState==2?" 已暂停":""),
      (unsigned long)(rs/3600),(unsigned long)((rs/60)%60)); }
  else if(!S.sensorOk) snprintf(buf,sizeof buf,"传感器故障 · 检查采集模块");
  else if(S.ioFault) snprintf(buf,sizeof buf,"IO模块离线 · 已关加热");
  else if(fabsf(S.pv-P.setpoint)<1) snprintf(buf,sizeof buf,"已稳定在设定温度附近");
  else snprintf(buf,sizeof buf,"%s · 还差 %.1f°C",
        S.pv<P.setpoint?"升温中":"降温中",fabsf(S.pv-P.setpoint));
  setTextIfChanged(lblDelta,buf);
  // v34 timer entry on the home header: only when 定时模式 is on; shows
  // "定时停止 HH:MM" while the countdown runs (says what will happen),
  // plain "定时停止" otherwise.
  { static bool tShown=false; bool want=P.timerEnable;
    if(want){ uint32_t sec=S.timerSecShown; char tb[32];
      if(sec>=3600) snprintf(tb,sizeof tb,"定时停止 %lu:%02lu:%02lu",(unsigned long)(sec/3600),(unsigned long)((sec/60)%60),(unsigned long)(sec%60));
      else if(sec>0) snprintf(tb,sizeof tb,"定时停止 %02lu:%02lu",(unsigned long)(sec/60),(unsigned long)(sec%60));
      else snprintf(tb,sizeof tb,"定时停止");
      lv_obj_t*tl=lv_obj_get_child(lblHomeTimer,0);
      setTextIfChanged(tl,tb);
      setTextColorIfChanged(tl,sec>0?PRIMARY:DIM); }
    if(want!=tShown){ tShown=want; if(want) lv_obj_clear_flag(lblHomeTimer,LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(lblHomeTimer,LV_OBJ_FLAG_HIDDEN); } }
  // r4 home program entry: visible only while the program switch is on
  { static bool pShown=false; bool want=PG.enabled;
    if(want){ lv_obj_t*pl=lv_obj_get_child(lblHomeProg,0);
      setTextColorIfChanged(pl,programActive()?PRIMARY:DIM); }
    if(want!=pShown){ pShown=want; if(want) lv_obj_clear_flag(lblHomeProg,LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(lblHomeProg,LV_OBJ_FLAG_HIDDEN); } }
  snprintf(buf,sizeof buf,"%.0f",S.output); setTextIfChanged(lblOut,buf);
  { static int32_t lastOut=-1; int32_t ov=(int32_t)lroundf(constrain(S.output,0,100));
    if(ov!=lastOut){ lastOut=ov; lv_bar_set_value(barOut,ov,LV_ANIM_OFF); } } // r12: instant
  setTextIfChanged(lblHeat,(S.alarmAny||S.faultCode)?"报警":(S.outOn?(P.coolingMode?"制冷中":"加热中"):(P.runEnable?"运行中":"已停止")));
  setTextColorIfChanged(lblHeat,(S.alarmAny||S.faultCode)?RED:(S.outOn?ORANGE:DIM));
  // v34 heater-element status dot (PV card header): orange while the heater
  // relay/SSR is actually energised (follows the 5 s PWM pulses), grey otherwise
  { static int8_t dotOn=-1; int8_t d=S.outOn?1:0;
    if(heatDot && d!=dotOn){ dotOn=d; lv_obj_set_style_bg_color(heatDot,d?ORANGE:LINE,0); } }
  }
  // alarm: centred modal pops on a new fault; after 确认 the dialog
  // closes but the home hint bar stays until the fault clears. A
  // different fault re-pops the modal. First 5 s after boot only the
  // hint bar shows (acquisition link is still coming up).
  if(S.faultCode!=0 || S.alarmHi || S.alarmLo){
    const char*title = S.faultCode==1?"采集模块离线":
                       S.faultCode==2?"传感器断线":
                       S.faultCode==3?"IO模块离线":
                       S.alarmHi?"温度超上限":"温度低于下限";
    const char*msg = (S.faultCode==1||S.faultCode==3)?"已自动关加热\n请检查供电与485接线":
                     S.faultCode==2?"已自动关加热\n请检查PT100接线":
                     "请检查加热与设定温度";
    char key[96]; snprintf(key,sizeof key,"%s|%s",title,msg);
    strncpy(curFaultMsg,key,sizeof(curFaultMsg)-1);
    curFaultMask=(S.sensorFault?1:0)|(S.ioFault?2:0)|(S.alarmHi?4:0)|(S.alarmLo?8:0);
    bool unacked=(curFaultMask & ~ackedFaultMask)!=0; // r13: new fault bit only
    char hint[64]; snprintf(hint,sizeof hint,"⚠ %s",title);
    setTextIfChanged(lblFault,hint);
    const char*shortT = S.faultCode==1?"⚠ 采集离线":
                        S.faultCode==2?"⚠ 传感器断线":
                        S.faultCode==3?"⚠ IO离线":
                        S.alarmHi?"⚠ 温度超上限":"⚠ 温度低于下限";
    for(int i=0;i<6;i++) if(warnPills[i]){
      setTextIfChanged(warnLbls[i],shortT);
      lv_obj_clear_flag(warnPills[i],LV_OBJ_FLAG_HIDDEN);
    }
    // v18 alarm beep: repeat every 3 s while the fault is unacked
    // (same grace/ack rules as the modal); 确认 silences it
    { static uint32_t lastBeep=0;
      if(unacked && S.uptimeSec>=8 &&
         lv_tick_elaps(lastBeep)>=3000){ lastBeep=lv_tick_get(); audioAlarm(); } }
    if(!alarmModalShown && unacked && S.uptimeSec>=8){
      setTextIfChanged(lblAlarmModalTitle,title);
      setTextIfChanged(lblAlarmModalBody,msg);
      lv_obj_clear_flag(alarmModal,LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(alarmModal);
      animIn(alarmBox); // v34: dialog slides up into place
      alarmModalShown=true;
    }
    // v14: title-bar pill is the persistent warning; bottom banner retired
    lv_obj_add_flag(faultBanner,LV_OBJ_FLAG_HIDDEN);
  }else{
    // r5: keep the ack for 10 s after the fault clears -- a flaky
    // 485 link flickering the fault used to re-pop the modal and
    // re-beep on every recovery despite the user confirming.
    static uint32_t faultClearTick=0;
    if(curFaultMsg[0]) faultClearTick=lv_tick_get();
    curFaultMsg[0]=0; curFaultMask=0;
    if(lv_tick_elaps(faultClearTick)>10000){ ackedFaultMsg[0]=0; ackedFaultMask=0; }
    alarmModalShown=false;
    lv_obj_add_flag(alarmModal,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(faultBanner,LV_OBJ_FLAG_HIDDEN);
    for(int i=0;i<6;i++) if(warnPills[i]) lv_obj_add_flag(warnPills[i],LV_OBJ_FLAG_HIDDEN);
  }
  if(curPage==5 && lblWifiState){ // v1.34: live WiFi status/IP rows
    setTextIfChanged(lblWifiState,netStatusText().c_str());
    // r17: while provisioning show the AP gateway to open in the browser,
    // even if STA is also connected (netIpText prefers the STA address)
    setTextIfChanged(lblWifiIp,netApActive()?"192.168.4.1":netIpText().c_str());
    if(lblWifiProv) setTextIfChanged(lblWifiProv,netProvisioning()?"取消WiFi配网":"WiFi配网");
    if(lblWifiAp){ char ab[64];
      if(netApActive()) snprintf(ab,sizeof ab,"%s / 12345678",netApName().c_str());
      else snprintf(ab,sizeof ab,"--");
      setTextIfChanged(lblWifiAp,ab); }
  }
  // engineering mode auto-hide after 5 minutes
  if(engMode && lv_tick_elaps(engEnterTick)>5*60*1000) setEngMode(false);
  // alarm history log (kept on alarm page)
  static uint8_t lastFault=0xFF; static bool lastAlarm=false; // 0xFF=first tick, sync only
  static char hist[512]=""; 
  if(lastFault==0xFF){ lastFault=S.faultCode; lastAlarm=S.alarmAny; }
  else if(S.faultCode!=lastFault || S.alarmAny!=lastAlarm){
    char line[96];
    snprintf(line,sizeof line,"[%lu分] %s\n",(unsigned long)(S.uptimeSec/60),
      S.faultCode==1?"采集模块离线":S.faultCode==2?"传感器断线":
      S.faultCode==3?"IO模块离线":S.alarmAny?"报警触发":"故障恢复");
    if(strlen(hist)+strlen(line)>=sizeof(hist)){ // drop oldest line, keep logging
      char*nl=strchr(hist,'\n'); if(nl) memmove(hist,nl+1,strlen(nl+1)+1);
    }
    strncat(hist,line,sizeof(hist)-strlen(hist)-1);
    lastFault=S.faultCode; lastAlarm=S.alarmAny;
    extern char* g_alarmHist; g_alarmHist=hist;
  }
  setTextIfChanged(lblStatus,(S.alarmAny||S.faultCode)?"● 报警":(S.outOn?(P.coolingMode?"● 制冷中":"● 加热中"):(P.runEnable?"● 运行中":"● 已停止")));
  // v34 fix: stopped state used to fall through to GREEN (same as 运行中);
  // alarm=RED, heating=ORANGE, running=GREEN, stopped=DIM grey
  setTextColorIfChanged(lblStatus,(S.alarmAny||S.faultCode)?RED:(S.outOn?ORANGE:(P.runEnable?GREEN:DIM)));
  setTextIfChanged(lblAlarmState,(S.alarmAny||S.faultCode)?"● 报警":"● 无报警");
  setTextColorIfChanged(lblAlarmState,(S.alarmAny||S.faultCode)?RED:GREEN);
  if(curPage==4){ // alarm detail text only matters while the alarm page is visible
    snprintf(buf,sizeof buf,
      "传感器：%s\n报警上限：%.0f ℃%s\n报警下限：%.0f ℃%s\n\n故障时自动关加热。",
      !S.sensorOk?"故障":"无故障",P.alarmHi,S.alarmHi?"（已触发）":"",
      P.alarmLo,S.alarmLo?"（已触发）":"");
    char full[768]; snprintf(full,sizeof full,"%s\n\n故障记录\n%s",buf,g_alarmHist?g_alarmHist:"(无)");
    setTextIfChanged(lblAlarmDetail,full);
  }
  if(lblChartNow && curPage==1){ char cb[64];
    if(chartPan && !chartProgOverlay){ // browsing history: show how far back + tap hint
      int32_t live=((int32_t)S.histHead-2+State::HIST_N)%State::HIST_N;
      int sec=(((live-chartPanEdge+State::HIST_N)%State::HIST_N))*5;
      if(sec>=3600) snprintf(cb,sizeof cb,"前 %d:%02d:%02d · 点触曲线到当前",sec/3600,(sec/60)%60,sec%60);
      else snprintf(cb,sizeof cb,"前 %d:%02d · 点触曲线到当前",sec/60,sec%60);
    }
    else if(isnan(S.pv)) snprintf(cb,sizeof cb,"设定 %.1f ℃",programEffectiveSp());
    else snprintf(cb,sizeof cb,"当前 %.1f ℃ · 设定 %.1f ℃",S.pv,programEffectiveSp());
    setTextIfChanged(lblChartNow,cb); }
  chartUiTick();
  otaUiTick();
}
