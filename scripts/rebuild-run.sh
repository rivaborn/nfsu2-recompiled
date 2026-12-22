#!/usr/bin/env bash
# Regenerate the C (when catalog/config/pcrecomp changed), build, run.
set -e
cd "$(dirname "$0")/.."
W=../work
if [ "${RELIFT:-0}" = 1 ]; then
  python scripts/call_effects.py $W/SPEED2.analysis.exe $W/catalog.json $W/call_effects.json
  python scripts/run_lift.py lift $W/SPEED2.analysis.exe $W/catalog.json src/recomp/gen --split 400 \
      --effects $W/call_effects.json --hot config/hot.txt
fi
scripts/build.sh
scripts/run.sh "$@"
