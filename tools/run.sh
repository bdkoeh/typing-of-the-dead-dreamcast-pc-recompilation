#!/bin/bash
# Development helper (Git Bash): tools/run.sh [seconds] [-nobuild]
# Builds, runs the game for a while and leaves the log in build/run.log.
cd "$(dirname "$0")/.."
SECS=${1:-20}
mkdir -p build/shots
if [ "$2" != "-nobuild" ]; then
  cmd //c build.cmd > build/build.log 2>&1 || { echo BUILD FAILED; grep -E "error|FAILED" build/build.log | cut -c1-240 | head -20; exit 1; }
fi
timeout "$SECS" build/cmake/totd.exe disc > build/run.log 2>&1
echo "exit=$? lines=$(wc -l < build/run.log)"
