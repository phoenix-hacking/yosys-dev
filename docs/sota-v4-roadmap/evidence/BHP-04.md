# Evidence Receipt: `BHP-04` (Y18 / M26)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_bitheap_datapath.cc`): `313eb638cbaf6715cd338924f7ba7eced723c89368c530d596b2f6336d0da3a5`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: Cross-Operator Fused Bit-Heap Datapath & Per-Bit Slack-Adaptive Mixed Prefix ILP
- Regression Tests: T66, T67

## Measured Telemetry (`Y18`)

```json
{
  "mac4_4x4_bitheap": {
    "schema": "phoenix.yosys.bitheap_datapath.v4",
    "zero_external_abc": true,
    "cmpr42_lib_verified": true,
    "fa_lib_verified": true,
    "ha_lib_verified": true,
    "mux_hoists": 0,
    "trees_fused": 1,
    "const_muls_expanded": 0,
    "var_muls_expanded": 4,
    "cmpr42_used": 22,
    "fa_used": 17,
    "ha_used": 11,
    "prefix_adders": 1,
    "prefix_black_cells": 12,
    "flag_cmps": 0,
    "slack_prefix_enabled": true,
    "elapsed_ms": 237.841
  },
  "mac4_8x8_bitheap": {
    "schema": "phoenix.yosys.bitheap_datapath.v4",
    "zero_external_abc": true,
    "cmpr42_lib_verified": true,
    "fa_lib_verified": true,
    "ha_lib_verified": true,
    "mux_hoists": 0,
    "trees_fused": 1,
    "const_muls_expanded": 0,
    "var_muls_expanded": 4,
    "cmpr42_used": 106,
    "fa_used": 41,
    "ha_used": 29,
    "prefix_adders": 1,
    "prefix_black_cells": 32,
    "flag_cmps": 0,
    "slack_prefix_enabled": true,
    "elapsed_ms": 219.212
  },
  "prefix_and_cmp": {
    "schema": "phoenix.yosys.bitheap_datapath.v4",
    "zero_external_abc": true,
    "cmpr42_lib_verified": true,
    "fa_lib_verified": true,
    "ha_lib_verified": true,
    "mux_hoists": 0,
    "trees_fused": 1,
    "const_muls_expanded": 0,
    "var_muls_expanded": 0,
    "cmpr42_used": 1,
    "fa_used": 16,
    "ha_used": 96,
    "prefix_adders": 5,
    "prefix_black_cells": 178,
    "flag_cmps": 4,
    "slack_prefix_enabled": true,
    "elapsed_ms": 238.354
  },
  "prefix_lec": "PASS_PROVED"
}
```
