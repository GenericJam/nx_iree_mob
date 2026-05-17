# Perf history

## Moto G Power 5G (2024) — Dimensity 7020 — May 2025

YOLOv8n forward via IREE on-device. Times are medians; the cold ↔ thermal-throttled spread is wider than every flag I tried.

| Configuration | Cold-device | Sustained (thermal) | Notes |
|---|---|---|---|
| **f32 baseline, 6 threads** | **1.67 s** | **2.07 s** | reference number; what the CPU can actually do |
| f32 + `+dotprod +i8mm +fullfp16 +bf16` | n/a | 2.10 s | features unused for FP32 conv kernels |
| f32 + `--iree-llvmcpu-enable-ukernels=all` | n/a | 1.87 s | matches noise; ukernel dispatch overhead ~breakeven |
| f32 + `--iree-input-demote-f32-to-f16` | n/a | 2.02 s | A78 vector ops have no FP16 throughput advantage |
| Dynamic INT8 quant (weight-only) | n/a | 2.47 s | runtime dequant overhead swamps INT8 savings |
| Static INT8 quant (QDQ, MinMax calibration) | n/a | 2.18 s | IREE's QDQ→sdot/smmla lowering doesn't fuse the quant ops away for ONNX-imported models |

### Thread-count sweep (f32 baseline)

| Threads | Time | Notes |
|---|---|---|
| 1 | 3.37 s | single big core |
| 2 | 1.78 s | both A78s active |
| 4 | ~2.3 s | A55s join, fight for cache |
| 6 | 1.74 s | default; near-optimal |
| 8 | 2.07 s | A55 thrashing |

### Why these "obvious wins" fail on this chip

* **FP16**: Cortex-A78 does FP16 vector ops at the same throughput as FP32 (same 128-bit NEON pipe). FP16 saves memory bandwidth, but YOLOv8n's working set fits in L2.
* **INT8**: would be a real win IF IREE's compiler folded ONNX QDQ ops into native `linalg.quantized_matmul` lowerings that use `sdot`/`smmla`. It doesn't — the dequant ops persist at runtime and their cost exceeds the INT8 savings. Static (QDQ) is closer to working than dynamic, but still net-negative.
* **Ukernels / CPU features**: only meaningful when the compiler picks a kernel that uses them. For FP32 conv on Cortex-A78, the default kernel already wins.

### Device-side throttling (sustained inference)

```
cpu0..cpu5: 2.0 GHz max → throttled to ~1.8 GHz (90%) under load
cpu6..cpu7: 2.2 GHz max → throttled to ~1.95 GHz (89%) under load
CPU temp:   ~54 °C during sustained inference (Android thermal status 0 = "nominal" though throttling is active)
```

The ~10% sustained freq reduction matches the ~20% slower thermal time (1.67s cold → 2.07s sustained — extra overhead from cache pressure + scheduling).

### Conclusion

IREE FP32 + multi-core CPU has extracted essentially everything this chip's general-purpose compute can give. Further gains require leaving IREE for hardware-specific paths:

1. **MediaTek APU / NeuroPilot Neuron delegate** — the chip's NPU is unused. Pre-installed libraries (`/vendor/lib64/libneuron_runtime.5.so`, `/system_ext/lib64/libneuron_graph_delegate.mtk.so`) suggest the TFLite-delegate path is the intended entry. Estimated 200–500 ms.
2. **Different device** (Vulkan-1.3 capable). Same IREE artifact, much better silicon — estimated 100–200 ms on a Pixel 8/9 or Snapdragon 8 Gen 2+.

Sweep script: `scripts/bxm_perf_sweep.sh` (reproduces this table).
