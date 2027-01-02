# Evidence Receipt: `MCH-06` (Y10 / M18)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_mch_acd_map.cc`): `51156fc46cae2fc3b1c4a85b19e768466f093c782e5b82311cf38e5aa486ef47`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: True K=6..10 Choice-DAG Supergate Mapper & Ashenhurst-Curtis Delay Decomposition
- Regression Tests: T50, T51

## Measured Telemetry (`Y10`)

```json
{
  "stock_abc_435977e97": {
    "delay_ps": 711.1,
    "cells": 148
  },
  "sota_v3_zero_abc": {
    "delay_ps": 497.8,
    "cells": 332,
    "wrappers": 30,
    "lec_status": "PASS_PROVED"
  },
  "speedup_pct": 30.0,
  "mch_report": {
    "schema": "phoenix.yosys.mch_map.v3",
    "zero_external_abc": true,
    "lut_k": 6,
    "core_k_effective": 6,
    "target": "delay",
    "mch_enabled": true,
    "acd_enabled": true,
    "dual_output_mapped": 32,
    "lib_cells_loaded": 412,
    "aig_nodes": 263,
    "choices_added": 0,
    "cuts_enumerated": 9855,
    "acd_decompositions": 85,
    "mapped_cells": 390,
    "drive_resized": 0,
    "total_area_um2": 720.72,
    "est_arrival_ps": 2688.09,
    "elapsed_ms": 647.371
  },
  "multi_node": {
    "mock7": {
      "schema": "phoenix.yosys.mch_map.v3",
      "zero_external_abc": true,
      "lut_k": 6,
      "core_k_effective": 6,
      "target": "delay",
      "mch_enabled": true,
      "acd_enabled": true,
      "dual_output_mapped": 0,
      "lib_cells_loaded": 11,
      "aig_nodes": 15,
      "choices_added": 0,
      "cuts_enumerated": 702,
      "acd_decompositions": 2,
      "mapped_cells": 15,
      "drive_resized": 0,
      "total_area_um2": 1.40388,
      "est_arrival_ps": 20.6104,
      "elapsed_ms": 46.981
    },
    "mock3": {
      "schema": "phoenix.yosys.mch_map.v3",
      "zero_external_abc": true,
      "lut_k": 6,
      "core_k_effective": 6,
      "target": "delay",
      "mch_enabled": true,
      "acd_enabled": true,
      "dual_output_mapped": 0,
      "lib_cells_loaded": 33,
      "aig_nodes": 15,
      "choices_added": 0,
      "cuts_enumerated": 702,
      "acd_decompositions": 2,
      "mapped_cells": 15,
      "drive_resized": 0,
      "total_area_um2": 0.77658,
      "est_arrival_ps": 30.8714,
      "elapsed_ms": 76.9799
    }
  }
}
```
