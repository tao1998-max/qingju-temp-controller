#pragma once
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <string>
using String=std::string;
#define constrain(v,lo,hi) ((v)<(lo)?(lo):((v)>(hi)?(hi):(v)))
template<typename T> static inline T sim_min(T a,T b){return a<b?a:b;}
template<typename T> static inline T sim_max(T a,T b){return a>b?a:b;}
#define min(a,b) sim_min(a,b)
#define max(a,b) sim_max(a,b)
struct EspClass{ void restart(){} };
extern EspClass ESP;
struct SerialClass{
  template<typename...A> void printf(const char*f,A...a){ std::printf(f,a...); }
  void print(const char*s){ std::fputs(s,stdout); }
  void println(const char*s){ std::puts(s); }
};
static SerialClass Serial;
using std::isnan; using std::fabs;
