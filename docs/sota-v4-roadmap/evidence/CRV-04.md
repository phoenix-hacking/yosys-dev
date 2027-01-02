# Evidence Receipt: `CRV-04` (Y24 / M32)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`backends/phoenix_sim/vcs_sva_cov.cc`): `ff2c2b231e3eeadea966119b087d62939ccc491c3fad0e8d00cd5955cbec7c50`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: Coverage-Guided QF_BV CRV, Glushkov SVA + Sim-to-BMC, Full cocotb VPI & Zero-I/O VcsEngine->Synthesis PPA Signoff
- Regression Tests: T78, T79

## Measured Telemetry (`Y24`)

```json
{
  "cov_sva_crv_bmc": {
    "schema": "phoenix.vcs.cov_sva_report.v1",
    "line_coverage_pct": 100,
    "toggle_coverage_pct": 21.4789,
    "branch_coverage_pct": 100,
    "toggle_01_bits": 31,
    "toggle_10_bits": 30,
    "toggle_x_to_known_bits": 45,
    "fsm_states_hit": 2,
    "cross_bins_hit": 2,
    "sva_properties_count": 5,
    "sva_passes": 23,
    "sva_failures": 8,
    "sva_covers": 0,
    "crv_guided_enabled": true,
    "prng_cycles_to_target": 2048,
    "guided_cycles_to_target": 1,
    "crv_speedup_x": 2048,
    "crv_sat_hits": 1,
    "handoff_bmc_enabled": true,
    "ckpt_loaded": true,
    "bmc_depth": 4,
    "bmc_status": "SAFE_BOUNDED",
    "bmc_cex_cycle": -1,
    "bmc_clauses": 2,
    "elapsed_ms": 26.6464,
    "properties": [
      {
        "name": "p_unb",
        "is_cover": false,
        "unbounded": true,
        "attempts": 16,
        "passes": 0,
        "failures": 0,
        "covers": 0
      },
      {
        "name": "p_rep",
        "is_cover": false,
        "unbounded": false,
        "attempts": 16,
        "passes": 8,
        "failures": 0,
        "covers": 0
      },
      {
        "name": "p_thr",
        "is_cover": false,
        "unbounded": false,
        "attempts": 16,
        "passes": 0,
        "failures": 8,
        "covers": 0
      },
      {
        "name": "p_past",
        "is_cover": false,
        "unbounded": false,
        "attempts": 15,
        "passes": 15,
        "failures": 0,
        "covers": 0
      },
      {
        "name": "c_chg",
        "is_cover": true,
        "unbounded": false,
        "attempts": 0,
        "passes": 0,
        "failures": 0,
        "covers": 0
      }
    ]
  },
  "vpi_live_so": "VPI_CB_OK sos=1 ad=1 ros=8 eos=1 time=8000",
  "sim_ppa_opt": {
    "schema": "phoenix.yosys.sim_ppa_opt.v4",
    "zero_saif_io": true,
    "vcs_ir_bridged": true,
    "cycles": 128,
    "period_ps": 2000,
    "sdf_glitches_enabled": true,
    "icg_bank_enabled": true,
    "power_dyn_before_uw": 42.5052,
    "power_dyn_after_uw": 27.8643,
    "power_glitch_before_uw": 8.79782,
    "power_glitch_after_uw": 4.01186,
    "power_leak_before_uw": 0.129,
    "power_leak_after_uw": 0.129,
    "power_clk_saved_uw": 0,
    "power_before_uw": 51.432,
    "power_after_uw": 32.0052,
    "power_reduction_pct": 37.7719,
    "glitch_events_before": 1780,
    "glitch_events_after": 1301,
    "cells_downsized": 123,
    "pins_swapped": 33,
    "icg_banks_identified": 0,
    "icg_flops_gated": 0,
    "wpd_before_ps": 177.563,
    "wpd_after_ps": 177.043,
    "wns_before_ps": 1785.1,
    "wns_after_ps": 1785.83,
    "elapsed_ms": 626.162
  },
  "sim_ppa_lec": "PASS_PROVED",
  "sibling_prod_ips": {
    "b11_upf_soc": {
      "ok": true,
      "ops": 90,
      "ffs": 0,
      "wide_ops": 0,
      "wx_jit_active": false,
      "merkle_digest_hex": "c45236902e713459",
      "input_sha256": "9f4addee6a7e622934ef50fb8d902edc70aa5e97687831581e7cfe87bbff43be"
    },
    "b12_quad_rv32imc_soc": {
      "ok": true,
      "ops": 14283,
      "ffs": 12,
      "wide_ops": 449,
      "wx_jit_active": false,
      "merkle_digest_hex": "865b36c9d2879a62",
      "input_sha256": "5ead08e466d66dea08ad9976fcd27cfcafce4029add2e091e359551ff976065f"
    },
    "ate_axi_write_dma": {
      "ok": true,
      "ops": 434,
      "ffs": 12,
      "wide_ops": 14,
      "wx_jit_active": false,
      "merkle_digest_hex": "d3e415bf20503929",
      "input_sha256": "4e68b6f22b9ca381ba9cdb23d104990ac68cfc1d071764b08996def084be85f7"
    },
    "pcie_lcrc32_calc": {
      "ok": true,
      "ops": 5895,
      "ffs": 0,
      "wide_ops": 0,
      "wx_jit_active": false,
      "merkle_digest_hex": "f03439b9a4b7a5e5",
      "input_sha256": "bd29efece6794efdf071e8b4cb6f11e83de0b933d3632b548df96c023ea72091"
    },
    "ddr5_request_queue": {
      "ok": true,
      "ops": 81,
      "ffs": 3,
      "wide_ops": 13,
      "wx_jit_active": false,
      "merkle_digest_hex": "ea3c3b715ee49193",
      "input_sha256": "6d12b2e05dcc04403f44b7fd0ac751fce3e281139f0bb1188b68243386a252d3"
    }
  },
  "sibling_ips_passed": 5,
  "sibling_ips_total": 5
}
```
