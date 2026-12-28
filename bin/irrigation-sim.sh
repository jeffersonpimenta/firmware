#!/usr/bin/env bash
# Irrigation farm simulator: builds the firmware for the bench in a 32-bit container and runs the scenarios.
#   bin/irrigation-sim.sh [smoke|stress|soak] [extra pytest arguments]     ASAN=1 for the memory-checking build
set -euo pipefail

battery=${1:-smoke}
shift || true
root=$(cd "$(dirname "$0")/.." && { pwd -W 2>/dev/null || pwd; })
env=native-irrigation-sim${ASAN:+-asan}
export MSYS_NO_PATHCONV=1

docker build -q --platform linux/386 -t irrigation-sim -f "$root/test/irrigation_sim/Dockerfile" "$root/test/irrigation_sim" >/dev/null
docker run --rm --name "${NAME:-irrigation-sim}" --platform linux/386 --cap-add SYS_PTRACE ${MEMORY:+--memory "$MEMORY"} -e ENVN="$env" -e BATTERY="$battery" -e JOBS="${JOBS:-3}" \
    -v "$root:/src:ro" -v irrig_sim_build:/build irrigation-sim bash /src/test/irrigation_sim/run.sh "$@"
