# Evidence Receipt: `OTP-05` (Y15 / M23)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_seq_sodc_icg.cc`): `cf1176bbad90f23d45f8ca82eef8e20822d7aa88f195c65e0ba7c467a8b32cdb`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: IC3 Inductive SODCs, Craig-ICG Power Gating, Sinkhorn OT MBFF & Affine CVaR SSTA
- Regression Tests: T60, T61

## Measured Telemetry (`Y15`)

```json
{
  "seq_sodc_icg": {
    "schema": "phoenix.yosys.seq_sodc_icg.v3",
    "zero_external_abc": true,
    "k_induct": 2,
    "invariants_proved": 1,
    "sodc_simplifications": 0,
    "icg_sites_found": 8,
    "icg_new_holds": 8,
    "glitch_imbalanced_nodes": 43,
    "glitch_equalized_nodes": 43,
    "est_glitch_reduction_pct": 25,
    "elapsed_ms": 0.281633
  },
  "ot_mbff_cvar": {
    "schema": "phoenix.yosys.ot_mbff_cvar.v3",
    "zero_external_abc": true,
    "ffs_total": 8,
    "banks_4b": 2,
    "banks_2b": 0,
    "sinkhorn_iters": 60,
    "ot_transport_cost": 11.5918,
    "alpha": 0.95,
    "mc_draws": 10000,
    "ssta_mu_ps": 279.352,
    "ssta_sigma_ps": 14.3362,
    "miller_2cc_delta_ps": 14.5,
    "cvar_affine_ps": 308.924,
    "cvar_mc_ps": 309.648,
    "cvar_rel_err_pct": 0.233934,
    "elapsed_ms": 1.9516
  }
}
```
