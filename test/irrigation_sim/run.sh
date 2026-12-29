#!/usr/bin/env bash
# Runs inside the container of bin/irrigation-sim.sh. SKIP_BUILD=1 runs the last build.
set -euo pipefail
work=/build/$ENVN
if [ -z "${SKIP_BUILD:-}" ]; then
    mkdir -p "$work"
    # Only changed files are touched, so that the build stays incremental
    python3 /src/test/irrigation_sim/sync.py /src "$work"
    cd "$work"
    SCONSFLAGS=-k PLATFORMIO_CORE_DIR=/build/pio platformio run -s -j "$JOBS" -e "$ENVN"
fi
export IRRIGATION_SIM_PROGRAM
IRRIGATION_SIM_PROGRAM=$(find "$work/.pio/build/$ENVN" -maxdepth 1 -type f -perm -u+x -size +1M | head -1)
export IRRIGATION_SIM_OUT=/build/out
cd /src/test/irrigation_sim
exec python3 -m pytest -p no:cacheprovider -q -m "$BATTERY" -n "$JOBS" --durations=5 "$@"
