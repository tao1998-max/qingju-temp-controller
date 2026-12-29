#include "params.h"
#include <Preferences.h>
Params P;
static Preferences prefs;
static bool dirty = false;
static uint32_t dirtyAt = 0;
static float fclamp(float v,float lo,float hi,float def){
  if(isnan(v)||isinf(v)) return def;
  return v<lo?lo:v>hi?hi:v;
}
static uint32_t baudOk(uint32_t b){
  return (b==9600||b==19200||b==38400||b==57600||b==115200)?b:9600;
}
// Single source of truth for parameter ranges. Called after NVS load and
// before every NVS save, so a corrupted blob or a wild Modbus write can
// never put the controller into a crash state (e.g. cycleSec=0 -> div by 0).
void paramsValidate(){
  Params d;
  P.spMin=fclamp(P.spMin,-300,1999,d.spMin);
  P.spMax=fclamp(P.spMax,P.spMin+1,2000,d.spMax);
  P.setpoint=fclamp(P.setpoint,P.spMin,P.spMax,d.setpoint);
  P.kp=fclamp(P.kp,0,200,d.kp); P.ki=fclamp(P.ki,0,10,d.ki); P.kd=fclamp(P.kd,0,500,d.kd);
  P.outMin=fclamp(P.outMin,0,100,0); P.outMax=fclamp(P.outMax,P.outMin,100,100);
  P.cycleSec=constrain(P.cycleSec,2,60);
  P.alarmHi=fclamp(P.alarmHi,-100,900,d.alarmHi);
  P.alarmLo=fclamp(P.alarmLo,-100,900,d.alarmLo);
  P.devAlarm=fclamp(P.devAlarm,0,100,d.devAlarm);
  P.sensorOffset=fclamp(P.sensorOffset,-10,10,0);
  P.slaveId=constrain(P.slaveId,1,247); P.acqId=constrain(P.acqId,1,247);
  P.ioId=constrain(P.ioId,1,247);
  P.slaveBaud=baudOk(P.slaveBaud); P.acqBaud=baudOk(P.acqBaud);
  P.slaveParity=constrain(P.slaveParity,0,2); P.acqParity=constrain(P.acqParity,0,2);
  if(P.acqFunc!=3&&P.acqFunc!=4) P.acqFunc=3;
  if(P.acqScaleDiv<1||P.acqScaleDiv>1000) P.acqScaleDiv=10; // v21: UI/Modbus only allow 1..1000
  P.acqPollMs=constrain(P.acqPollMs,100,5000);
  P.acqTimeoutMs=constrain(P.acqTimeoutMs,50,5000);
  P.acqRetries=constrain(P.acqRetries,0,5);
  P.acqDataType=constrain(P.acqDataType,0,2);
  P.acqByteOrder=constrain(P.acqByteOrder,0,3);
  P.acqFormat=constrain(P.acqFormat,0,4);
  if(P.ioFunc!=5&&P.ioFunc!=6&&P.ioFunc!=15) P.ioFunc=5;
  P.brightness=constrain(P.brightness,16,255);
  P.controlMode=0; // v12: fixed PID, field kept for NVS/Modbus compat
  P.manualOut=fclamp(P.manualOut,0,100,0);
  P.filterK=fclamp(P.filterK,0.05f,1.0f,1.0f);
  P.sleepMin=constrain(P.sleepMin,0,120);
  P.volume=constrain(P.volume,0,100);
  // normalize every bool: a corrupted NVS byte (non 0/1) must not
  // participate in control decisions as a garbage truthy value
  P.soundOn=!!P.soundOn; P.alarmBeep=!!P.alarmBeep; P.timerEnable=!!P.timerEnable; P.wifiEnable=!!P.wifiEnable;
  P.alarmCoil=!!P.alarmCoil;
  P.runEnable=!!P.runEnable; P.coolingMode=!!P.coolingMode; P.overTempCut=!!P.overTempCut;
  if(P.alarmLo >= P.alarmHi) P.alarmLo = P.alarmHi - 1; // band must be ordered
  if(P.acqId == P.ioId) P.ioId = (P.acqId==247?246:P.acqId+1); // two slaves, one address = bus conflict
  if(P.ioCoilAddr == P.ioAlarmAddr) P.ioAlarmAddr = P.ioCoilAddr==65535?0:P.ioCoilAddr+1; // heater/alarm must not share a coil
  if(P.acqDataType==2 && P.acqRegAddr==65535) P.acqRegAddr=65534; // float32 reads 2 regs, no wrap
}
void paramsLoad(){
  // Open read-write: on first boot the namespace does not exist yet and a
  // read-only begin() fails with nvs_open NOT_FOUND. Seed defaults once.
  prefs.begin("tc", false);
  size_t stored = prefs.getBytesLength("p");
  if(stored == sizeof(Params)) prefs.getBytes("p", &P, sizeof(P));
  else if(stored > 0){
    // older/newer firmware blob: fields only ever append at the end, so
    // the common prefix maps 1:1 (v21: downgrade no longer wipes params)
    prefs.getBytes("p", &P, min(stored, sizeof(Params)));
    prefs.putBytes("p", &P, sizeof(P));
  }
  else prefs.putBytes("p", &P, sizeof(P));
  prefs.end();
  P.autoTuneReq = false;
  paramsValidate();
}
// Debounced save: coalesces bursts (keyboard edits, Modbus multi-writes,
// slider drags) into one NVS write 2 s after the last change -> flash wear.
void paramsSave(){ if(!dirty){ dirty = true; dirtyAt = millis(); } } // r7: cap delay at 2 s from FIRST change; continuous writes must not postpone persistence forever (stop state lost on power cut)
void paramsSaveNow(){
  paramsValidate();
  prefs.begin("tc", false);
  size_t w = prefs.putBytes("p", &P, sizeof(P));
  prefs.end();
  if(w == sizeof(P)) dirty = false; // keep dirty on NVS failure: retry next tick
  else Serial.println("params: NVS write failed, will retry");
}
void paramsTick(){
  if(dirty && millis() - dirtyAt > 2000) paramsSaveNow();
}
void paramsFactoryReset(){
  bool wifiKeep=P.wifiEnable; // r17: no-wireless sites must stay wireless-off across factory reset (like credentials)
  P=Params(); P.wifiEnable=wifiKeep; dirty=false;
  prefs.begin("tc",false); prefs.putBytes("p",&P,sizeof(P)); prefs.end();
  // Also drop the program recipes/checkpoint: otherwise a program
  // could resume after the reset reboot and heat with default PID /
  // setpoint range the user no longer expects. WiFi credentials and
  // the admin password are kept so the device stays reachable.
  Preferences prog; prog.begin("prog",false);
  prog.remove("store"); prog.remove("run"); prog.end();
}
