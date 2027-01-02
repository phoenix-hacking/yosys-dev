# Evidence Receipt: `LRS-05` (Y5 / M13)

Status: ACCEPTED

- **Wave / Milestone:** `Y5` / `M13` — Physical-Aware Timing Closure: Delay-Aware E-Graphs, Lagrangian Sizing/Multi-Vt & Skew/Hold Retiming
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `49c56f2bd9b03be27651e48292883324440d7386ecac8a8c29784b2d82c39d8f`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `passes/phoenix/phoenix_esyn_qor.cc`, `passes/phoenix/phoenix_lagrangian_sizer.cc`, `passes/phoenix/phoenix_egraph_opt.cc`, `passes/phoenix/phoenix_datapath_retime.cc`, `passes/phoenix/phoenix_ispatial_mbff.cc`
- **CLI Passes:** `phoenix_esyn_qor`, `phoenix_lagrangian_sizer`, `phoenix_skew_retime`
- **Regression Tests:** `T40, T41` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y5`)

```json
{
  "esyn": {
    "assoc_rotations": 0,
    "delay_reduction_pct": 35.9788,
    "elapsed_ms": 0.068053,
    "est_word_at_after_ps": 242,
    "est_word_at_before_ps": 378,
    "mode": "delay",
    "mux_hoists": 1,
    "pcr_pin_swaps": 0,
    "rudy_weight": 0.05,
    "schema": "phoenix.yosys.esyn_qor.v2",
    "strength_reductions": 1
  },
  "lagrangian_sizer_closure": {
    "accel_tier": "avx512",
    "buffers_inserted": 0,
    "cells_swapped": 2,
    "elapsed_ms": 17.3428,
    "families_grouped": 6,
    "gates_cloned": 0,
    "hold_guard_ps": 5,
    "iters": 6,
    "leakage_after_nw": 123,
    "leakage_before_nw": 51,
    "leakage_reduction_pct": -141.176,
    "schema": "phoenix.yosys.lagrangian_sizer.v2",
    "tns_after_ps": 0,
    "tns_before_ps": -16.6014,
    "wns_after_ps": 1.78889,
    "wns_before_ps": -16.6014
  },
  "lagrangian_sizer_leakage": {
    "accel_tier": "avx512",
    "buffers_inserted": 0,
    "cells_swapped": 3,
    "elapsed_ms": 17.7567,
    "families_grouped": 6,
    "gates_cloned": 0,
    "hold_guard_ps": 5,
    "iters": 6,
    "leakage_after_nw": 23,
    "leakage_before_nw": 51,
    "leakage_reduction_pct": 54.902,
    "schema": "phoenix.yosys.lagrangian_sizer.v2",
    "tns_after_ps": 0,
    "tns_before_ps": 0,
    "wns_after_ps": 1.43952,
    "wns_before_ps": 38.3986
  },
  "skew_retime": {
    "cross_domain_blocked": 0,
    "ffs_fenced_upf": 0,
    "formal_status": "PASS_PROVED",
    "hold_margin_ps": 5,
    "hold_violations": 0,
    "max_skew_ps": 30,
    "period_after_ps": 12.8,
    "period_before_ps": 16,
    "sat_clauses": 136,
    "sat_method": "EZMINISAT_UNSAT_PROVED",
    "sat_vars": 59,
    "schema": "phoenix.yosys.skew_retime_cert.v1",
    "skew_assignments": [
      {
        "ff": "$procdff$7",
        "module": "\\pipe_top",
        "skew_ps": 0
      },
      {
        "ff": "$procdff$6",
        "module": "\\pipe_top",
        "skew_ps": -3.2
      },
      {
        "ff": "$procdff$5",
        "module": "\\pipe_top",
        "skew_ps": -5.39999
      }
    ],
    "total_ffs": 3,
    "upf_fence_violations": 0
  }
}
```
