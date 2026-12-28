#pragma once
void controlInit();   // IO expander outputs + PID
void controlTick();   // call every 100 ms: PID, time-proportioning, alarms, autotune
