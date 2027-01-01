#!/bin/sh
# Builds bin/totd on Linux (experimental). Needs gcc, cmake and a make tool;
# with the SDL2 development package the game gets a window and sound,
# without it this builds a headless program for unattended runs.
#   ./build.sh                    build
#   ./build.sh -DTOTD_HEADLESS=ON force the headless build
# TOTD_BUILD_DIR=dir puts the object files somewhere else (default build/linux).
set -e
cd "$(dirname "$0")"
command -v cmake >/dev/null 2>&1 || { echo "cmake was not found. Install it (sudo apt install cmake), or: pip install cmake ninja"; exit 1; }
if [ ! -f src/game/dispatch_table.c ]; then
  echo "The recompiled game code is missing. Run: python3 tools/setup.py <folder with your .gdi>"
  exit 1
fi
if ! grep -q func_8C05B114_orig include/game/game_functions.h 2>/dev/null; then
  echo "The game code was recompiled by an older version of this port. Run: python3 tools/setup.py --only recompile"
  exit 1
fi
if ! grep -q func_8C0525EA_orig include/game/game_functions.h 2>/dev/null; then
  python3 tools/instrument.py
fi
B=${TOTD_BUILD_DIR:-build/linux}
GEN=
command -v ninja >/dev/null 2>&1 && GEN="-G Ninja"
cmake -S . -B "$B" $GEN -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$B" --parallel
mkdir -p bin
cp "$B/totd" bin/totd
echo "Built bin/totd"
