#!/bin/bash
# Structurizer evaluation (docs/reports/structurizer-eval.md).
#
#   tools/cfg-eval/run.sh <out dir> [count seed]
#
# Uses the build's larpvk_cfg_eval (EVAL=<path> to override; dxil-spirv is
# fetched by the main CMake build), writes the test
# modules to <out dir> (must not exist), validates them with spirv-val and
# runs each on the GPU with `larpvk_rig cfg`. Without count/seed it runs the
# hand-written shapes; with "heap" in place of count it writes heap.spv, the
# rig's descriptor-heap shader built through SPIRVModule (run it with
# `larpvk_rig heap <out>/heap.spv`). Environment: CFG_PHI=1 (values as SSA phis),
# CFG_FWD=1 (forward-biased graphs), CFG_MAX=<blocks> (default 20),
# CFG_BUILDER=1 (through larpvk::emit::Builder),
# RIG=<path to larpvk_rig> (default build/rig/larpvk_rig), VALIDATE=--validate.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1
RIG=${RIG:-$HERE/../../build/rig/larpvk_rig}
EVAL=${EVAL:-$HERE/../../build/tools/cfg-eval/larpvk_cfg_eval}

mkdir "$OUT"
if [ "${2:-}" = heap ]; then
    "$EVAL" "$OUT" heap
    spirv-val --target-env vulkan1.4 "$OUT/heap.spv"
    "$RIG" ${VALIDATE:-} heap "$OUT/heap.spv"
    exit
fi
"$EVAL" "$OUT" ${2:+"$2" "$3"} | grep -vE "structurized, " || true
invalid=0
mismatch=0
for f in "$OUT"/*.spv; do
    spirv-val --target-env vulkan1.3 "$f" >/dev/null 2>&1 || { invalid=$((invalid + 1)); echo "invalid: $f"; }
    "$RIG" ${VALIDATE:-} cfg "$f" >"$OUT/last.txt" 2>&1 || { mismatch=$((mismatch + 1)); tail -3 "$OUT/last.txt"; }
done
echo "modules: $(ls "$OUT"/*.spv | wc -l), spirv-val invalid: $invalid, GPU mismatch: $mismatch"
[ $invalid -eq 0 ] && [ $mismatch -eq 0 ]
