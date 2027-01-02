# Evidence Receipt: `PAR-05` (Y1 / M9)

Status: ACCEPTED

- **Wave / Milestone:** `Y1` / `M9` — Ultra-Scale 100M+-Gate Kernel, CSR/SoA FlatGraphArena & Heterogeneous Build Dispatch
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `9123c7fc34e748e7fdeba1a2b66a3c93843398672f82845d0220f7ce1e20817f`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `kernel/flat_arena.h`, `kernel/flat_arena.cc`, `kernel/packed_sig.h`, `kernel/work_stealing_pool.h`, `kernel/phoenix_accel.h`, `kernel/phoenix_accel.cc`, `CMakeLists.txt`
- **CLI Passes:** `phoenix_arena_sync`, `phoenix_accel_probe`
- **Regression Tests:** `T32, T33` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y1`)

```json
{
  "arena_10m": {
    "arena_sha256": "277855c93f64e61da06f0ac90a09125810884d7424e5261f88a83edc8ce5c9b3",
    "build_ms": 201.515,
    "core_arena_mb": 152.588,
    "core_bytes_per_node": 16,
    "deterministic_hash64": "561a23d69afe80ba",
    "elapsed_ms": 4139.08,
    "epoch_sigmap_hits": 3,
    "epoch_sigmap_rebuilds": 2,
    "interner_ok": true,
    "interner_unique": 4096,
    "levels_ms": 202.258,
    "max_level": 31,
    "mmap_load_ms": 0,
    "mmap_roundtrip_ok": true,
    "mmap_save_ms": 3705.75,
    "module": "",
    "num_dffs": 0,
    "num_edges": 22497053,
    "num_nodes": 10000000,
    "num_pis": 1024,
    "num_pos": 512,
    "packed_sig_bytes": 48,
    "packed_sig_chunks": 3,
    "packed_sig_ok": true,
    "schema": "phoenix.yosys.arena_sync.v2",
    "threads_requested": 0,
    "total_arena_mb": 362.374
  },
  "isa_tiers": {
    "avx2": {
      "all_passed": true,
      "auto_selected_tier": "avx512",
      "cpu_isa": {
        "avx2": true,
        "avx512bw": true,
        "avx512f": true,
        "avx512vbmi": true,
        "avx512vl": true,
        "avx512vpopcntdq": true,
        "bmi2": true,
        "fma": true,
        "gfni": true
      },
      "cuda": {
        "available": false,
        "device_count": 0
      },
      "opencl": {
        "available": true,
        "compute_units": 4,
        "device": "cpu-skylake-avx512-INTEL(R) XEON(R) PLATINUM 8581C CPU @ 2.10GHz",
        "is_gpu": false,
        "local_mem_bytes": 524288,
        "platform": "Portable Computing Language"
      },
      "schema": "phoenix.yosys.accel_probe.v2",
      "selftest_words": 8192,
      "tier_results": [
        {
          "elapsed_ms": 0.087698,
          "max_nldm_diff": 0,
          "mismatches": 0,
          "popcnt_match": true,
          "tier": "scalar"
        },
        {
          "elapsed_ms": 0.090509,
          "max_nldm_diff": 1.90735e-06,
          "mismatches": 0,
          "popcnt_match": true,
          "tier": "avx2"
        },
        {
          "elapsed_ms": 0.069467,
          "max_nldm_diff": 1.90735e-06,
          "mismatches": 0,
          "popcnt_match": true,
          "tier": "avx512"
        },
        {
          "elapsed_ms": 41.3023,
          "max_nldm_diff": 1.90735e-06,
          "mismatches": 0,
          "popcnt_match": true,
          "tier": "opencl"
        }
      ]
    },
    "avx512": {
      "all_passed"
```
