#include "program.h"
#include "params.h"
#include "state.h"
#include "audio.h"
#include <Preferences.h>

ProgStore PG;

// Checkpoint of a running program, written on transitions and every
// 30 s while running. On boot, if it says RUN/PAUSE and resume is
// enabled, the program continues from the same segment/elapsed.
struct ProgCheckpoint {
  uint32_t magic = 0x50524752; // 'PRGR'
  uint8_t  state = PROG_IDLE;
  uint8_t  recipe = 0;
  uint8_t  seg = 0;
  uint8_t  pad = 0;
  uint32_t segElapsedSec = 0;
  float    segStartTemp = 0;
  float    startTemp = NAN; // program start temperature (seg 0 origin) for the curve preview
};
static ProgCheckpoint ckpt;
static bool ckptDirty = false;
static uint32_t ckptSavedAt = 0;

static float progStartTemp = NAN; // temperature the program started from (seg 0 origin)
static float segStartTemp = 0;   // SP at segment entry (interpolation origin)
static float segElapsed = 0;     // seconds inside current segment (float for dt)
static float waitElapsed = 0;    // r7: wait-band hold time, capped
static bool manualHold = false; // auto-paused by manual stop (runEnable off)
// r7: 4-deep command ring. A single slot lost commands when UI/Web/
// Modbus/timer issued two within one 100 ms control period (e.g.
// STOP swallowed by a following START).
static volatile int8_t cmdQ[4]; static volatile int8_t cmdQR[4];
static volatile uint8_t cmdHead=0, cmdTail=0;

