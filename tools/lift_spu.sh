#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

PYTHON=".venv/bin/python"
if [ ! -f "$PYTHON" ]; then
    PYTHON="python3"
fi

echo "Lifting SPU images for Kamen Rider: Battride War..."
"$PYTHON" ps3recomp/tools/build_spu_workloads.py \
    --images spu/images \
    --lifted spu \
    --out spu/spu_workloads.c \
    --register-fn krbw_spu_register_all \
    --constructor \
    --title krbw "$@"

echo "SPU lift complete."
