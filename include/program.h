#pragma once
#include <Arduino.h>
// ============================================================
// Ramp/soak program segments (程序段), v1.37.0 same-version rev.
// Industry model (Fuji PXG 16-seg / ABB / Novus): the PID itself
// is unchanged; the program engine linearly interpolates the
// setpoint over each segment and feeds it to the PID.
//   segment = target temperature + duration (HH:MM)
//   ramp    = target != segment start temp (SP moves linearly)
//   soak    = target == start temp (SP constant)
// 4 recipes x 16 segments in NVS. Runtime progress (recipe /
// segment / elapsed) is checkpointed to NVS so a power cut
// resumes mid-program. Program end turns the output off.
// ============================================================
static constexpr int PROG_RECIPES = 4;
static constexpr int PROG_SEGS = 16;

struct ProgSeg {
  float    target = 60.0f; // degC, clamped to spMin..spMax on use
  uint16_t durMin = 0;     // segment duration minutes 0..1439 (0 = skip)
};
struct ProgRecipe {
  uint8_t segCount = 4;    // active segments 1..16
  ProgSeg segs[PROG_SEGS];
};
struct ProgStore {
  uint32_t magic = 0x50524F47; // 'PROG'
  uint8_t  curRecipe = 0;      // selected recipe 0..3
  bool     waitEnable = false; // guaranteed soak: wait for PV in band
  float    waitBand = 3.0f;    // degC band around segment target
  bool     resumeEnable = true;// resume after power loss
  bool     enabled = false;    // r4 master switch (设置页程序段开关, default
                               // OFF; reuses the old pad byte so r3 NVS
                               // stores load unchanged, switch off)
  ProgRecipe recipes[PROG_RECIPES];
};
extern ProgStore PG;

// runtime state lives in State (S.prog*), written by controlTick
enum ProgState : uint8_t { PROG_IDLE=0, PROG_RUN=1, PROG_PAUSE=2, PROG_DONE=3 };
enum ProgCmd   : int8_t  { PROG_CMD_NONE=-1, PROG_CMD_START=1, PROG_CMD_PAUSE=2,
                           PROG_CMD_RESUME=3, PROG_CMD_STOP=4, PROG_CMD_SKIP=5 };

void programInit();          // load recipes + checkpoint (call before control)
void programSave();          // persist recipes/settings to NVS
void programValidate();      // clamp recipe fields
float programEffectiveSp();  // interpolated SP while running/paused, else P.setpoint
bool  programActive();       // running or paused (PID follows program SP)
void  programTick(float dt, float pv, bool pvValid); // from controlTick (100 ms)
void  programRequest(int8_t cmd, int8_t recipe = -1); // thread-safe command queue
void  programSetEnabled(bool on); // master switch; turning off stops a running program
int   programTotalMin(int recipe);       // sum of active segment durations
float programSegStartTemp(int recipe, int seg); // profile start temp of a segment
float programStartTemp(); // temperature the program started from (NAN if unknown)
float programElapsedSec(); // program timeline position: elapsed sec (RUN/PAUSE), total (DONE), 0 (IDLE)
