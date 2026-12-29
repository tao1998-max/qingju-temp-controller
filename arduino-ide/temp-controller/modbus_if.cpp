#include "modbus_if.h"
#include "params.h"
#include "state.h"
#include "board.h"
#include "version.h"
#include "program.h"
#include <ModbusServerRTU.h>
#include <ModbusClientRTU.h>

// ================= Register map (see README for full table) =================
// Coils (FC01/05/15): 0=run 1=autotune(start) 2=cooling mode
//                     16=alarmAny 17=sensorFault 18=outOn 19=autoTuning (RO)
// Holding (FC03/06/16): see holdGet/holdSet below
// Input (FC04): 0=PVx10 1=PVrawx10 2=rawReg 3=OUTx10 4=statusBits
//               5=acqOkCnt 6=acqErrCnt 7=uptimeMin 8=faultCode 9=setpointx10
//               10/11/12=firmware version major/minor/patch (v18)
// Program (ramp/soak): holding 44=recipe 45=cmd(1start2pause3resume4stop5skip)
//   46=waitEnable 47=waitBandx10 48=segCount 49=resumeEnable
//   100..131 = selected recipe segment table (targetx10, durMin) x16
//   input 13=progState 14=recipe 15=seg 16=segRemainMin 17=progSPx10
//         18=totalRemainMin 19=segType(-1/0/1)+waiting bit8
static uint32_t baudFromCode(uint16_t c){
  switch(c){case 0:return 9600;case 1:return 19200;case 2:return 38400;
            case 3:return 57600;case 4:return 115200;default:return 9600;}
}
static uint16_t baudToCode(uint32_t b){
  switch(b){case 19200:return 1;case 38400:return 2;case 57600:return 3;
            case 115200:return 4;default:return 0;}
}
static uint32_t serialCfg(uint8_t parity){
  return parity==1?SERIAL_8E1:parity==2?SERIAL_8O1:SERIAL_8N1;
}
static int16_t fx10(float v){ if(isnan(v)) return 0x7FFF; float x=v*10; return (int16_t)lroundf(constrain(x,-32768.0f,32767.0f)); } // clamp: float32 garbage (1e30) overflowed int16 = UB

