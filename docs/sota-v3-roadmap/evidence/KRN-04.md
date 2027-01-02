# Evidence Receipt: `KRN-04` (Y9 / M17)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_arena_opt.cc`): `0bd9928eee4c42db1ed3de57f17fa0541752a9140e3d7871ed0cef7e3a650ee9`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: Zero-Copy FlatGraphArena Pass Substrate & L1-Blocked Sparse SIMD/GPU FRAIG
- Regression Tests: T48, T49

## Measured Telemetry (`Y9`)

```json
{
  "arena_1m": {
    "schema": "phoenix.yosys.arena_opt.v3",
    "bench_mode": true,
    "core_bytes_per_node": 16,
    "core_arena_mb": 15.2627,
    "nodes_before": 1000000,
    "nodes_after": 173610,
    "const_folded": 826365,
    "strash_merged": 25,
    "balanced_trees": 10764,
    "max_level_before": 0,
    "max_level_after": 0,
    "elapsed_ms": 55.7914
  },
  "fraig_default": {
    "schema": "phoenix.yosys.simd_fraig.v2",
    "accel_tier": "avx512",
    "zero_external_abc": true,
    "rounds": 4,
    "odc_depth": 4,
    "l1_blocked": false,
    "sparse_dirty": false,
    "sparse_nodes_skipped": 0,
    "sparse_skip_pct": 0,
    "sim_1b_equiv_gevals_per_sec": 1.08462,
    "nodes_before": 19991,
    "nodes_after": 1237,
    "total_pairs": 201111540,
    "candidate_pairs": 6888,
    "false_candidate_filter_rate_pct": 99.9966,
    "odc_pruned": 273,
    "sat_calls": 6888,
    "sat_unsat_merges": 4482,
    "sat_cex_splits": 2406,
    "sim_ms": 5.09009,
    "sim_gevals_per_sec": 128.694,
    "elapsed_ms": 3194.1
  },
  "fraig_l1_sparse": {
    "schema": "phoenix.yosys.simd_fraig.v2",
    "accel_tier": "avx512",
    "zero_external_abc": true,
    "rounds": 4,
    "odc_depth": 4,
    "l1_blocked": true,
    "sparse_dirty": true,
    "sparse_nodes_skipped": 44052,
    "sparse_skip_pct": 15.7399,
    "sim_1b_equiv_gevals_per_sec": 1.24839,
    "nodes_before": 19991,
    "nodes_after": 1237,
    "total_pairs": 201111540,
    "candidate_pairs": 6888,
    "false_candidate_filter_rate_pct": 99.9966,
    "odc_pruned": 273,
    "sat_calls": 6888,
    "sat_unsat_merges": 4482,
    "sat_cex_splits": 2406,
    "sim_ms": 2.64839,
    "sim_gevals_per_sec": 247.345,
    "elapsed_ms": 3180.09
  }
}
```
