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
  float history[240];               // 240 pts, 1/5s = 20 min; NAN = no sample (0C is valid)
  State(){ for(int i=0;i<240;i++) history[i]=NAN; }
  volatile uint16_t histHead = 0;
  // v34 stop timer: remaining minutes for UI/Modbus, and a set request
  // (UI/Modbus write N minutes -> controlTick arms the countdown; 0 cancels)
  volatile uint16_t timerMinShown = 0;
  volatile uint32_t timerSecShown = 0; // v34 remaining seconds (home countdown shows seconds)
  volatile int16_t  timerSetReq = -1;
};
extern State S;