static volatile uint32_t restartAtMs=0; // Modbus factory-reset reboot schedule
// FC16 all-or-nothing: holdSet() has side effects (programSave NVS
// writes, program commands, timer arm, master-switch stop). During a
// multi-register write they are deferred until every register has
// validated; on failure P/PG snapshots roll back and nothing fired.
static bool fc16Mode=false, fc16ProgDirty=false;
static int8_t fc16ProgCmd=-1; static bool fc16ProgCmdSet=false;
static bool fc16FinalEnabled=false; // reg50 value later in the same FC16 packet
static bool fc16FinalTimer=false;   // reg43 value later in the same FC16 packet
static float fc16SpMin=0, fc16SpMax=0; // final sp range in the same FC16 packet
static uint32_t progSaveAt=0; // FC06 segment-table writes coalesce into one NVS write
static void progSaveMaybe(){ if(fc16Mode) fc16ProgDirty=true; else progSaveAt=millis()+500; }
static bool holdGet(uint16_t a, uint16_t &v){
  switch(a){
    case 0: v=fx10(P.setpoint); return true;
    case 1: v=(uint16_t)lroundf(P.kp*100); return true;
    case 2: v=(uint16_t)lroundf(P.ki*1000); return true;
    case 3: v=(uint16_t)lroundf(P.kd*100); return true;
    case 4: v=(uint16_t)lroundf(P.outMax*10); return true;
    case 5: v=P.cycleSec; return true;
    case 6: v=fx10(P.alarmHi); return true;
    case 7: v=fx10(P.alarmLo); return true;
    case 8: v=0; return true; // v34: deviation alarm removed (kept for map compat)
    case 9: v=fx10(P.sensorOffset); return true;
    case 10: v=P.slaveId; return true;
    case 11: v=baudToCode(P.slaveBaud); return true;
    case 12: v=P.acqId; return true;
    case 13: v=P.acqRegAddr; return true;
    case 14: v=(uint16_t)P.acqScaleDiv; return true;
    case 15: v=baudToCode(P.acqBaud); return true;
    case 16: v=P.brightness; return true;
    case 17: v=(uint16_t)P.acqFunc; return true;
    case 18: v=P.acqPollMs; return true;
    case 19: v=P.acqDataType; return true;
    case 20: v=P.acqByteOrder; return true;
    case 21: v=P.ioId; return true;
    case 22: v=P.ioCoilAddr; return true;
    case 23: v=P.ioAlarmAddr; return true;
    case 24: v=P.ioFunc; return true;
    case 25: v=0; return true; // v12 fixed PID
    case 26: v=0; return true; // v12 manual output removed
    case 27: v=P.overTempCut?1:0; return true;
    case 28: v=(uint16_t)lroundf(P.filterK*100); return true;
    case 29: v=P.sleepMin; return true;
    case 30: v=P.slaveParity; return true;
    case 31: v=P.acqParity; return true;
    case 32: v=P.acqFormat; return true;
    case 33: v=P.acqTimeoutMs; return true;
    case 34: v=0; return true; // write 0xA55A = factory reset
    case 35: v=P.acqRetries; return true;
    case 36: v=(uint16_t)lroundf(P.outMin*10); return true;
    case 37: v=P.soundOn?1:0; return true;   // v18 speaker
    case 38: v=P.volume; return true;
    case 39: v=P.alarmBeep?1:0; return true;
    case 40: v=fx10(P.spMin); return true; // v34 setpoint range
    case 41: v=fx10(P.spMax); return true;
    case 42: v=S.timerMinShown; return true; // v34 stop timer remaining minutes (0=off)
    case 43: v=P.timerEnable?1:0; return true; // v34 timer mode switch
    case 44: v=PG.curRecipe; return true;
    case 45: v=S.progState; return true; // read = state, write = command
    case 46: v=PG.waitEnable?1:0; return true;
    case 47: v=(uint16_t)lroundf(PG.waitBand*10); return true;
    case 48: v=PG.recipes[PG.curRecipe].segCount; return true;
    case 49: v=PG.resumeEnable?1:0; return true;
    case 50: v=PG.enabled?1:0; return true; // r4 program master switch
    default:
      if(a>=100 && a<100+PROG_SEGS*2){ if(programActive()&&PG.curRecipe==S.progRecipe) return false; int i=(a-100)/2; // running table is read-only via Modbus too
        v=((a-100)%2==0)?(uint16_t)fx10(PG.recipes[PG.curRecipe].segs[i].target)
                        :PG.recipes[PG.curRecipe].segs[i].durMin;
        return true; }
      return false;
  }
}
// Returns false on illegal value (caller emits ILLEGAL_DATA_VALUE).
// Does NOT save: callers save once on success, FC16 rolls back on failure.
static bool holdSet(uint16_t a, uint16_t v){
  int16_t sv=(int16_t)v;
  switch(a){
    case 0: { float f=sv/10.0f; if(f<P.spMin-0.0001f||f>P.spMax+0.0001f) return false; P.setpoint=f; } break; // v34: spMin..spMax
    case 1: if(v>20000) return false; P.kp=v/100.0f; break;
    case 2: if(v>10000) return false; P.ki=v/1000.0f; break;
    case 3: if(v>50000) return false; P.kd=v/100.0f; break;
    case 4: if(v>1000||v/10.0f<P.outMin) return false; P.outMax=v/10.0f; break; // cross-field: reject, do not silently rewrite later
    case 5: if(v<2||v>60) return false; P.cycleSec=v; break;
    case 6: if(sv<-1000||sv>9000||sv/10.0f<=P.alarmLo) return false; P.alarmHi=sv/10.0f; break;
    case 7: if(sv<-1000||sv>9000||sv/10.0f>=P.alarmHi) return false; P.alarmLo=sv/10.0f; break;
    case 8: if(sv<0||sv>1000) return false; break; // v34: deviation alarm removed (write accepted, ignored)
    case 9: if(sv<-100||sv>100) return false; P.sensorOffset=sv/10.0f; break;
    case 10: if(v<1||v>247) return false; P.slaveId=v; break; // after reboot
    case 11: if(v>4) return false; P.slaveBaud=baudFromCode(v); break; // after reboot
    case 12: if(v<1||v>247||v==P.ioId) return false; P.acqId=v; break;
    case 13: P.acqRegAddr=v; break;
    case 14: if(!v||v>1000) return false; P.acqScaleDiv=(int16_t)v; break;
    case 15: if(v>4) return false; P.acqBaud=baudFromCode(v); break;   // after reboot
    case 16: if(v<16||v>255) return false; P.brightness=v; break;
    case 17: if(v!=3&&v!=4) return false; P.acqFunc=v; break;
    case 18: if(v<100||v>5000) return false; P.acqPollMs=v; break;
    case 19: if(v>2) return false; P.acqDataType=v;
      P.acqFormat = v==2?3:(v==1?4:(P.acqScaleDiv==100?1:(P.acqScaleDiv==1?2:0))); break; // keep reg32 readback consistent
    case 20: if(v>3) return false; P.acqByteOrder=v; break;
    case 21: if(v<1||v>247||v==P.acqId) return false; P.ioId=v; break;
    case 22: if(v==P.ioAlarmAddr) return false; P.ioCoilAddr=v; break;
    case 23: if(v==P.ioCoilAddr) return false; P.ioAlarmAddr=v; break;
    case 24: if(v!=5&&v!=6&&v!=15) return false; P.ioFunc=v; break;
    case 25: if(v>2) return false; break; // v12: write accepted, ignored (fixed PID)
    case 26: if(v>1000) return false; break; // v12: write accepted, ignored
    case 27: if(v>1) return false; P.overTempCut=(v!=0); break;
    case 28: if(v<5||v>100) return false; P.filterK=v/100.0f; break;
    case 29: if(v>120) return false; P.sleepMin=v; break; // v21: match UI/validate range
    case 30: if(v>2) return false; P.slaveParity=v; break; // after reboot
    case 31: if(v>2) return false; P.acqParity=v; break;   // after reboot
    case 32: if(v>4) return false;
      if(v!=P.acqFormat){ P.acqFormat=v; // unchanged value must not stomp a custom scale divisor
        P.acqDataType = v==3?2:(v==4?1:0);
        P.acqScaleDiv = v==1?100:(v==2||v==3?1:10); } break;
    case 33: if(v<50||v>5000) return false; P.acqTimeoutMs=v; break;
    case 34: if(v!=0xA55A) return false; paramsFactoryReset();
      restartAtMs = millis() + 600; break; // v21: reboot so slave id/baud defaults apply (after ack)
    case 35: if(v>5) return false; P.acqRetries=v; break;
    case 36: if(v>1000||v/10.0f>P.outMax) return false; P.outMin=v/10.0f; break;
    case 37: if(v>1) return false; P.soundOn=(v!=0); break;
    case 38: if(v>100) return false; P.volume=v; break;
    case 39: if(v>1) return false; P.alarmBeep=(v!=0); break;
    case 40: { float f=sv/10.0f; float hi=fc16Mode?fc16SpMax:P.spMax; if(sv<-3000||sv>19990||f>hi-1.0f) return false; P.spMin=f; } break;
    case 41: { float f=sv/10.0f; float lo=fc16Mode?fc16SpMin:P.spMin; if(sv<-2990||sv>20000||f<lo+1.0f) return false; P.spMax=f; } break;
    case 42: if(v>1439||(v>0&&!(fc16Mode?fc16FinalTimer:P.timerEnable))) return false; S.timerSetReq=(int16_t)v; break; // v34 stop timer: write N min (timer mode must be on), 0 cancels
    case 43: if(v>1) return false; P.timerEnable=(v!=0); if(!v) S.timerSetReq=0; break; // v34 timer mode switch
    case 44: if(v>=PROG_RECIPES||(programActive()&&v!=S.progRecipe)) return false; PG.curRecipe=(uint8_t)v; progSaveMaybe(); break; // no recipe switch while running (device UI already locks this)
    case 45: if(v<1||v>5||(v==1&&!(fc16Mode?fc16FinalEnabled:PG.enabled))) return false;
      if(fc16Mode){ fc16ProgCmd=(int8_t)v; fc16ProgCmdSet=true; }
      else programRequest((int8_t)v, PG.curRecipe); break; // start needs switch on (reg 50)
    case 46: if(v>1) return false; PG.waitEnable=(v!=0); progSaveMaybe(); break;
    case 47: if(v<5||v>500) return false; PG.waitBand=v/10.0f; progSaveMaybe(); break;
    case 48: if(v<1||v>PROG_SEGS||(programActive()&&PG.curRecipe==S.progRecipe)) return false; PG.recipes[PG.curRecipe].segCount=(uint8_t)v; progSaveMaybe(); break;
    case 49: if(v>1) return false; PG.resumeEnable=(v!=0); progSaveMaybe(); break;
    case 50: if(v>1) return false;
      if(fc16Mode){ PG.enabled=(v!=0); fc16ProgDirty=true; } // stop-on-disable fires after FC16 commits
      else programSetEnabled(v!=0); break;
    default:
      if(a>=100 && a<100+PROG_SEGS*2){ int i=(a-100)/2;
        if((a-100)%2==0){ if(sv<-3000||sv>20000) return false;
          PG.recipes[PG.curRecipe].segs[i].target=sv/10.0f; }
        else { if(v>1439) return false;
          PG.recipes[PG.curRecipe].segs[i].durMin=v; }
        progSaveMaybe(); break; }
      return false;
  }
  return true;
}
static bool inputGet(uint16_t a, uint16_t &v){
  switch(a){
    case 0: v=fx10(S.pv); return true;
    case 1: v=fx10(S.pvRaw); return true;
    case 2: v=(uint16_t)S.pvRawReg; return true;
    case 3: v=(uint16_t)lroundf(S.output*10); return true;
    case 4: v=(S.sensorOk?1:0)|(S.sensorFault?2:0)|(S.alarmHi?4:0)|
              (S.alarmLo?8:0)|(S.outOn?32:0)| // bit4 (deviation alarm) always 0 since v34
              (S.autoTuning?64:0)|(P.runEnable?128:0)|(S.ioFault?256:0)|
              (P.coolingMode?512:0)|(0<<10) /*mode bits: fixed PID*/|
              (S.progState==1?2048:0)|(S.progState==2?4096:0); return true;
    case 5: v=(uint16_t)S.acqOkCnt; return true;
    case 6: v=(uint16_t)S.acqErrCnt; return true;
    case 7: v=(uint16_t)(S.uptimeSec/60); return true;
    case 8: v=S.faultCode; return true;
    case 9: v=(uint16_t)lroundf(P.setpoint*10); return true;
    case 10: v=FW_VERSION_MAJOR; return true; // v18 firmware version
    case 11: v=FW_VERSION_MINOR; return true;
    case 12: v=FW_VERSION_PATCH; return true;
    case 13: v=S.progState; return true;
    case 14: v=S.progRecipe; return true;
    case 15: v=S.progSeg; return true;
    case 16: v=(uint16_t)((S.progSegRemainSec+59)/60); return true;
    case 17: v=(uint16_t)fx10(programEffectiveSp()); return true;
    case 18: v=(uint16_t)((S.progTotalRemainSec+59)/60); return true;
    case 19: v=(uint16_t)((uint8_t)S.progSegType) | (S.progWaiting?256:0); return true; // low byte signed type, bit8 waiting (was 0xFFFF for ramp-down)
    default: return false;
  }
}
static bool coilGet(uint16_t a, bool &v){
  switch(a){
    case 0: v=P.runEnable; return true;
    case 1: v=S.autoTuning; return true;
    case 2: v=P.coolingMode; return true;
    case 16: v=S.alarmAny; return true;
    case 17: v=S.sensorFault; return true;
    case 18: v=S.outOn; return true;
    case 19: v=S.autoTuning; return true;
    case 20: v=S.sensorOk; return true;
    default: return false;
  }
}
static bool coilSet(uint16_t a, bool v){
  switch(a){
    case 0: P.runEnable=v; break;
    case 1: if(v) P.autoTuneReq=true; else S.autoTuneCancelReq=true; break; // write 0 cancels a running tune
    case 2: P.coolingMode=v; break;
    default: return false;
  }
  return true;
}

