# Evidence Receipt: `PDH-01` (Y13 / M21)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_hetero_sta.h`): `3f9f0d9dc0bde4b382004e5e848c040dceabe8a6299ca334fe34705dadbd7eae`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: Tropical LSE Adjoint Sensitivity & GP / Restarted Halpern PDHG Physical Optimization
- Regression Tests: T56, T57

## Measured Telemetry (`Y13`)

```json
{
  "schema": "phoenix.yosys.diff_phy_opt.v3",
  "zero_external_abc": true,
  "accel_tier": "avx512",
  "tau_ps": 10,
  "pdhg_iters": 120,
  "pdhg_restarts": 3,
  "adjoint_max_rel_err": 4.72875e-07,
  "wns_before_ps": -3685.42,
  "wns_after_ps": -3263.43,
  "wpd_before_ps": 4285.42,
  "wpd_after_ps": 3863.43,
  "wns_hold_ps": 33.2832,
  "leakage_before_nw": 332,
  "leakage_after_nw": 332,
  "cells_resized": 1,
  "steiner_hf_nets": 38,
  "elapsed_ms": 363.003
}
```
