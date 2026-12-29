#pragma once
#include <Arduino.h>
// WiFi provisioning (AP captive portal) + Web admin + OTA (v1.34.0).
// Everything runs in its own FreeRTOS task on core 0; the control/UI
// loop on core 1 is never blocked by HTTP handling.
void netInit();              // load creds, start WiFi + web task (non-blocking); no-op radio-wise if WiFi switch is off
void netStartProvisioning(); // (re)open the AP hotspot for (re)provisioning (ignored while WiFi switch is off)
void netCancelProvisioning(); // close the provisioning AP now and suppress auto-reopen until next explicit start / STA recovery
bool netProvisioning();      // AP requested or up: panel shows 配网中 + cancel action
bool netWifiEnabled();       // r17 master switch state (persisted in Params)
void netSetEnabled(bool on); // r17: instant on/off -- OFF stops AP/STA/Web/mDNS and powers the radio down; ON restarts them
bool netStaConnected();
bool netApActive();
String netStatusText();      // short status for the settings page
String netIpText();          // STA IP, or AP IP while provisioning
String netApName();
// OTA progress for the device UI (net task writes, uiTick reads)
extern volatile uint8_t gOtaState;  // 0 idle, 1 uploading, 2 done (rebooting), 3 failed
extern volatile uint8_t gOtaPct;    // 0..100
extern volatile uint32_t gOtaBytes, gOtaTotal;
extern char gOtaName[48];
extern char gOtaErr[40];
