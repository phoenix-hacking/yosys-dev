# Evidence Receipt: `HWD-02` (Y14 / M22)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_tropical_ccd.cc`): `b5874d192ee0f8fbbfe4854a070705db157013fef77789e1793522049e48a0f7`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: Howard Tropical Cycle-Mean, Min-Cost-Flow Retiming & DiffCCD
- Regression Tests: T58, T59

## Measured Telemetry (`Y14`)

```json
{
  "schema": "phoenix.yosys.tropical_ccd.v3",
  "zero_external_abc": true,
  "seq_nodes": 1,
  "seq_edges": 1,
  "howard_t_min_ps": 120,
  "karp_t_min_ps": 120,
  "howard_karp_delta_ps": 1e-07,
  "howard_iters": 1,
  "regs_before": 1,
  "regs_after": 1,
  "upf_violations": 0,
  "ccd_period_before_ps": 250,
  "ccd_period_after_ps": 120,
  "ccd_hold_violations": 0,
  "ccd_cdc_guarded": 0,
  "elapsed_ms": 0.01521
}
```
