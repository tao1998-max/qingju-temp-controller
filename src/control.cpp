#include "control.h"
#include "params.h"
#include "state.h"
#include "board.h"
#include "modbus_if.h"
#include "audio.h"
#include "program.h" // audioConfirm(): notify when the stop timer fires
#include <LGFX_ES3C35P.hpp> // lgfx::i2c: share touch bus (port1) safely

// ---- Output stage via PCA9555 I2C expander (expansion board) ----
// P0.0 = SSR drive, P0.1 = alarm relay, P0.2 = run lamp. Active high into
// optocoupler inputs on the expansion board (see README). If the expander is
// absent the controller still runs (outputs simply do nothing) - bench mode.
static bool expanderPresent = false;
static uint8_t expOut = 0;
// Expander shares the touch I2C bus (SDA38/SCL39). It must go through the
// same lgfx I2C1 driver as touch: Arduino Wire.begin(38,39) here used to
// re-route GPIO38/39 to I2C0, silently killing touch (getTouch never ACKs).
static bool expWriteReg(uint8_t reg, uint8_t v0, uint8_t v1){
  const uint8_t buf[3]={reg,v0,v1};
  return lgfx::i2c::transactionWrite(1, board::IOEXP_ADDR, buf, 3, 400000).has_value();
}
static void expWrite(){
  if(!expanderPresent) return;
  expWriteReg(0x02, expOut, 0x00);
}
#ifndef OUTPUT_MODE
#define OUTPUT_MODE 3
#endif
// 3=485 IO module (default) 0=I2C expander 1=GPIO IO2/3 2=GPIO IO1
static void setOutputs(bool ssr, bool relay){
#if OUTPUT_MODE==3
  modbusWriteOutputs(ssr, relay && P.alarmCoil); // alarm coil optional (default off: never driven); queued on master bus, sent on change + heartbeat
#elif OUTPUT_MODE==1
  digitalWrite(board::OUT_HEATER_GPIO, ssr?HIGH:LOW);
  digitalWrite(board::OUT_ALARM_GPIO, relay?HIGH:LOW);
#elif OUTPUT_MODE==2
  digitalWrite(board::OUT_HEATER_GPIO_ALT, ssr?HIGH:LOW);
  expOut = (relay?0x02:0) | (P.runEnable?0x04:0); expWrite();
#else
  // I2C expander: write only on change. I2C transaction ~0.1ms at 400kHz,
  // negligible vs 2-10 s time-proportioning cycle; SSR zero-cross switching
  // does not need fast PWM. Do NOT use this path for kHz PWM.
  uint8_t v = (ssr?0x01:0) | (relay?0x02:0) | (P.runEnable?0x04:0);
  if(v != expOut){ expOut = v; expWrite(); }
#endif
  S.outOn = ssr;
}

void controlInit(){
#if OUTPUT_MODE==0 || OUTPUT_MODE==2
  // Only probe the expander when this build actually uses it (default
  // OUTPUT_MODE=3 drives outputs via the 485 IO module, no I2C needed).
  expanderPresent = expWriteReg(0x06, 0xF8, 0xFF); // P0.0-2 outputs; ACK = present
  if(expanderPresent) setOutputs(false,false);
#endif
#if OUTPUT_MODE==1
  pinMode(board::OUT_HEATER_GPIO, OUTPUT); digitalWrite(board::OUT_HEATER_GPIO, LOW);
  pinMode(board::OUT_ALARM_GPIO, OUTPUT); digitalWrite(board::OUT_ALARM_GPIO, LOW);
#elif OUTPUT_MODE==2
  pinMode(board::OUT_HEATER_GPIO_ALT, OUTPUT); digitalWrite(board::OUT_HEATER_GPIO_ALT, LOW);
#else
  pinMode(board::AMP_EN, OUTPUT); digitalWrite(board::AMP_EN, HIGH); // amp off
#endif
}

// ---- PID (positional, derivative on PV, anti-windup by clamping) ----
static float integral = 0, prevPv = NAN, dPvFilt = 0;
static uint32_t stopTimerEnd = 0; // v34 stop-timer deadline in millis (0 = inactive)
static float pidCompute(float pv, float dt){
  float sp = programEffectiveSp(); // program SP while ramp/soak runs
  float err = P.coolingMode ? (pv - sp) : (sp - pv);
  // derivative on PV (no setpoint kick), low-pass filtered: raw dPv at
  // 100 ms tick with 0.1 C sensor resolution is mostly quantization noise
  float dPvRaw = isnan(prevPv) ? 0 : (pv - prevPv) / dt;
  prevPv = pv;
  dPvFilt += 0.25f * (dPvRaw - dPvFilt);
  float pTerm = P.kp * err;
  float dTerm = (P.coolingMode ? 1 : -1) * P.kd * dPvFilt;
  float outUnsat = pTerm + integral + dTerm;
  float out = constrain(outUnsat, P.outMin, P.outMax);
  // conditional integration anti-windup + back-calculation pull
  if(out == outUnsat || (out >= P.outMax && err < 0) || (out <= P.outMin && err > 0))
    integral += P.ki * err * dt;
  integral += 0.1f * (out - outUnsat);
  integral = constrain(integral, -20.0f, 120.0f);
  return out;
}
// Bumpless transfer: preset integral so PID output starts at current output
static void pidBumpless(float pv){
  float sp = programEffectiveSp();
  float err = P.coolingMode ? (pv - sp) : (sp - pv);
  integral = constrain(S.output - P.kp * err, -20.0f, 120.0f);
  prevPv = pv; dPvFilt = 0;
}

