# Evidence Receipt: `TIR-01` (Y19 / M27)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_tiresyn.cc`): `87a8352f6641da901511b296291ff12c7a1c408f11b49373aedc6d550d6ad3b2`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: Critical-Path TI-Resyn: Shannon/Davio Late-Pin Bypassing & Multi-Node Windowing
- Regression Tests: T68, T69

## Measured Telemetry (`Y19`)

```json
{
  "tiresyn": {
    "schema": "phoenix.yosys.tiresyn.v4",
    "zero_external_abc": true,
    "shannon_enabled": true,
    "multi_node_enabled": true,
    "shannon_candidates": 34,
    "shannon_applied": 1,
    "shannon_accepted": 1,
    "multi_node_windows": 35,
    "multi_node_applied": 1,
    "multi_node_accepted": 1,
    "resub_accepted": 0,
    "wpd_before_ps": 396.803,
    "wpd_after_ps": 392.258,
    "cells_before": 129,
    "cells_after": 130,
    "area_before_um2": 189.27,
    "area_after_um2": 192.78,
    "lrat_written": true,
    "lrat_path": "/tmp/tmpinhah21y/y19.lrat",
    "elapsed_ms": 2765.33
  },
  "postmap_delay_mode": {
    "schema": "phoenix.yosys.postmap_resyn.v3",
    "zero_external_abc": true,
    "craig_enabled": true,
    "transduction_enabled": true,
    "spfd_maxsat_enabled": true,
    "delay_mode": true,
    "cells_before": 139,
    "cells_after": 129,
    "area_before_um2": 202.14,
    "area_after_um2": 189.27,
    "craig_deps_proved": 6,
    "transduction_pruned": 10,
    "spfd_windows_checked": 0,
    "spfd_windows_improved": 0,
    "lrat_written": false,
    "lrat_path": "",
    "elapsed_ms": 9.80246
  },
  "lrat_cert": {
    "schema": "phoenix.yosys.proof_cert.v3",
    "lrat_ok": true,
    "lrat_steps": 63,
    "pac_ok": true,
    "pac_identities": 0,
    "negative_lrat_rejected": true,
    "negative_pac_rejected": true,
    "chain_sha256": "742cc044debd925f98b75bb6d18d59c0bf340a1b7baf95b6561cb3a6bcd63546",
    "elapsed_ms": 0.26901
  },
  "lec": "PASS_PROVED"
}
```
