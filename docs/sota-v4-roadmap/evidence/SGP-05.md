# Evidence Receipt: `SGP-05` (Y17 / M25)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_mch_acd_map.cc`): `da977b5d3a12c6e50f4af2a908ea1f4d060baece0bb380c765b2f11d70234794`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: 2D-NLDM Slew-Pareto K=8 Supergate Mapper, Multi-DAG Choices & Exact Slack Area Recovery
- Regression Tests: T64, T65

## Measured Telemetry (`Y17`)

```json
{
  "ppa_head_to_head": {
    "dp_top": {
      "stock_delay_ps": 711.1,
      "v4_delay_ps": 387.7,
      "delay_delta_pct": -45.48,
      "stock_cells": 148,
      "v4_cells": 122,
      "cells_delta_pct": -17.57,
      "stock_area_um2": 143.73,
      "v4_area_um2": 266.04,
      "area_delta_pct": 85.1,
      "stock_ms": 733.58,
      "v4_ms": 2720.18,
      "verify": "PASS_PROVED"
    },
    "mac4_4x4": {
      "stock_delay_ps": 748.8,
      "v4_delay_ps": 625.0,
      "delay_delta_pct": -16.53,
      "stock_cells": 267,
      "v4_cells": 141,
      "cells_delta_pct": -47.19,
      "stock_area_um2": 224.64,
      "v4_area_um2": 251.55,
      "area_delta_pct": 11.98,
      "stock_ms": 376.69,
      "v4_ms": 1680.0,
      "verify": "SIM_ERRS=0"
    },
    "mac4_8x8": {
      "stock_delay_ps": 1125.9,
      "v4_delay_ps": 830.3,
      "delay_delta_pct": -26.25,
      "stock_cells": 1110,
      "v4_cells": 503,
      "cells_delta_pct": -54.68,
      "stock_area_um2": 918.9,
      "v4_area_um2": 917.19,
      "area_delta_pct": -0.19,
      "stock_ms": 673.71,
      "v4_ms": 2893.0,
      "verify": "SIM_ERRS=0"
    },
    "ctrl_arb_top": {
      "stock_delay_ps": 446.0,
      "v4_delay_ps": 411.3,
      "delay_delta_pct": -7.78,
      "stock_cells": 88,
      "v4_cells": 213,
      "cells_delta_pct": 142.05,
      "stock_area_um2": 51.75,
      "v4_area_um2": 212.49,
      "area_delta_pct": 310.61,
      "stock_ms": 381.51,
      "v4_ms": 8402.95,
      "verify": "PASS_PROVED"
    }
  },
  "dp_pure_mch_sota_v4": {
    "schema": "phoenix.yosys.mch_map.v3",
    "zero_external_abc": true,
    "sota_v4": true,
    "nldm_pareto": true,
    "exact_area": true,
    "phase_opt": true,
    "lut_k": 8,
    "core_k_effective": 8,
    "target": "delay",
    "mch_enabled": true,
    "acd_enabled": true,
    "dual_output_mapped": 0,
    "lib_cells_loaded": 404,
    "aig_nodes": 1716,
    "choices_added": 272,
    "cuts_enumerated": 47545,
    "acd_decompositions": 149,
    "supergate_matches": 91,
    "mffc_area_recovered_cells": 16,
    "phase_invs_eliminated": 49,
    "mapped_cells": 1166,
    "drive_resized": 1866,
    "total_area_um2": 2291.13,
    "est_arrival_ps": 807.513,
    "elapsed_ms": 3524.84
  },
  "mock7_mapped_cells": 285,
  "mock3_mapped_cells": 305
}
```
