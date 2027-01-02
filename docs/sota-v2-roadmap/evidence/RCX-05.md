# Evidence Receipt: `RCX-05` (Y4 / M12)

Status: ACCEPTED

- **Wave / Milestone:** `Y4` / `M12` — Embedded HeteroTimer: CPU-AVX512 & GPU Flattened-CSR 10-Corner Incremental STA
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `9561bf1899debe6d959c86c707b6cc72123c5a33e975371aa67c29514ce5698e`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `passes/phoenix/phoenix_hetero_sta.h`, `passes/phoenix/phoenix_hetero_sta.cc`, `passes/phoenix/phoenix_tim_phy.cc`
- **CLI Passes:** `phoenix_hetero_sta`
- **Regression Tests:** `T38, T39` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y4`)

```json
{
  "bench_1m_10corner": {
    "accel_tier": "avx512",
    "bench_1m_10corner_ms": 7.83184,
    "bench_1m_wns_ps": 985.311,
    "ccs_enabled": false,
    "cppr_credit_ps": 0,
    "cppr_enabled": false,
    "full_sta_ms": 0,
    "incr_coi_ms": 0,
    "incr_drift_ps": 0,
    "max_cap_violations": 0,
    "max_slew_violations": 0,
    "num_arcs": 0,
    "num_corners": 0,
    "num_endpoints": 0,
    "num_pins": 0,
    "pocv_enabled": false,
    "schema": "phoenix.yosys.hetero_sta.v2",
    "tns_setup_ps": 0,
    "top_module": "",
    "total_leakage_nw": 0,
    "wns_hold_ps": 0,
    "wns_setup_ps": 0,
    "worst_path_delay_ps": 0,
    "worst_pocv_sigma_ps": 0,
    "worst_stage_delay_ps": 0
  },
  "hetero_sta": {
    "accel_tier": "avx512",
    "bench_1m_10corner_ms": 0,
    "bench_1m_wns_ps": 0,
    "ccs_enabled": true,
    "cppr_credit_ps": 1.2836,
    "cppr_enabled": true,
    "full_sta_ms": 0.020855,
    "incr_coi_ms": 0.004341,
    "incr_drift_ps": 0,
    "max_cap_violations": 0,
    "max_slew_violations": 0,
    "num_arcs": 15,
    "num_corners": 1,
    "num_endpoints": 1,
    "num_pins": 16,
    "pocv_enabled": true,
    "schema": "phoenix.yosys.hetero_sta.v2",
    "tns_setup_ps": 0,
    "top_module": "\\chain_top",
    "total_leakage_nw": 51,
    "wns_hold_ps": 39.9463,
    "wns_setup_ps": 114.427,
    "worst_path_delay_ps": 85.5731,
    "worst_pocv_sigma_ps": 1.99056,
    "worst_stage_delay_ps": 20.5588
  },
  "hetero_sta_nldm": {
    "accel_tier": "avx512",
    "bench_1m_10corner_ms": 0,
    "bench_1m_wns_ps": 0,
    "ccs_enabled": false,
    "cppr_credit_ps": 0,
    "cppr_enabled": false,
    "full_sta_ms": 0.033626,
    "incr_coi_ms": 0,
    "incr_drift_ps": 0,
    "max_cap_violations": 0,
    "max_slew_violations": 0,
    "num_arcs": 15,
    "num_corners": 1,
    "num_endpoints": 1,
    "num_pins": 16,
    "pocv_enabled": false,
    "schema": "phoenix.yosys.hetero_sta.v2",
    "tns_setup_ps": 0,
    "top_module": "\\chain_top",
    "total_leakage_nw": 51,
    "wns_hold_ps": 39.9463,
    "wns_setup_ps": 120.399,
    "worst_path_delay_ps": 79.6014,
    "worst_pocv_sigma_ps": 0,
    "worst_stage_delay_ps": 20.5588
  },
  "opensta_nldm_delta_pct": 0.0001,
  "opensta_path_delay_ps": 79.60144776089066
}
```