static void defaultRecipes() {
  PG = ProgStore();
  // Recipe 1: a gentle example profile so the page is not empty.
  ProgRecipe& r = PG.recipes[0];
  r.segCount = 4;
  r.segs[0] = {60.0f, 30};   // ramp to 60 in 30 min
  r.segs[1] = {60.0f, 30};   // soak 60 for 30 min
  r.segs[2] = {100.0f, 30};  // ramp to 100 in 30 min
  r.segs[3] = {100.0f, 60};  // soak 100 for 60 min
  for (int i = 1; i < PROG_RECIPES; i++) {
    PG.recipes[i].segCount = 4;
    for (int k = 0; k < PROG_SEGS; k++) PG.recipes[i].segs[k] = {60.0f, 0};
  }
}
void programValidate() {
  if (PG.magic != 0x50524F47) defaultRecipes();
  PG.waitEnable=!!PG.waitEnable; PG.resumeEnable=!!PG.resumeEnable; PG.enabled=!!PG.enabled;
  PG.curRecipe = constrain(PG.curRecipe, 0, PROG_RECIPES - 1);
  PG.waitBand = constrain(isnan(PG.waitBand) ? 3.0f : PG.waitBand, 0.5f, 50.0f);
  for (auto& r : PG.recipes) {
    r.segCount = constrain(r.segCount, 1, PROG_SEGS);
    for (auto& s : r.segs) {
      if (isnan(s.target) || isinf(s.target)) s.target = 60.0f;
      s.target = constrain(s.target, -300.0f, 2000.0f);
      s.durMin = constrain(s.durMin, 0, 1439);
    }
  }
}
static void saveCheckpoint() {
  Preferences p; p.begin("prog", false);
  p.putBytes("run", &ckpt, sizeof(ckpt));
  p.end();
  ckptDirty = false; ckptSavedAt = millis();
}
void programSave() {
  programValidate();
  Preferences p; p.begin("prog", false);
  p.putBytes("store", &PG, sizeof(PG));
  p.end();
}
void programInit() {
  defaultRecipes();
  Preferences p; p.begin("prog", false);
  if (p.getBytesLength("store") == sizeof(PG)) p.getBytes("store", &PG, sizeof(PG));
  size_t ckLen = p.getBytesLength("run");
  // accept the old 16-byte checkpoint (no startTemp) so a program running
  // across a firmware update still resumes; startTemp stays NAN then
  bool haveCkpt = ckLen == sizeof(ckpt) || ckLen == sizeof(ckpt) - sizeof(float);
  if (haveCkpt) p.getBytes("run", &ckpt, ckLen);
  p.end();
  programValidate();
  S.progState = PROG_IDLE; S.progRecipe = PG.curRecipe; S.progSeg = 0;
  S.progSp = P.setpoint; S.progSegRemainSec = 0; S.progTotalRemainSec = 0;
  S.progWaiting = false; S.progSegType = 0;
  // Power-loss recovery: resume a program that was running/paused.
  bool ckptActive = haveCkpt && ckpt.magic == 0x50524752 &&
      (ckpt.state == PROG_RUN || ckpt.state == PROG_PAUSE);
  if (ckptActive && PG.enabled && PG.resumeEnable &&
      ckpt.recipe < PROG_RECIPES && ckpt.seg < PG.recipes[ckpt.recipe].segCount) {
    S.progRecipe = ckpt.recipe; S.progSeg = ckpt.seg;
    uint32_t durSec=(uint32_t)PG.recipes[ckpt.recipe].segs[ckpt.seg].durMin*60;
    segElapsed = (float)min(ckpt.segElapsedSec, durSec);
    segStartTemp = (isnan(ckpt.segStartTemp)||isinf(ckpt.segStartTemp))
        ? P.setpoint : constrain(ckpt.segStartTemp, P.spMin, P.spMax);
    progStartTemp = (isnan(ckpt.startTemp)||isinf(ckpt.startTemp))
        ? NAN : ckpt.startTemp;
    S.progState = ckpt.state;
    manualHold = ckpt.pad != 0; // was paused by manual stop: stay stopped
    if (!manualHold) P.runEnable = true;
    Serial.printf("program: resumed recipe %d seg %d at %lus after power loss\n",
                  ckpt.recipe + 1, ckpt.seg + 1, (unsigned long)ckpt.segElapsedSec);
  } else if (ckptActive) {
    // r7: resume disabled / checkpoint invalid must STOP, not fall
    // back to manual setpoint heating forever with the persisted
    // runEnable=true from program operation.
    P.runEnable = false; paramsSaveNow();
    Serial.println("program: checkpoint not resumed, output stays off");
  }
}
bool programActive() { return S.progState == PROG_RUN || S.progState == PROG_PAUSE; }
float programEffectiveSp() { return programActive() ? S.progSp : P.setpoint; }
int programTotalMin(int recipe) {
  recipe = constrain(recipe, 0, PROG_RECIPES - 1);
  int t = 0;
  for (int i = 0; i < PG.recipes[recipe].segCount; i++) t += PG.recipes[recipe].segs[i].durMin;
  return t;
}
float programSegStartTemp(int recipe, int seg) {
  // Profile geometry for preview: segment 0 starts at the manual
  // setpoint (preview assumption), later segments start where the
  // previous segment ended.
  if (seg <= 0) return P.setpoint;
  return PG.recipes[constrain(recipe,0,PROG_RECIPES-1)].segs[seg - 1].target;
}
void programRequest(int8_t cmd, int8_t recipe) {
  uint8_t n=(cmdHead+1)&3; if(n==cmdTail) return; // full: drop newest
  cmdQ[cmdHead]=cmd; cmdQR[cmdHead]=recipe; cmdHead=n;
}
void programSetEnabled(bool on) {
  if (PG.enabled == on) return;
  PG.enabled = on;
  programSave();
  if (!on && programActive()) programRequest(PROG_CMD_STOP, -1);
  Serial.printf("program: %s\n", on ? "enabled" : "disabled");
}
static void checkpointNow() {
  ckpt.state = S.progState; ckpt.recipe = S.progRecipe; ckpt.seg = S.progSeg;
  ckpt.segElapsedSec = (uint32_t)segElapsed; ckpt.segStartTemp = segStartTemp;
  ckpt.startTemp = progStartTemp;
  ckpt.pad = manualHold ? 1 : 0;
  ckptDirty = true;
}
static float clampSp(float v) { return constrain(v, P.spMin, P.spMax); }
static void enterSegment(int seg, float startTemp) {
  S.progSeg = (uint8_t)seg;
  segElapsed = 0; waitElapsed = 0;
  segStartTemp = startTemp;
  S.progWaiting = false;
  checkpointNow();
}
static void finishProgram() {
  S.progState = PROG_DONE;
  S.progSegRemainSec = 0; S.progTotalRemainSec = 0; S.progWaiting = false;
  P.runEnable = false;              // program end: output off (industry default)
  paramsSaveNow(); // immediate: a power cut inside the debounce window must not resurrect heating
  checkpointNow(); saveCheckpoint();
  audioConfirm();
  Serial.println("program: finished, output off");
}
static void startProgram(int recipe, float pv, bool pvValid) {
  recipe = constrain(recipe, 0, PROG_RECIPES - 1);
  PG.curRecipe = (uint8_t)recipe;
  S.progRecipe = (uint8_t)recipe;
  // first segment ramps from the current temperature (or manual SP
  // when the sensor is not up yet) -- no SP step, no overshoot kick
  float start = pvValid ? pv : P.setpoint;
  // skip leading zero-duration segments
  int seg = 0;
  while (seg < PG.recipes[recipe].segCount && PG.recipes[recipe].segs[seg].durMin == 0) seg++;
  if (seg >= PG.recipes[recipe].segCount) {
    // Empty recipe (all durations 00:00): refuse to start instead of
    // "finishing" instantly, which used to turn manual control off.
    S.progState = PROG_IDLE; S.progSegRemainSec = 0; S.progTotalRemainSec = 0;
    checkpointNow(); saveCheckpoint();
    Serial.println("program: start refused, recipe has no timed segments");
    return;
  }
  for (int i = 0; i < State::HIST_N; i++) S.progHistory[i] = -1.0f; // new run: drop previous run's curve samples
  S.progState = PROG_RUN;
  manualHold = false;
  progStartTemp = start;
  P.runEnable = true; paramsSaveNow();
  enterSegment(seg, start);
  saveCheckpoint();
  Serial.printf("program: start recipe %d (%d segs, %d min)\n",
                recipe + 1, PG.recipes[recipe].segCount, programTotalMin(recipe));
}
static void advanceSegment() {
  const ProgRecipe& r = PG.recipes[S.progRecipe];
  float prevTarget = clampSp(r.segs[S.progSeg].target);
  int seg = S.progSeg + 1;
  while (seg < r.segCount && r.segs[seg].durMin == 0) seg++;
  if (seg >= r.segCount) { finishProgram(); return; }
  enterSegment(seg, prevTarget); // continuity: start where last SP ended
  saveCheckpoint();
}
void programTick(float dt, float pv, bool pvValid) {
  // --- commands (UI / Web / Modbus) ---
  int8_t cmd = PROG_CMD_NONE; int8_t cmdRecipe = -1;
  if(cmdTail!=cmdHead){ cmd=cmdQ[cmdTail]; cmdRecipe=cmdQR[cmdTail]; cmdTail=(cmdTail+1)&3; }
  // r4 master switch off: no start, and a running program stops
  // (covers the switch being flipped via UI / Web / Modbus alike)
  if (!PG.enabled && programActive()) cmd = PROG_CMD_STOP;
  if (cmd == PROG_CMD_START && PG.enabled) startProgram(cmdRecipe >= 0 ? cmdRecipe : PG.curRecipe, pv, pvValid);
  else if (cmd == PROG_CMD_PAUSE && S.progState == PROG_RUN) {
    S.progState = PROG_PAUSE; checkpointNow(); saveCheckpoint();
  } else if (cmd == PROG_CMD_RESUME && S.progState == PROG_PAUSE) {
    S.progState = PROG_RUN; manualHold = false;
    P.runEnable = true; paramsSaveNow();
    checkpointNow(); saveCheckpoint();
  } else if (cmd == PROG_CMD_STOP && S.progState == PROG_DONE) {
    S.progState = PROG_IDLE; checkpointNow(); saveCheckpoint();
  } else if (cmd == PROG_CMD_STOP && programActive()) {
    S.progState = PROG_IDLE; S.progWaiting = false; manualHold = false;
    S.progSegRemainSec = 0; S.progTotalRemainSec = 0;
    checkpointNow(); saveCheckpoint();
    Serial.println("program: stopped, back to manual setpoint");
  } else if (cmd == PROG_CMD_SKIP && programActive()) {
    advanceSegment();
  }
  // Manual stop (home capsule / Web / Modbus run=0) pauses the program
  // instead of letting its clock run with the heater off; starting
  // again resumes it. A deliberate program-page pause is unaffected
  // (runEnable stays on while holding temperature).
  if (programActive() && !P.runEnable && S.progState == PROG_RUN) {
    S.progState = PROG_PAUSE; manualHold = true;
    paramsSaveNow(); // persist the manual stop itself, not just the pause
    checkpointNow(); saveCheckpoint();
    Serial.println("program: paused by manual stop");
  } else if (manualHold && S.progState == PROG_PAUSE && P.runEnable) {
    S.progState = PROG_RUN; manualHold = false;
    checkpointNow(); saveCheckpoint();
    Serial.println("program: resumed by manual start");
  }
  if (!programActive()) { S.progSp = P.setpoint; return; }
  // Recipe edited while running: segment count shrunk past the
  // current segment -> program is over, do not run off the table.
  if (S.progSeg >= PG.recipes[S.progRecipe].segCount) { finishProgram(); return; }

  const ProgRecipe& r = PG.recipes[S.progRecipe];
  const ProgSeg& s = r.segs[S.progSeg];
  float target = clampSp(s.target);
  float durSec = (float)s.durMin * 60.0f;

  if (S.progState == PROG_RUN && pvValid) {
    // Clock freezes while the sensor/IO link is down (heater is off
    // then anyway): the profile must not march on blind and finish
    // while the process never followed it.
    segElapsed += dt;
    if (durSec <= 0) { // current segment edited to 00:00 while running
      advanceSegment();
      if (!programActive()) return;
    } else if (segElapsed >= durSec) {
      // Guaranteed soak / wait band: hold SP at target until PV is
      // inside the band, then advance (temperature-priority switch).
      if (PG.waitEnable && pvValid && fabsf(pv - target) > PG.waitBand &&
          waitElapsed < max(1800.0f, durSec)) { // r7: cap the wait; PV that never enters the band must not hold the heater on forever
        segElapsed = durSec; waitElapsed += dt;
        S.progWaiting = true;
      } else {
        advanceSegment();
        if (!programActive()) return;
      }
    } else S.progWaiting = false;
  }
  // re-read after a possible advance
  const ProgSeg& cs = PG.recipes[S.progRecipe].segs[S.progSeg];
  float cTarget = clampSp(cs.target);
  float cDur = (float)cs.durMin * 60.0f;
  float ratio = cDur > 0 ? constrain(segElapsed / cDur, 0.0f, 1.0f) : 1.0f;
  S.progSp = segStartTemp + (cTarget - segStartTemp) * ratio;
  S.progSegType = cTarget > segStartTemp + 0.05f ? 1 : (cTarget < segStartTemp - 0.05f ? -1 : 0);
  uint32_t segRemain = cDur > segElapsed ? (uint32_t)(cDur - segElapsed) : 0;
  uint32_t total = segRemain;
  for (int i = S.progSeg + 1; i < PG.recipes[S.progRecipe].segCount; i++)
    total += (uint32_t)PG.recipes[S.progRecipe].segs[i].durMin * 60;
  S.progSegRemainSec = segRemain;
  S.progTotalRemainSec = total;
  // periodic checkpoint (30 s) for power-loss recovery; transitions
  // save immediately. 10 s meant ~8640 NVS writes/day of flash wear
  // for at most 20 s of extra resume accuracy.
  if (S.progState == PROG_RUN && millis() - ckptSavedAt > 30000) {
    checkpointNow(); saveCheckpoint();
  } else if (ckptDirty && millis() - ckptSavedAt > 2000) saveCheckpoint();
}
float programStartTemp() { return progStartTemp; }
float programElapsedSec() {
  if (S.progState == PROG_RUN || S.progState == PROG_PAUSE) {
    const ProgRecipe& r = PG.recipes[S.progRecipe];
    uint32_t t = 0;
    for (int i = 0; i < S.progSeg && i < r.segCount; i++) t += (uint32_t)r.segs[i].durMin * 60;
    if (S.progSeg < r.segCount) {
      uint32_t cd = (uint32_t)r.segs[S.progSeg].durMin * 60;
      t += (uint32_t)min(segElapsed, (float)cd);
    }
    return (float)t;
  }
  if (S.progState == PROG_DONE) return (float)programTotalMin(S.progRecipe) * 60.0f;
  return 0.0f;
}
