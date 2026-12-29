#pragma once
#include <Arduino.h>
// Shared runtime state (written by control/acquisition tasks, read by UI + Modbus slave)
struct State {
  volatile float pv = NAN;          // process value degC (after offset)
  volatile float pvRaw = NAN;       // raw degC from acquisition module
  volatile int16_t pvRawReg = 0;    // raw register value
  volatile bool  sensorOk = false;  // acquisition link healthy
  volatile bool  sensorFault = true;// timeout / open-circuit / out of range
  volatile uint32_t acqOkCnt = 0, acqErrCnt = 0;
  volatile uint32_t lastAcqOkMs = 0;
  volatile float output = 0;        // PID output %
  volatile bool  outOn = false;     // SSR currently energised (time-proportioning)
  volatile bool  alarmHi=false, alarmLo=false, devAlarm=false, alarmAny=false;
  volatile bool  autoTuning = false;
  volatile uint8_t faultCode = 1; // 0=none 1=acq offline 2=sensor open/range 3=IO module offline
  volatile bool ioFault = false;
  volatile uint32_t uptimeSec = 0;
  float history[240];
  float spHistory[240]; // effective setpoint history (program curve overlay)               // 240 pts, 1/5s = 20 min; NAN = no sample (0C is valid)
  float progHistory[240]; // program-timeline second at which each sample was taken (>=0 while a
                          // program runs/is paused, -1 otherwise) -- maps the PV curve onto the
                          // program curve page by stamp so past samples never move
  State(){ for(int i=0;i<240;i++){ history[i]=NAN; spHistory[i]=NAN; progHistory[i]=-1.0f; } }
  volatile uint16_t histHead = 0;
  // v34 stop timer: remaining minutes for UI/Modbus, and a set request
  // (UI/Modbus write N minutes -> controlTick arms the countdown; 0 cancels)
  volatile uint16_t timerMinShown = 0;
  volatile uint32_t timerSecShown = 0; // v34 remaining seconds (home countdown shows seconds)
  volatile int16_t  timerSetReq = -1;
  // program segments (ramp/soak): written by programTick in controlTick
  volatile uint8_t  progState = 0;   // 0 idle 1 run 2 pause 3 done
  volatile uint8_t  progRecipe = 0;  // 0..3
  volatile uint8_t  progSeg = 0;     // 0..15 current segment
  volatile float    progSp = 0;      // interpolated setpoint while active
  volatile uint32_t progSegRemainSec = 0;
  volatile uint32_t progTotalRemainSec = 0;
  volatile int8_t   progSegType = 0; // 1 ramp up 0 soak -1 ramp down
  volatile bool     progWaiting = false; // wait-band hold
  volatile bool     autoTuneCancelReq = false; // r7: coil1=0 / Web cancel
};
extern State S;