// ---- Relay-feedback autotune (Astrom-Hagglund), simplified ----
static struct { bool active=false; int phase=0; float peakHi=-1e9, peakLo=1e9;
  uint32_t tCross=0, periodMs=0, tStart=0; int cycles=0; bool relayOn=false; } AT;
static void autoTuneAbort(){ AT.active=false; S.autoTuning=false; }
static void autoTuneTick(float pv){
  if(P.outMax < 5.0f){ P.autoTuneReq=false; return; } // relay too small to measure
  if(P.autoTuneReq && !AT.active){
    AT = {}; AT.active = true; S.autoTuning = true; P.autoTuneReq = false;
    AT.tStart = millis();
  }
  if(!AT.active) return;
  // safety: 20 min timeout, abort past absolute alarm limits
  if(millis() - AT.tStart > 20UL*60*1000) { autoTuneAbort(); return; }
  if(!P.coolingMode && pv >= P.alarmHi) { autoTuneAbort(); return; }
  if(P.coolingMode && pv <= P.alarmLo) { autoTuneAbort(); return; }
  float hyst = 0.5f;
  bool wantOn = P.coolingMode ? (pv > P.setpoint + hyst) : (pv < P.setpoint - hyst);
  bool wantOff= P.coolingMode ? (pv < P.setpoint - hyst) : (pv > P.setpoint + hyst);
  AT.peakHi = max(AT.peakHi, pv); AT.peakLo = min(AT.peakLo, pv);
  if(wantOn && !AT.relayOn){
    AT.relayOn = true;
    uint32_t now = millis();
    if(AT.tCross) { AT.periodMs = now - AT.tCross; AT.cycles++; }
    AT.tCross = now;
    if(AT.cycles >= 3){ // finish: Ziegler-Nichols from Ku, Pu
      float amp = (AT.peakHi - AT.peakLo) / 2.0f;
      float Pu = AT.periodMs / 1000.0f;
      if(amp > 0.1f && Pu > 2.0f && Pu < 3600.0f){
        float Ku = 4.0f * (P.outMax/2.0f) / (3.14159f * amp); // r7: relay swings 0..outMax, amplitude is outMax/2 (was fixed 50: Ku 5x too high at outMax=20)
        // clamp results: a bad tune must not leave unusable gains behind
        P.kp = constrain(0.6f * Ku, 0.1f, 200.0f);
        P.ki = constrain(P.kp / (0.5f * Pu), 0.001f, 10.0f);
        P.kd = constrain(P.kp * 0.125f * Pu, 0.0f, 500.0f);
        paramsSave();
      }
      AT.active = false; S.autoTuning = false;
      pidBumpless(pv);
    }
    AT.peakHi = -1e9; AT.peakLo = 1e9; // per-cycle peaks
  }
  if(wantOff) AT.relayOn = false;
  S.output = AT.relayOn ? P.outMax : 0.0f;
}

