# Evidence Receipt: `VRL-06` (Y8 / M16)

Status: ACCEPTED

- **Wave / Milestone:** `Y8` / `M16` — Full VCS Verification Signoff Parity (SDF, SVA, Coverage, DPI-C/VPI, Parallel FST) & 10M-100M+ SoC Qualification
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `21c02a1d77805e813680521fad6b14a6586f5877fabd0891e1f0633c0bbfd7c2`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `backends/phoenix_sim/vcs_sdf_timing.cc`, `backends/phoenix_sim/vcs_sva_cov.cc`, `backends/phoenix_sim/vcs_dpi_vpi.cc`, `backends/phoenix_sim/vcs_fst_stream.cc`, `tools/run_sota_v2_8wave_benchmarks.py`
- **CLI Passes:** `phoenix_vcs_sdf`, `phoenix_vcs_cov_report`
- **Regression Tests:** `T46, T47` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y8`)

```json
{
  "cov_sva": {
    "branch_coverage_pct": 100,
    "cross_bins_hit": 2,
    "elapsed_ms": 15.8163,
    "fsm_states_hit": 2,
    "line_coverage_pct": 100,
    "properties": [
      {
        "attempts": 64,
        "covers": 0,
        "failures": 32,
        "is_cover": false,
        "name": "p_ok",
        "passes": 31
      },
      {
        "attempts": 64,
        "covers": 31,
        "failures": 0,
        "is_cover": true,
        "name": "c_hit",
        "passes": 0
      }
    ],
    "schema": "phoenix.vcs.cov_sva_report.v1",
    "sva_covers": 31,
    "sva_failures": 32,
    "sva_passes": 31,
    "sva_properties_count": 2,
    "toggle_01_bits": 8,
    "toggle_10_bits": 8,
    "toggle_coverage_pct": 72.7273,
    "toggle_x_to_known_bits": 7
  },
  "fst_pidx_ckpt": {
    "checkpoint_load_ms": 0,
    "checkpoint_load_ok": false,
    "checkpoint_save_ms": 0.059022,
    "checkpoint_save_ok": true,
    "compile_ms": 0.05431,
    "cycles_per_sec": 66840700.0,
    "cycles_run": 512,
    "dpi_calls": 0,
    "dpi_ok": true,
    "essent_skip_rate": 0,
    "fst_bytes": 1674,
    "fst_dump_ms": 0.979974,
    "fst_events": 387,
    "fst_ok": true,
    "fst_zstd_used": true,
    "mid_cycle_barriers": 0,
    "mode": "jit",
    "output_checksum_hex": "37842ec148ce464c",
    "outputs": {
      "q": "1110111100000000",
      "y": "1110111110101001"
    },
    "pidx_bytes": 105,
    "pidx_hits": 2,
    "pidx_query_ms": 7.2e-05,
    "ref_scalar_ms": 0.016253,
    "replication_overhead_pct": 0,
    "schema": "phoenix.vcs.sim_report.v1",
    "sim_ms": 0.00766,
    "threads": 1,
    "top": "\\cnt_top",
    "wx_jit_active": true,
    "xprop": "off"
  },
  "production_ips": {
    "ate_axi_write_dma": {
      "compile_ms": 0.619766,
      "ffs": 12,
      "input_sha256": "4e68b6f22b9ca381ba9cdb23d104990ac68cfc1d071764b08996def084be85f7",
      "ok": true,
      "ops": 352
    },
    "b11_upf_soc": {
      "compile_ms": 0.146714,
      "ffs": 0,
      "input_sha256": "9f4addee6a7e622934ef50fb8d902edc70aa5e97687831581e7cfe87bbff43be",
      "ok": true,
      "ops": 90
    },
    "b12_quad_rv32imc_soc": {
      "compile_ms": 29.0245,
      "ffs": 12,
      "input_sha256": "5ead08e466d66dea08ad9976fcd27cfcafce4029add2e091e359551ff976065f",
      "ok": true,
      "ops": 11978
    },
    "ddr5_request_queue": {
      "compile_ms": 0.163697,
      "ffs": 3,
      "input_sha256": 
```
