# nx_iree_mob

Minimal Erlang NIF wrapping the [IREE](https://iree.dev) runtime — the
plumbing that lets BEAM apps load precompiled `.vmfb` modules and
invoke them on whatever HAL backend IREE was built with (Vulkan, Metal,
CPU LLVM, CUDA, HIP).

## Why

Hand-rolled GPU shaders (see [NxVulkan](https://github.com/GenericJam/nx_vulkan))
are a teaching exercise. For real cross-platform GPU compute in Elixir,
the right architecture is industrial: a compiler that lowers Nx /
StableHLO / ONNX to optimal shader code per target. IREE is that
compiler. This crate is the smallest wrapper that makes IREE's
runtime callable from BEAM.

## Status

| Surface | State |
|---|---|
| **Mac**: NIF compiles, loads, runs YOLOv8n at **~25ms / inference** through Metal-SPIR-V | ✅ working |
| **Android arm64**: NIF cross-compiles to a 7.8 MB `.so` | ✅ working |
| **Android arm64**: standalone `iree-run-module` runs YOLOv8n at **~1.67s / inference** on the Moto BXM-8-256 CPU | ✅ working |
| **Android arm64**: dynamically loading the NIF into Mob's running BEAM | ⏸ blocked: Bionic's `dlopen` can't resolve `enif_*` cross-`.so` boundaries (same wall NxVulkan hit) |

The last piece is the integration story, not the runtime. Diagnostic
trail confirmed:

1. `/data/local/tmp/*.so` won't `dlopen` from app processes —
   Android SELinux rule (`Permission denied` on segment 2 map).
   Fix: put the .so under the app's own `/data/data/<pkg>/files/`.
2. With the .so in the right place it maps fine, then fails on
   `cannot locate symbol "enif_open_resource_type"`. The launcher
   (`libnxeigen_probe.so`) DOES export all 176 `enif_*` symbols
   (`llvm-nm -D --defined-only | grep -c "T enif_"` = 176), but
   Android's strict linker namespaces mean dlopen'd `.so`'s can't
   reach them without an explicit `DT_NEEDED` dependency.

Three fix patterns:

* **Mob static-NIF integration (recommended)** — extend mob_dev's
  existing rustler/Zig pipeline to handle C-NIF-with-libs. The NIF
  source + IREE's static libs get linked INTO the launcher binary
  alongside ERTS, so symbol resolution is just normal linking. No
  dlopen, no Bionic namespace games. Same pattern that already
  works for nx_vulkan.
* **rustler-PR-#726-style runtime resolution** — at NIF load,
  `dlsym(RTLD_DEFAULT, "enif_xxx")` for every API call, route
  through function pointers. Works around Bionic; LOTS of
  boilerplate for 30+ enif_* functions.
* **Add launcher .so as `DT_NEEDED` of libiree_nif.so** — fragile,
  the launcher path is APK-versioned.

## Build

### Mac (host)

```bash
# IREE source tree expected at /Users/<you>/code/iree_src
# Build the IREE runtime (one-time, ~10 min):
cd /path/to/iree_src
mkdir -p build-mac && cd build-mac
cmake -GNinja \
  -DIREE_BUILD_COMPILER=OFF \
  -DIREE_BUILD_TESTS=OFF -DIREE_BUILD_SAMPLES=OFF \
  -DIREE_HAL_DRIVER_DEFAULTS=OFF \
  -DIREE_HAL_DRIVER_METAL=ON \
  -DIREE_HAL_DRIVER_LOCAL_SYNC=ON \
  -DIREE_HAL_DRIVER_LOCAL_TASK=ON \
  -DCMAKE_BUILD_TYPE=Release ..
ninja iree_runtime_unified

# Build the NIF
cd /path/to/nx_iree_mob
make                  # → priv/native/libiree_nif.so
```

### Android (cross-compile)

```bash
# Same Vulkan-capable IREE build for android-aarch64.
# CMake 4.x is too new for the NDK r27 Android module; use CMake 3.31:
curl -LO https://github.com/Kitware/CMake/releases/download/v3.31.5/cmake-3.31.5-macos-universal.tar.gz
tar xf cmake-3.31.5-macos-universal.tar.gz
CMAKE=./cmake-3.31.5-macos-universal/CMake.app/Contents/bin/cmake

export ANDROID_NDK=/path/to/ndk/27.2.12479018
cd /path/to/iree_src
mkdir -p build-android && cd build-android
$CMAKE -GNinja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DIREE_BUILD_COMPILER=OFF \
  -DIREE_BUILD_TESTS=OFF -DIREE_BUILD_SAMPLES=OFF \
  -DIREE_HAL_DRIVER_DEFAULTS=OFF \
  -DIREE_HAL_DRIVER_VULKAN=ON \
  -DIREE_HAL_DRIVER_LOCAL_SYNC=ON \
  -DIREE_HAL_DRIVER_LOCAL_TASK=ON \
  -DCMAKE_BUILD_TYPE=Release ..
ninja iree-run-module iree-benchmark-module iree_runtime_unified

# Build the NIF (cross)
cd /path/to/nx_iree_mob
make android          # → priv/android/libiree_nif.so
```

## Usage

```elixir
{:ok, m} = NxIreeMob.load_module(:metal, File.read!("yolov8n.vmfb"))

{:ok, out_bytes} =
  NxIreeMob.call(m, "module.main_graph",
    [{[1, 3, 640, 640], :f32, File.read!("input.bin")}])

# out_bytes is the raw f32 binary, ready for
#   Nx.from_binary(out_bytes, :f32, ...)

:ok = NxIreeMob.release_module(m)
```

Drivers depend on what IREE was built with: `:local_sync`,
`:local_task` (multi-thread CPU), `:vulkan`, `:metal`, `:cuda`,
`:hip`. The `--device=` flag of `iree-benchmark-module` accepts the
same strings.

## The Mob-integration gap

Cross-compiling the `.so` is done; making it loadable inside a Mob app
on Android is the remaining gap. Two paths:

### Path A: Mob static-NIF integration (recommended)

mob_dev already cross-compiles rustler NIFs as `static` (linked into
the app launcher binary, ERTS symbols resolved at link time, no
dlopen). It currently expects either:

* `c_src/<name>.c` for tiny single-file C NIFs (assumed to need no extra libs)
* `native/<name>/Cargo.toml` for rustler crates

Neither template fits "C NIF that links against a pile of
external static libraries." mob_dev would need a new entry shape,
e.g.:

```elixir
config :mob_dev,
  static_nifs: [
    %{
      module: :iree_nif,
      kind: :c_with_libs,
      source: "c_src/iree_nif.c",
      include_dirs: ["/path/to/iree_src/runtime/src"],
      defines: ["IREE_ALLOCATOR_SYSTEM_CTL=iree_allocator_libc_ctl"],
      static_libs: "/path/to/iree_src/build-android/runtime/**/lib*.a"
    }
  ]
```

with the mob_dev build pipeline globbing the libs, compiling the .c
against them, and linking everything into the app's main binary
alongside ERTS so symbols resolve.

This is the same architectural pattern that already works for
nx_vulkan; the extension is just "handle the multi-library case."

### Path B: dynamic load with proper symbol resolution

Equivalent to the rustler PR #726 fix, but applied to plain C NIFs:
the launcher binary needs `-Wl,--export-dynamic` so dlopen'd libs can
resolve `enif_*` via `dlsym(RTLD_DEFAULT, ...)`. Mob's launcher may
already do this for rustler's sake; if so, this path may "just work"
with one more configuration tweak.

Worth checking before committing to path A.

## Numbers (so far)

| Device | Path | YOLOv8n forward |
|---|---|---|
| Mac M4 Pro | IREE → Metal-SPIR-V via this NIF | **~25 ms** |
| Mac M4 Pro | IREE → Metal-SPIR-V via `iree-benchmark-module` | **21.6 ms** |
| Mac M4 Pro | IREE → CPU (LLVM, multi-thread) | ~600 ms |
| Moto BXM-8-256 | IREE → CPU (LLVM, 6 cores) via `iree-benchmark-module` | **1.67 s** |
| Moto BXM-8-256 | IREE → Vulkan | ✗ blocked (PowerVR driver only Vulkan 1.1; IREE needs 1.3) |
| Moto BXM-8-256 | hand-rolled NxVulkan shaders | 3.9 s |
| Pixel/Snapdragon flagship (estimated) | IREE → Vulkan-SPIR-V | ~100–200 ms (untested) |

The headline: **even on a budget Android, IREE's CPU codegen beats
our hand-rolled GPU shaders by 2.3×.** On any device with Vulkan 1.3
(every flagship Android), IREE's Vulkan path would unlock another
~5–10× to put us in real-time territory.

## License

Apache 2.0.