// ================= Slave (port A: UART0, to PLC/HMI) =================
static ModbusServerRTU slave(2000); // auto-direction RS485 transceiver assumed
static ModbusMessage fcReadRegs(ModbusMessage req){
  uint16_t addr, words; req.get(2,addr); req.get(4,words);
  ModbusMessage res;
  bool input = req.getFunctionCode()==READ_INPUT_REGISTER;
  if(!words || words>32 || addr>65535-words){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  for(uint16_t i=0;i<words;i++){ uint16_t v;
    if(!(input?inputGet(addr+i,v):holdGet(addr+i,v))){
      res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; } }
  res.add(req.getServerID(), req.getFunctionCode(), (uint8_t)(words*2));
  for(uint16_t i=0;i<words;i++){ uint16_t v; input?inputGet(addr+i,v):holdGet(addr+i,v); res.add(v); }
  return res;
}
static ModbusMessage fcWriteReg(ModbusMessage req){
  uint16_t addr, val; req.get(2,addr); req.get(4,val);
  ModbusMessage res;
  uint16_t dummy;
  if(!holdGet(addr,dummy)){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; }
  if(!holdSet(addr,val)){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  paramsValidate(); // cross-field state must be legal NOW, not at debounced save
  paramsSave();
  res.add(req.getServerID(), req.getFunctionCode(), addr, val);
  return res;
}
static ModbusMessage fcWriteRegs(ModbusMessage req){
  uint16_t addr, words; req.get(2,addr); req.get(4,words);
  ModbusMessage res;
  if(!words || words>32 || addr>65535-words){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  if(addr<=34 && 34<addr+words){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  Params snapshot=P; ProgStore pgSnapshot=PG; // all-or-nothing incl. program table
  int16_t timerReqSnapshot=S.timerSetReq;
  fc16Mode=true; fc16ProgDirty=false; fc16ProgCmdSet=false;
  fc16FinalEnabled=PG.enabled;
  for(uint16_t i=0;i<words;i++){ uint16_t d; if(!holdGet(addr+i,d)){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; } }
  fc16FinalTimer=P.timerEnable; fc16SpMin=P.spMin; fc16SpMax=P.spMax;
  for(uint16_t i=0;i<words;i++){ uint16_t v; req.get(7+i*2,v);
    if(addr+i==50&&v<=1) fc16FinalEnabled=(v!=0);
    if(addr+i==43&&v<=1) fc16FinalTimer=(v!=0);
    if(addr+i==40) fc16SpMin=(int16_t)v/10.0f;
    if(addr+i==41) fc16SpMax=(int16_t)v/10.0f; }
  for(uint16_t i=0;i<words;i++){ uint16_t v; req.get(7+i*2,v);
    if(!holdSet(addr+i,v)){ P=snapshot; PG=pgSnapshot; S.timerSetReq=timerReqSnapshot;
      fc16Mode=false;
      res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; } }
  fc16Mode=false;
  paramsValidate();
  if(fc16ProgDirty) programSave(); // one NVS write for the whole table, not one per register
  if(!PG.enabled && programActive()) programRequest(PROG_CMD_STOP, -1);
  else if(fc16ProgCmdSet) programRequest(fc16ProgCmd, PG.curRecipe);
  paramsSave();
  res.add(req.getServerID(), req.getFunctionCode(), addr, words);
  return res;
}
static ModbusMessage fcReadCoils(ModbusMessage req){
  uint16_t addr, qty; req.get(2,addr); req.get(4,qty);
  ModbusMessage res;
  if(!qty || qty>32 || addr>65535-qty){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  for(uint16_t i=0;i<qty;i++){ bool d;
    if(!coilGet(addr+i,d)){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; } }
  uint8_t bytes=(qty+7)/8;
  res.add(req.getServerID(), req.getFunctionCode(), bytes);
  for(uint8_t b=0;b<bytes;b++){ uint8_t v=0;
    for(int bit=0;bit<8;bit++){ uint16_t a=addr+b*8+bit; bool c=false;
      if(a<addr+qty && coilGet(a,c) && c) v|=(1<<bit); }
    res.add(v); }
  return res;
}
static ModbusMessage fcWriteCoil(ModbusMessage req){
  uint16_t addr, val; req.get(2,addr); req.get(4,val);
  ModbusMessage res;
  if(val!=0xFF00 && val!=0x0000){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  if(!coilSet(addr, val==0xFF00)){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; }
  if(addr==0&&val==0) paramsSaveNow(); else paramsSave(); // stop must survive an immediate power cut
  res.add(req.getServerID(), req.getFunctionCode(), addr, val);
  return res;
}
static ModbusMessage fcWriteCoils(ModbusMessage req){
  uint16_t addr, qty; req.get(2,addr); req.get(4,qty);
  ModbusMessage res;
  if(!qty || qty>32 || addr>65535-qty){ res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_VALUE); return res; }
  for(uint16_t i=0;i<qty;i++){ bool dummy;
    if(!coilGet(addr+i,dummy) || addr+i>2){
      res.setError(req.getServerID(),req.getFunctionCode(),ILLEGAL_DATA_ADDRESS); return res; } }
  for(uint16_t i=0;i<qty;i++){ uint8_t b; req.get(7+i/8,b);
    coilSet(addr+i, (b>>(i%8))&1); }
  paramsSave();
  res.add(req.getServerID(), req.getFunctionCode(), addr, qty);
  return res;
}

// ================= Master (port B: UART1, acquisition + IO module) =================
// One bus, two slaves, ONE request in flight at a time. Requests carry a
// token so responses are routed correctly: previously IO-module write
// responses landed in the temperature handler and were parsed as PV.
static ModbusClientRTU master; // auto-direction transceiver
enum : uint32_t { TOK_ACQ=1, TOK_HEATER=2, TOK_ALARM=3 };
static volatile bool reqInFlight=false;
static volatile uint32_t reqStartMs=0;
static uint8_t failStreak=0, retryLeft=0, implausibleStreak=0;
static float heldSpike=NAN; // unconfirmed jump candidate

static uint8_t ioFailStreak[2]={0,0}; // per channel: one good channel must not mask the other's failure
// r13: sensor fault kind (1=acquisition offline, 2=sensor open/out-of-range)
// kept separately so recomputeFault() is the ONLY writer of S.faultCode.
// Previously the acquisition error path wrote faultCode=1 directly while
// the IO error path recomputed it to 3: with both modules unplugged the
// code flip-flopped 1<->3 on every poll/heartbeat, the alarm modal title
// alternated 采集模块离线/IO模块离线, and each ack only matched one of
// them -- so the modal (and beeper) re-popped forever.
static uint8_t sensorFaultKind=1;
static void recomputeFault(){
  if(S.ioFault) S.faultCode=3;
  else if(!S.sensorOk) S.faultCode=sensorFaultKind;
  else S.faultCode=0;
}
static void onIoResult(uint32_t token){
  reqInFlight=false;
  ioFailStreak[token==TOK_ALARM?1:0]=0;
  if(S.ioFault && ioFailStreak[0]<3 && ioFailStreak[1]<3){ S.ioFault=false; recomputeFault(); }
}
static void onAcqData(ModbusMessage res, uint32_t token){
  if(token!=TOK_ACQ){ onIoResult(token); return; }
  reqInFlight=false;
  uint16_t raw; res.get(3,raw);
  int16_t sraw=(int16_t)raw;
  S.pvRawReg=sraw;
  float t;
  if(P.acqDataType==2){ // float32 in 2 registers, configurable byte order
    uint16_t raw2; res.get(5,raw2);
    uint8_t b[4]={(uint8_t)(raw>>8),(uint8_t)raw,(uint8_t)(raw2>>8),(uint8_t)raw2};
    uint8_t o[4];
    switch(P.acqByteOrder){
      case 1: o[0]=b[2];o[1]=b[3];o[2]=b[0];o[3]=b[1]; break; // CDAB
      case 2: o[0]=b[1];o[1]=b[0];o[2]=b[3];o[3]=b[2]; break; // BADC
      case 3: o[0]=b[3];o[1]=b[2];o[2]=b[1];o[3]=b[0]; break; // DCBA
      default:o[0]=b[0];o[1]=b[1];o[2]=b[2];o[3]=b[3]; break; // ABCD
    }
    memcpy(&t,o,4);
    if(P.acqScaleDiv && P.acqScaleDiv!=1) t/=P.acqScaleDiv;
  }else if(P.acqDataType==1){
    t = P.acqScaleDiv ? (float)raw / P.acqScaleDiv : NAN;
  }else{
    t = P.acqScaleDiv ? (float)sraw / P.acqScaleDiv : NAN;
  }
  S.pvRaw=t;
  // PT100 plausible range; common modules report 0x7FFF/0x8000 or 32767 on open circuit.
  // Require 2 consecutive implausible samples before faulting (single glitch
  // must not flap the heater), and reject single-sample spikes >30 C unless
  // the next sample confirms the jump (real process cannot move that fast).
  bool plausible = t>-100.0f && t<900.0f && sraw!=0x7FFF && !isnan(t); // PT100 range; alarmHi must trigger before sensor-fault rejection
  static uint8_t spikeStreak=0;
  if(plausible && S.sensorOk && !isnan(S.pv) && fabsf(t+P.sensorOffset-S.pv)>30.0f){
    if(isnan(heldSpike) || fabsf(t-heldSpike)>5.0f){
      heldSpike=t;
      if(++spikeStreak>=4){ S.sensorFault=true; S.sensorOk=false; sensorFaultKind=2; recomputeFault(); } // alternating spikes never confirm and never faulted: heating on stale PV
      return;
    }
  }
  heldSpike=NAN; spikeStreak=0;
  if(plausible){
    if(implausibleStreak) implausibleStreak--; // decay, not reset: alternating bad samples must accumulate
    { float nv=t+P.sensorOffset; float k=constrain(P.filterK,0.05f,1.0f);
      S.pv = (S.sensorOk && !isnan(S.pv)) ? S.pv+(nv-S.pv)*k : nv; }
    S.sensorOk=true; S.sensorFault=false; // sensor fault only; IO fault is separate (coil17 semantics)
    recomputeFault();
    S.acqOkCnt++; S.lastAcqOkMs=millis(); failStreak=0;
  }else{
    S.acqErrCnt++;
    if(++implausibleStreak>=2){
      S.sensorFault=true; S.sensorOk=false; sensorFaultKind=2; recomputeFault();
    }
  }
}
static uint32_t nextPoll=0;
static bool retryPoll=false; // r7: retry must not reset retryLeft (it did: failStreak never reached 3, stale PV heated for up to 30 s)
static void onAcqError(Error, uint32_t token){
  reqInFlight=false; S.acqErrCnt++;
  if(token!=TOK_ACQ){
    if(++ioFailStreak[token==TOK_ALARM?1:0]>=3){ S.ioFault=true; recomputeFault(); }
    return;
  }
  if(retryLeft>0){ retryLeft--; nextPoll=millis(); retryPoll=true; return; } // immediate retry
  if(++failStreak >= 3){ S.sensorOk=false; S.sensorFault=true; sensorFaultKind=1; recomputeFault(); }
}

void modbusInit(){
  // Slave on UART0 (IO43/44)
  RTUutils::prepareHardwareSerial(Serial0);
  Serial0.begin(P.slaveBaud, serialCfg(P.slaveParity), board::MB_SLAVE_RX, board::MB_SLAVE_TX);
  slave.registerWorker(P.slaveId, READ_HOLD_REGISTER, &fcReadRegs);
  slave.registerWorker(P.slaveId, READ_INPUT_REGISTER, &fcReadRegs);
  slave.registerWorker(P.slaveId, WRITE_HOLD_REGISTER, &fcWriteReg);
  slave.registerWorker(P.slaveId, WRITE_MULT_REGISTERS, &fcWriteRegs);
  slave.registerWorker(P.slaveId, READ_COIL, &fcReadCoils);
  slave.registerWorker(P.slaveId, WRITE_COIL, &fcWriteCoil);
  slave.registerWorker(P.slaveId, WRITE_MULT_COILS, &fcWriteCoils);
  slave.begin(Serial0, 0);
  // Master on UART1 remapped to expansion pins IO45(RX)/IO46(TX)
  RTUutils::prepareHardwareSerial(Serial1);
  Serial1.begin(P.acqBaud, serialCfg(P.acqParity), board::MB_MASTER_RX, board::MB_MASTER_TX);
  master.onDataHandler(&onAcqData);
  master.onErrorHandler(&onAcqError);
  master.setTimeout(P.acqTimeoutMs);
  master.begin(Serial1, 0);
}

// ---- 485 IO module output writes (heater SSR + alarm) ----
// Edge-triggered writes + 2 s heartbeat refresh, queued one-at-a-time on
// the shared master bus (heater first). SAFETY: if the bus/module dies we
// cannot force the output off from here; the IO module MUST be configured
// with its own comms-watchdog auto-off (most modules support it) - README.
static volatile bool wantHeater=false, wantAlarm=false;
static bool pendHeater=false, pendAlarm=false;
static uint32_t lastOutWrite=0;
// r7: when IO id/coil/alarm/func changes (any path: Modbus/Web/UI),
// the OLD output may be latched ON and would never be written again
// while heartbeat keeps the module watchdog fed. Queue OFF writes to
// the old addressing first.
struct IoCfg{ uint8_t id, func; uint16_t coil, alarm; };
static IoCfg lastIoCfg={0,0,0,0}; static bool ioCfgInit=false;
static IoCfg oldOffCfg; static uint8_t oldOffPend=0; // bit0 heater bit1 alarm
void modbusWriteOutputs(bool heater, bool alarm){
  if(heater!=wantHeater){ wantHeater=heater; pendHeater=true; }
  if(alarm!=wantAlarm){ wantAlarm=alarm; pendAlarm=true; }
}
static bool sendRawOutput(uint8_t id, uint8_t func, uint16_t addr, bool val, uint32_t token){
  Error err;
  if(func==6)       err=master.addRequest(token,id,WRITE_HOLD_REGISTER,addr,val?1:0);
  else if(func==15) err=master.addRequest(token,id,WRITE_MULT_COILS,addr,1,(uint8_t)(val?1:0));
  else              err=master.addRequest(token,id,WRITE_COIL,addr,val?0xFF00:0x0000);
  lastOutWrite=millis();
  if(err!=SUCCESS) return false; // caller keeps the pending flag and retries
  reqInFlight=true; reqStartMs=millis(); return true;
}
static bool sendOneOutput(bool heaterCh){
  return sendRawOutput(P.ioId, P.ioFunc, heaterCh?P.ioCoilAddr:P.ioAlarmAddr,
                       heaterCh?wantHeater:wantAlarm, heaterCh?TOK_HEATER:TOK_ALARM);
}

void modbusTick(){
  uint32_t now=millis();
  if(progSaveAt && (int32_t)(now-progSaveAt)>=0){ progSaveAt=0; programSave(); }
  if(restartAtMs && (int32_t)(now-restartAtMs)>=0) ESP.restart();
  // watchdog: no good sample for max(3 s, 6 poll periods) => fault
  uint32_t staleMs = max<uint32_t>(3000, (uint32_t)P.acqPollMs*6);
  if(S.sensorOk && now - S.lastAcqOkMs > staleMs){
    S.sensorOk=false; S.sensorFault=true; sensorFaultKind=1; recomputeFault();
  }
  if(reqInFlight){
    // in-flight watchdog: a lost callback must not wedge the master bus
    if(now - reqStartMs > (uint32_t)P.acqTimeoutMs*3 + 1000){
      reqInFlight=false; S.acqErrCnt++;
    } else return;
  }
  // IO addressing changed? turn the old outputs OFF before anything else
  IoCfg curIoCfg={P.ioId,P.ioFunc,P.ioCoilAddr,P.ioAlarmAddr};
  if(!ioCfgInit){ lastIoCfg=curIoCfg; ioCfgInit=true; }
  else if(memcmp(&curIoCfg,&lastIoCfg,sizeof(IoCfg))){
    oldOffCfg=lastIoCfg; oldOffPend=3; lastIoCfg=curIoCfg;
    pendHeater=pendAlarm=true; // re-assert desired state at the new address
  }
  if(oldOffPend){
    bool heaterCh = oldOffPend&1;
    if(sendRawOutput(oldOffCfg.id, oldOffCfg.func, heaterCh?oldOffCfg.coil:oldOffCfg.alarm,
                     false, heaterCh?TOK_HEATER:TOK_ALARM))
      oldOffPend &= heaterCh?~1:~2;
    return;
  }
  // output writes first (heater edge latency matters more than one poll);
  // pending flag clears only once queued, so a failed OFF write retries
  if(pendHeater){ if(sendOneOutput(true)) pendHeater=false; return; }
  if(pendAlarm){ if(sendOneOutput(false)) pendAlarm=false; return; }
  if(now - lastOutWrite > 1000){ // heartbeat refresh, alternate channels (each ~2 s, inside a 5 s module watchdog)
    static bool hbHeater=true; hbHeater=!hbHeater;
    if(!hbHeater && !P.alarmCoil) hbHeater=true; // alarm coil disabled: never touch the alarm channel
    sendOneOutput(hbHeater); return;
  }
  if(now < nextPoll) return;
  nextPoll = now + P.acqPollMs;
  if(!retryPoll) retryLeft = P.acqRetries;
  retryPoll = false;
  reqInFlight = true; reqStartMs = now;
  master.setTimeout(P.acqTimeoutMs); // live-apply timeout edits
  FunctionCode fc = P.acqFunc==4 ? READ_INPUT_REGISTER : READ_HOLD_REGISTER;
  Error err = master.addRequest(TOK_ACQ, P.acqId, fc, P.acqRegAddr, P.acqDataType==2?2:1);
  if(err != SUCCESS){ reqInFlight=false; onAcqError(err, TOK_ACQ); }
}
