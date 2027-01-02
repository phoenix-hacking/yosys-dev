# Evidence Receipt: `RWR-01` (Y2 / M10)

Status: ACCEPTED

- **Wave / Milestone:** `Y2` / `M10` — Bit-Parallel AVX-512 & GPU FRAIGing, ODC SAT-Sweeping & Level-Parallel DAG Rewriting
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `6489b9a07e0cb47eeb0671ff4c5fc7a7ac6a474c20d1a389acc8de430d84131f`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `passes/phoenix/phoenix_simd_fraig.cc`, `passes/phoenix/phoenix_gpu_rewrite.cc`, `passes/phoenix/phoenix_mig_xag.cc`
- **CLI Passes:** `phoenix_simd_fraig`, `phoenix_gpu_rewrite`
- **Regression Tests:** `T34, T35` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y2`)

```json
{
  "fraig_avx512": {
    "accel_tier": "avx512",
    "candidate_pairs": 6888,
    "elapsed_ms": 3334.46,
    "false_candidate_filter_rate_pct": 99.9966,
    "nodes_after": 1237,
    "nodes_before": 19991,
    "odc_depth": 4,
    "odc_pruned": 273,
    "rounds": 4,
    "sat_calls": 6888,
    "sat_cex_splits": 2406,
    "sat_unsat_merges": 4482,
    "schema": "phoenix.yosys.simd_fraig.v2",
    "sim_gevals_per_sec": 171.671,
    "sim_ms": 3.81582,
    "total_pairs": 201111540,
    "zero_external_abc": true
  },
  "fraig_scalar": {
    "accel_tier": "scalar",
    "candidate_pairs": 6888,
    "elapsed_ms": 3325.08,
    "false_candidate_filter_rate_pct": 99.9966,
    "nodes_after": 1237,
    "nodes_before": 19991,
    "odc_depth": 4,
    "odc_pruned": 273,
    "rounds": 4,
    "sat_calls": 6888,
    "sat_cex_splits": 2406,
    "sat_unsat_merges": 4482,
    "schema": "phoenix.yosys.simd_fraig.v2",
    "sim_gevals_per_sec": 32.9015,
    "sim_ms": 19.9099,
    "total_pairs": 201111540,
    "zero_external_abc": true
  },
  "gpu_rewrite": {
    "accel_tier": "avx512",
    "choices_enabled": true,
    "choices_recorded": 27,
    "deterministic_hash64": "0bfaf876dd8ee781",
    "elapsed_ms": 30.1254,
    "max_level_after": 42,
    "max_level_before": 42,
    "mode": "balance",
    "nodes_after": 907,
    "nodes_before": 907,
    "rewrites_applied": 27,
    "schema": "phoenix.yosys.gpu_rewrite.v2",
    "zero_external_abc": true
  }
}
```