void controlTick(){
  static uint32_t last = 0;
  uint32_t now = millis();
  float dt = last ? constrain((now - last) / 1000.0f, 0.02f, 1.0f) : 0.1f; // v21: clamp stall dt, no integral jump
  last = now;
  S.uptimeSec = now / 1000;
  // v34 stop timer (gated by 定时模式 P.timerEnable): S.timerSetReq (UI / Modbus)
  // arms or cancels the countdown; on expiry the controller stops (same as
  // pressing stop: heater off, status stopped) and plays the confirm chime.
  // Not persisted: power cycle cancels.
  if(!P.timerEnable){
    S.timerSetReq=-1; stopTimerEnd=0; S.timerMinShown=0; S.timerSecShown=0;
  } else {
    if(S.timerSetReq>=0){
      uint16_t m=(uint16_t)S.timerSetReq; S.timerSetReq=-1;
      stopTimerEnd = m ? now + (uint32_t)m*60000UL : 0;
    }
    if(stopTimerEnd){
      int32_t left=(int32_t)(stopTimerEnd-now);
      if(left<=0){
        stopTimerEnd=0; S.timerMinShown=0; S.timerSecShown=0;
        if(programActive()) programRequest(PROG_CMD_STOP, -1); // stop timer stops the program too, not just the heater
        if(P.runEnable){ P.runEnable=false; paramsSaveNow(); audioConfirm(); } // immediate: power cut must not resurrect heating after timer stop
      } else {
        S.timerMinShown=(uint16_t)((left+59999)/60000);
        S.timerSecShown=(uint32_t)((left+999)/1000);
      }
    } else { S.timerMinShown=0; S.timerSecShown=0; }
  }

  bool pvValid = S.sensorOk && !isnan(S.pv);
  programTick(dt, S.pv, pvValid && !S.ioFault); // ramp/soak engine -> S.progSp (clock freezes on sensor/IO fault)
  // Alarms (absolute + sensor/IO fault); v34: deviation alarm removed
  // 0.5 C hysteresis: PV hovering on the limit used to flap the
  // alarm relay, modal popup, beeper and history log every sample.
  S.alarmHi = pvValid && (S.alarmHi ? S.pv > P.alarmHi - 0.5f : S.pv >= P.alarmHi);
  S.alarmLo = pvValid && (S.alarmLo ? S.pv < P.alarmLo + 0.5f : S.pv <= P.alarmLo);
  S.devAlarm = false; // deprecated (deviation alarm removed); kept for status-bit compat
  S.alarmAny = S.alarmHi || S.alarmLo || S.sensorFault || S.ioFault; // v21: IO offline is an alarm too (LED/coil16)

  if(!P.runEnable || !pvValid || S.ioFault){ // IO offline: output cannot execute, do not wind up
    P.autoTuneReq = false; // a tune requested while stopped/faulted must not fire on the next start
    S.output = 0; integral = 0; prevPv = NAN;
    setOutputs(false, S.alarmAny);
    if(AT.active){ AT.active=false; S.autoTuning=false; }
    return;
  }
  // v12 product simplification: fixed PID control, no manual/on-off
  // modes for the end user. Autotune (engineering mode only) still
  // overrides output while running, with bumpless return to PID.
  if(S.autoTuneCancelReq){ S.autoTuneCancelReq=false; P.autoTuneReq=false;
    if(AT.active){ autoTuneAbort(); pidBumpless(S.pv); } }
  static bool prevCooling = P.coolingMode; // r7: mode flip = error sign flip; reset integral/derivative
  if(prevCooling != P.coolingMode){ prevCooling = P.coolingMode; integral=0; prevPv=NAN; dPvFilt=0;
    if(AT.active) autoTuneAbort(); }
  static bool prevTuning = false;
  if(prevTuning && !AT.active) pidBumpless(S.pv);
  prevTuning = AT.active;
  if(P.overTempCut && ((S.alarmHi && !P.coolingMode) || (S.alarmLo && P.coolingMode))){
    S.output=0; integral=0; prevPv=S.pv; dPvFilt=0; // r7: no derivative kick when the cut releases
    P.autoTuneReq=false; // queued tune must not fire when temperature falls back
    if(AT.active) autoTuneAbort();
  }
  else if(programActive()){
    // Autotune and program are mutually exclusive: drop a queued
    // request and abort a running tune, otherwise it would resume
    // unexpectedly when the program ends (stale peaks/period).
    if(P.autoTuneReq) P.autoTuneReq=false;
    if(AT.active) autoTuneAbort();
    S.output = pidCompute(S.pv, dt);
  }
  else if(AT.active || P.autoTuneReq) autoTuneTick(S.pv);
  else S.output = pidCompute(S.pv, dt);

  // Time-proportioning with minimum pulse width (250 ms): shorter pulses
  // cannot survive Modbus write latency / SSR zero-cross and just wear the
  // IO module relay. Error-diffusion accumulator preserves average duty:
  // a 1% demand on a 4 s cycle becomes one 250 ms pulse every ~6 cycles.
  uint32_t cycMs = (uint32_t)constrain(P.cycleSec,2,60) * 1000;
  static uint32_t curCycle = 0xFFFFFFFF, pulseMs = 0;
  static float carryMs = 0;
  uint32_t cycIdx = now / cycMs;
  static float latchedOut = 0;
  if(cycIdx != curCycle){
    curCycle = cycIdx; latchedOut = S.output;
    float wantMs = cycMs * constrain(S.output,0,100) / 100.0f + carryMs;
    if(wantMs >= cycMs - 250) { pulseMs = cycMs; carryMs = wantMs - cycMs; }
    else if(wantMs >= 250)    { pulseMs = (uint32_t)wantMs; carryMs = 0; }
    else                      { pulseMs = 0; carryMs = wantMs; }
    if(carryMs > cycMs) carryMs = cycMs;
    if(carryMs < -250) carryMs = -250;
  }
  // v21 SAFETY: pulseMs is latched at cycle start; if output was forced
  // to 0 mid-cycle (over-temp cut, autotune relay off, PID saturated low)
  // the heater must stop NOW, not at pulse/cycle end (up to 60 s late).
  // r7: a partial drop shrinks the latched pulse to the new demand (still
  // stops immediately if the phase already passed the shorter pulse).
  // v38 fix: truncating at the current phase on ANY >1% dip turned a
  // saturated PID (100% with 97..100 wobble) into ~1 s pulses per 5 s
  // cycle, so the SSR duty collapsed and program ramps never tracked.
  if(S.output < latchedOut - 1.0f){
    float limMs = cycMs * constrain(S.output, 0, 100) / 100.0f;
    if(limMs < 0) limMs = 0;
    if(limMs < (float)pulseMs) pulseMs = (uint32_t)limMs;
  }
  bool ssr = S.output > 0 && (now % cycMs) < pulseMs;
  setOutputs(ssr, S.alarmAny);
}
