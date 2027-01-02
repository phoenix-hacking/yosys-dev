# Evidence Receipt: `SCA-02` (Y12 / M20)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_eboost_datapath.cc`): `22d9fb69c33a40e63a9258767c4b0aaff24a08ab51b4ec9ee5c56bcdd6252d74`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: e-boost Exact ILP E-Graphs, GOMIL/Catalan/Ling Datapaths & Z_(2^W) Groebner SCA
- Regression Tests: T54, T55

## Measured Telemetry (`Y12`)

```json
{
  "eboost_datapath": {
    "schema": "phoenix.yosys.eboost_datapath.v3",
    "zero_external_abc": true,
    "rewrite_rules": 28,
    "egraph_classes": 38,
    "egraph_merges": 19,
    "eboost_heuristic_ub": 174.4,
    "eboost_ilp_opt_cost": 174.4,
    "eboost_pruned_enodes": 3,
    "eboost_ilp_nodes": 45,
    "rtl_rewrites_applied": 2,
    "gomil_enabled": true,
    "gomil_fa_3_2": 84,
    "gomil_ha_2_2": 55,
    "gomil_stages": 4,
    "catalan_prefix_enabled": false,
    "ling_enabled": true,
    "prefix_depth": 0,
    "prefix_black_cells": 0,
    "prefix_est_arrival_ps": 0,
    "elapsed_ms": 0.383752
  },
  "sca_64bit": {
    "schema": "phoenix.yosys.sca_groebner.v3",
    "zero_external_abc": true,
    "verify_mul": true,
    "width": 64,
    "proved_zero": true,
    "gate_polys": 6114,
    "max_terms_seen": 4160,
    "final_terms": 0,
    "phase_opt_flips": 16,
    "pac_out": "/tmp/tmpb5e_nteg/y12.pac",
    "factor_gf2": true,
    "gf2_xor_before": 8,
    "gf2_xor_after": 6,
    "gf2_pairs_factored": 2,
    "elapsed_ms": 2.23233
  }
}
```
