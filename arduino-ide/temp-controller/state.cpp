#include "state.h"
#include <esp_heap_caps.h>
State S;
static float* histBuf(){
  float*p=(float*)heap_caps_malloc(State::HIST_N*sizeof(float), MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!p) p=(float*)malloc(State::HIST_N*sizeof(float)); // fallback: internal RAM
  return p;
}
void stateInit(){
  if(!S.history) S.history=histBuf();
  if(!S.spHistory) S.spHistory=histBuf();
  if(!S.progHistory) S.progHistory=histBuf();
  for(int i=0;i<State::HIST_N;i++){
    if(S.history) S.history[i]=NAN;
    if(S.spHistory) S.spHistory[i]=NAN;
    if(S.progHistory) S.progHistory[i]=-1.0f;
  }
  S.histHead=0; S.histPushes=0;
}
