#pragma once
// ============================================================
// Firmware version -- SINGLE SOURCE OF TRUTH (v18+)
// Bump ONLY here. Everything else derives from these macros:
//   - 设置页 title-bar label + 关于 section (ui.cpp)
//   - Modbus input registers 10/11/12 = major/minor/patch
//   - Serial boot banner (main.cpp)
// Versioning rule (see README「版本管理」):
//   MAJOR: incompatible change (Modbus map / params layout break)
//   MINOR: feature release (v18 -> 1.18.0, v19 -> 1.19.0, ...)
//   PATCH: bug-fix-only respin of the same minor
// ============================================================
#define FW_VERSION_MAJOR 1
#define FW_VERSION_MINOR 33
#define FW_VERSION_PATCH 0
#define FW_VERSION_STR   "v1.33.0"
#define FW_PRODUCT_NAME  "青桔温控"
#define FW_HW_NAME       "ES3C35P (ESP32-S3 N16R8)"
#define FW_BUILD_DATE    __DATE__ " " __TIME__
