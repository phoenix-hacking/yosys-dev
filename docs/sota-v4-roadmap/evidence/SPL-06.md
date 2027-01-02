# Evidence Receipt: `SPL-06` (Y20 / M28)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_ispatial_closure.cc`): `f673451bdb79cb711a7eff9f9cb85171c624776e1132f236ca7fadd443519835`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: iSpatial-Class Spectral (x,y) Virtual Placer, E-Layout Spatial E-Graphs, Cloning & Pin-Swap
- Regression Tests: T70, T71

## Measured Telemetry (`Y20`)

```json
{
  "dp_ispatial": {
    "schema": "phoenix.yosys.ispatial_closure.v4",
    "zero_external_abc": true,
    "placed_cells": 122,
    "place_ms": 0.151417,
    "hpwl_before_um": 1201.35,
    "hpwl_after_um": 1201.35,
    "rudy_peak": 72.8877,
    "peak_rudy": 72.8877,
    "wns_before_ps": 116.136,
    "wns_after_ps": 116.609,
    "wpd_before_ps": 383.864,
    "wpd_after_ps": 383.391,
    "clones_inserted": 0,
    "gates_cloned": 0,
    "pins_swapped": 1,
    "elayout_refactors": 0,
    "def_written": true,
    "def_path": "/tmp/tmpinhah21y/y20.def",
    "elapsed_ms": 588.283
  },
  "openroad_dp_arrival_ps": 387.7,
  "sym_elayout_clone_pinswap": {
    "schema": "phoenix.yosys.ispatial_closure.v4",
    "zero_external_abc": true,
    "placed_cells": 417,
    "place_ms": 0.661007,
    "hpwl_before_um": 2638.47,
    "hpwl_after_um": 2653.91,
    "rudy_peak": 125.627,
    "peak_rudy": 125.627,
    "wns_before_ps": -66.179,
    "wns_after_ps": -62.2751,
    "wpd_before_ps": 566.179,
    "wpd_after_ps": 562.275,
    "clones_inserted": 2,
    "gates_cloned": 2,
    "pins_swapped": 11,
    "elayout_refactors": 0,
    "def_written": false,
    "def_path": "",
    "elapsed_ms": 803.386
  },
  "sym_lec": "PASS_PROVED"
}
```
