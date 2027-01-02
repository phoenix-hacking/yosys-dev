# Evidence Receipt: `NPN-02` (Y3 / M11)

Status: ACCEPTED

- **Wave / Milestone:** `Y3` / `M11` — Vectorized K=6..10 Priority-Cut, AVX-512VBMI/GFNI NPN Matching & Dual-Output Supergate Mapper
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `b99c845064538c4eb2e51399ce78651ccf3a805d9d944bf25675ce1c4aee053f`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `passes/phoenix/phoenix_supergate_lib.h`, `passes/phoenix/phoenix_supergate_lib.cc`, `passes/phoenix/phoenix_cut_mapper.cc`, `passes/phoenix/phoenix_csa_share.cc`
- **CLI Passes:** `phoenix_supergate_gen`, `phoenix_cut_map`
- **Regression Tests:** `T36, T37` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y3`)

```json
{
  "cut_map_k9": {
    "accel_tier": "avx512",
    "aig_nodes": 578,
    "choice_nodes_seen": 0,
    "choices_enabled": true,
    "cmpr42_cells_available": 0,
    "cuts_enumerated": 6047,
    "drive_resized": 139,
    "dual_output_arith_enabled": true,
    "dual_output_arith_matched": 16,
    "elapsed_ms": 57.4579,
    "est_arrival_ps": 370.95,
    "fa_cells_available": 1,
    "ha_cells_available": 1,
    "liberty": "/tmp/phx_bench_g71ij8sf/multivt.lib",
    "lut_k": 9,
    "mapped_stdcells": 1034,
    "modules": [
      {
        "aig_nodes": 578,
        "cuts_enumerated": 5955,
        "drive_resized": 139,
        "est_arrival_ps": 370.95,
        "mapped_stdcells": 1018,
        "name": "\\dp_top",
        "total_area_um2": 958.45
      }
    ],
    "npn9_canon_calls": 304,
    "npn_classes_loaded": 4,
    "recovery_iters": 2,
    "schema": "phoenix.yosys.cut_map.v1",
    "simd_bloom_batches": 0,
    "stdcells_loaded": 8,
    "supergate_cache_hit": true,
    "supergates_enabled": true,
    "supergates_loaded": 9,
    "supergates_v2_loaded": 24,
    "target": "delay",
    "threads": 4,
    "throughput_gates_per_sec": 11660.7,
    "total_area_um2": 958.45,
    "wide_cuts_enumerated": 92,
    "zero_external_abc": true
  },
  "multivt_supergates": {
    "accel_tier": "avx512",
    "cache_reload_ok": true,
    "cap_to_ff": 1,
    "cells_loaded": 10,
    "cmpr42_cells": 0,
    "elapsed_ms": 32.9577,
    "fa_cells": 1,
    "ha_cells": 1,
    "leak_to_nw": 1,
    "lib_name": "phx_sota_v2_bench",
    "max_depth": 3,
    "max_k": 9,
    "npn6_classes": 4,
    "npn_selftest_cases": 256,
    "npn_selftest_ok": true,
    "schema": "phoenix.yosys.supergate_gen.v2",
    "source_sha256": "3520fd3aa48c653a9d7cd413bae47c7fa5c79bb9f90a903193b4acc422a30890",
    "supergates_compiled": 24,
    "time_to_ps": 1
  },
  "pdk_supergates": {
    "mock28": {
      "accel_tier": "avx512",
      "cache_reload_ok": true,
      "cap_to_ff": 1,
      "cells_loaded": 39,
      "cmpr42_cells": 0,
      "elapsed_ms": 41.068,
      "fa_cells": 3,
      "ha_cells": 0,
      "leak_to_nw": 0.001,
      "lib_name": "open_liberate_mock28_tt_25c",
      "max_depth": 2,
      "max_k": 6,
      "npn6_classes": 13,
      "npn_selftest_cases": 0,
      "npn_selftest_ok": true,
      "schema": "phoenix.yosys.supergate_gen.v2",
      "source_sha256": "76411621736cd43d109e278fd172d5b03060f434e90e279c2
```
