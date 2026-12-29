#!/bin/sh
# PC sim build: LVGL 9.6.1 from .pio/libdeps + firmware src/ui.cpp, headless.
# NOTE: object names start with ".pio_..." (hidden files) -- glob must
# include dotfiles or linking fails with undefined lv_* references.
set -e
cd "$(dirname "$0")/.."
python3 - <<'PY'
import os, subprocess, concurrent.futures, glob, sys
os.makedirs('/tmp/simobj', exist_ok=True)
srcs = glob.glob('.pio/libdeps/es3c35p/lvgl/src/**/*.c', recursive=True) + \
       ['src/fonts/font_cn_14.c','src/fonts/font_cn_16.c','src/fonts/font_cn_20.c','src/fonts/font_num_28.c','src/fonts/font_num_48.c']
def comp(s):
    o = '/tmp/simobj/' + s.replace('/','_') + '.o'
    if os.path.exists(o) and os.path.getmtime(o) > os.path.getmtime(s): return None
    r = subprocess.run(['gcc','-O1','-w','-DLV_CONF_INCLUDE_SIMPLE','-Isim','-Iinclude',
                        '-I.pio/libdeps/es3c35p/lvgl','-c',s,'-o',o],
                       capture_output=True, text=True)
    return (s, r.stderr[-500:]) if r.returncode else None
with concurrent.futures.ThreadPoolExecutor(8) as ex:
    errs = [e for e in ex.map(comp, srcs) if e]
if errs:
    print(errs[:3]); sys.exit(1)
objs = glob.glob('/tmp/simobj/*.o') + glob.glob('/tmp/simobj/.*.o')
r = subprocess.run(['g++','-O1','-w','-std=c++17','-DLV_CONF_INCLUDE_SIMPLE','-Isim','-Iinclude',
                    '-I.pio/libdeps/es3c35p/lvgl','sim/sim_main.cpp','src/ui.cpp']+objs+
                   ['-lm','-o','/tmp/sim_ui'], capture_output=True, text=True)
if r.returncode: print(r.stderr[-2000:]); sys.exit(1)
PY
/tmp/sim_ui
