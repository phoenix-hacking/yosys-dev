# Evidence Receipt: `SPF-04` (Y11 / M19)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_postmap_resyn.cc`): `e7e744334d0a01511c665267646b8db97cfc4d2569e5d6c8b2b111638be57108`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: Post-Mapping Formal Resynthesis: Craig Interpolation, CODC Transduction & SPFD MaxSAT
- Regression Tests: T52, T53

## Measured Telemetry (`Y11`)

```json
{
  "schema": "phoenix.yosys.postmap_resyn.v3",
  "zero_external_abc": true,
  "craig_enabled": true,
  "transduction_enabled": true,
  "spfd_maxsat_enabled": true,
  "cells_before": 358,
  "cells_after": 300,
  "area_before_um2": 720.72,
  "area_after_um2": 605.25,
  "craig_deps_proved": 6,
  "transduction_pruned": 57,
  "spfd_windows_checked": 2,
  "spfd_windows_improved": 1,
  "lrat_written": true,
  "lrat_path": "/tmp/tmpb5e_nteg/y11.lrat",
  "elapsed_ms": 47.9108
}
```
