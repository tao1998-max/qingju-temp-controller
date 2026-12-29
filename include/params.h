#pragma once
#include <Arduino.h>
// All user parameters. Temperatures in degC (float), Modbus exposes x10 int16.
struct Params {
  float setpoint      = 60.0f;   // degC
  float kp = 10.0f, ki = 0.6f, kd = 0.0f; // PID (output %, integral per second) -- tuned on ES3C35P + 485 plant sim (5 s cycle)
  float outMin = 0.0f, outMax = 100.0f;     // %
  uint16_t cycleSec   = 5;       // time-proportioning period for SSR
  bool  coolingMode   = false;   // false=heating, true=cooling (reverse acting)
  bool  runEnable     = false; // r7: default OFF, heater never auto-starts on first boot/factory reset
  bool  autoTuneReq   = false;
  float alarmHi = 90.0f, alarmLo = 5.0f;    // absolute alarms degC
  float devAlarm = 0.0f;                    // deprecated v34: deviation alarm removed; field kept for NVS layout compat
  float sensorOffset = 0.0f;                // calibration offset degC
  // Modbus slave (port A, to PLC/HMI)
  uint8_t  slaveId = 1;
  uint32_t slaveBaud = 9600;
  uint8_t  slaveParity = 0;      // 0=8N1 1=8E1 2=8O1
  // Modbus master (port B, PT100 acquisition module)
  uint8_t  acqId = 1;            // acquisition module slave address
  uint32_t acqBaud = 9600;
  uint8_t  acqParity = 0;
  uint8_t  acqFunc = 3;          // 3=holding, 4=input registers
  uint16_t acqRegAddr = 0;       // register address (0-based protocol address)
  int16_t  acqScaleDiv = 10;     // raw / div = degC (10 => 0.1C, 100 => 0.01C)
  uint16_t acqPollMs = 500;
  uint16_t acqTimeoutMs = 300;
  uint8_t  acqRetries = 2;
  uint8_t  acqDataType = 0;      // 0=int16 1=uint16 2=float32(2 regs)
  uint8_t  acqByteOrder = 0;     // float32: 0=ABCD 1=CDAB 2=BADC 3=DCBA
  // 485 IO output module (same master bus as acquisition module)
  uint8_t  ioId = 2;             // IO module slave address
  uint16_t ioCoilAddr = 0;       // heater coil/register address
  uint16_t ioAlarmAddr = 1;      // alarm coil/register address
  uint8_t  ioFunc = 5;           // 5=write coil, 6=write register, 15=write coils
  uint8_t  brightness = 200;     // backlight 0..255
  uint8_t  controlMode = 0;      // deprecated v12: always 0 (fixed PID), kept for compat
  float    manualOut = 0.0f;     // deprecated v12: unused, kept for compat
  bool     overTempCut = true;   // cut heat on alarmHi
  float    filterK = 1.0f;       // PV filter 0.05..1 (1=no filter)
  uint16_t sleepMin = 0;         // screen sleep minutes, 0=never
  uint8_t  acqFormat = 0;        // 0=int/10 1=int/100 2=int/1 3=float32 4=uint/10
  // v18 speaker sounds (appended at end: old NVS blobs migrate by prefix)
  uint8_t  volume = 60;          // 0..100 %
  bool     soundOn = true;       // master sound switch
  bool     alarmBeep = true;     // repeating alarm beep until acked
  // v34 setpoint range (appended at end: old NVS blobs migrate by prefix)
  float    spMin = -50.0f;       // setpoint lower limit degC
  float    spMax = 200.0f;       // setpoint upper limit degC (range -300..2000)
  bool     timerEnable = false;  // v34 stop-timer mode switch (appended: NVS prefix compat)
  bool     wifiEnable = true;    // r17 WiFi master switch (appended: NVS prefix compat); default ON, OFF = no radio at all for no-wireless sites
  bool     alarmCoil = false;    // optional alarm output coil on the IO module; default OFF = coil never driven
};
extern Params P;
void paramsLoad();
void paramsSave();          // debounced NVS save
void paramsSaveNow();
void paramsFactoryReset();
void paramsValidate();      // clamp/NaN-guard all fields (NVS corruption, Modbus writes)
