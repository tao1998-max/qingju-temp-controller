#pragma once
void modbusInit();  // slave (UART0 IO43/44) + master poller (UART1 IO46/45)
void modbusTick();  // acquisition polling scheduler, call from loop
void modbusWriteOutputs(bool heater, bool alarm); // queue write to 485 IO module
