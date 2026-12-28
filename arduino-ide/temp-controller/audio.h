#pragma once
// Speaker sounds via ES8311 codec + I2S (v18). Non-blocking: callers
// enqueue a pattern, a dedicated task renders sine tones. All entry
// points honour P.soundOn / P.volume / P.alarmBeep.
void audioInit();     // after displayInit(): codec shares touch I2C bus
void audioBoot();     // power-on chime
void audioClick();    // key / nav tap
void audioConfirm();  // setting saved / start-stop
void audioAlarm();    // alarm beep (caller repeats while unacked)
bool audioReady();    // codec ACKed at init
bool audioClickActive(); // v34: true while the click sound plays (display defers pushes)
