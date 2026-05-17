#!/usr/bin/env bash
# bxm_perf_sweep.sh — Reproduce the IREE CPU perf sweep we ran on a
# Moto G Power 5G (2024) / MediaTek Dimensity 7020 / IMG PowerVR
# BXM-8-256, and record results to docs/perf_history.md.
#
# Conclusion of the May 2025 sweep: every tried-and-true IREE flag is
# neutral-or-negative on this chip vs the f32 baseline. Documented for
# anyone reproducing or extending the experiment.
#
# Prerequisites:
#   - /Users/kevin/code/iree_src/build-android/tools/iree-benchmark-module
#     cross-compiled for aarch64-linux-android (see top-level README).
#   - YOLOv8n .mlir at /tmp/yolov8n.mlir (from `iree-import-onnx
#     yolov8n.onnx -o /tmp/yolov8n.mlir`).
#   - input.bin at /tmp/input.bin (1x3x640x640 f32, raw bytes).
#   - DEV env var = adb serial of the target phone.
#   - iree-compile from the pip iree-base-compiler==3.11.0 on PATH.

set -euo pipefail

: "${DEV:?DEV=<adb-serial> required}"

MLIR=${MLIR:-/tmp/yolov8n.mlir}
INPUT=${INPUT:-/tmp/input.bin}
SHAPE=${SHAPE:-1x3x640x640xf32}
FN=${FN:-main_graph}
DEVICE_DIR=/data/local/tmp/iree
WORK=/tmp/iree_perf_sweep

mkdir -p "$WORK"
adb -s "$DEV" shell "mkdir -p $DEVICE_DIR"
adb -s "$DEV" push "$INPUT" "$DEVICE_DIR/input.bin" >/dev/null

run_one() {
  local name="$1" vmfb="$2" flags="$3"
  echo "==> $name"
  adb -s "$DEV" push "$vmfb" "$DEVICE_DIR/$(basename "$vmfb")" >/dev/null
  adb -s "$DEV" shell "cd $DEVICE_DIR && \
    ./iree-benchmark-module \
      --module=$(basename "$vmfb") \
      --device=local-task \
      $flags \
      --input=$SHAPE=@input.bin \
      --function=$FN \
      --benchmark_min_warmup_time=1.0 \
      --benchmark_repetitions=5" 2>&1 | grep "process_time/real_time_median" || true
  echo
}

# 1) f32 baseline
iree-compile "$MLIR" \
  --iree-hal-target-backends=llvm-cpu \
  --iree-llvmcpu-target-triple=aarch64-linux-android29 \
  --iree-llvmcpu-target-cpu=cortex-a78 \
  -o "$WORK/y_f32.vmfb"
run_one "f32 baseline" "$WORK/y_f32.vmfb" "--task_topology_max_group_count=6"

# 2) f32 + ARM features
iree-compile "$MLIR" \
  --iree-hal-target-backends=llvm-cpu \
  --iree-llvmcpu-target-triple=aarch64-linux-android29 \
  --iree-llvmcpu-target-cpu=cortex-a78 \
  --iree-llvmcpu-target-cpu-features=+dotprod,+i8mm,+fullfp16,+fp16fml,+bf16 \
  -o "$WORK/y_f32_feat.vmfb"
run_one "f32 + dotprod/i8mm/fullfp16/bf16" "$WORK/y_f32_feat.vmfb" "--task_topology_max_group_count=6"

# 3) f32 + ukernels=all
iree-compile "$MLIR" \
  --iree-hal-target-backends=llvm-cpu \
  --iree-llvmcpu-target-triple=aarch64-linux-android29 \
  --iree-llvmcpu-target-cpu=cortex-a78 \
  --iree-llvmcpu-enable-ukernels=all \
  --iree-llvmcpu-link-ukernel-bitcode \
  -o "$WORK/y_f32_uk.vmfb"
run_one "f32 + ukernels=all" "$WORK/y_f32_uk.vmfb" "--task_topology_max_group_count=6"

# 4) f32 → f16 demote
iree-compile "$MLIR" \
  --iree-hal-target-backends=llvm-cpu \
  --iree-llvmcpu-target-triple=aarch64-linux-android29 \
  --iree-llvmcpu-target-cpu=cortex-a78 \
  --iree-input-demote-f32-to-f16 \
  -o "$WORK/y_f16.vmfb"
run_one "f32 → f16 demote" "$WORK/y_f16.vmfb" "--task_topology_max_group_count=6"

# 5) Thread-count sweep on the baseline
for n in 1 2 4 8; do
  run_one "threads=$n (baseline)" "$WORK/y_f32.vmfb" "--task_topology_max_group_count=$n"
done

echo "Done. Compare against docs/perf_history.md."
