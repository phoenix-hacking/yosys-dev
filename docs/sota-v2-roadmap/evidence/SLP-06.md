# Evidence Receipt: `SLP-06` (Y7 / M15)

Status: ACCEPTED

- **Wave / Milestone:** `Y7` / `M15` — Phoenix::VcsEngine Multicore & GPU Turbo: AVX-512 SLP, RepCut 0-Barrier Fibers & GEM GPU Boomerang
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `c06ccfb018c7f9785b4e32a6022722325d5df2f833f84af448668eca9e448bdf`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `backends/phoenix_sim/vcs_slp_avx512.cc`, `backends/phoenix_sim/vcs_partitioner.cc`, `backends/phoenix_sim/vcs_gpu_gem.h`, `backends/phoenix_sim/vcs_gpu_gem.cc`
- **CLI Passes:** `phoenix_vcs_partition`, `phoenix_vcs_gpu_emul`
- **Regression Tests:** `T44, T45` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y7`)

```json
{
  "gem_65k": {
    "backend_tier": "OpenCL_Boomerang_8192b",
    "boomerang_layers": 109,
    "cycles": 500,
    "elapsed_ms": 175.204,
    "fault_mode": "sa1",
    "faults_detected": 500,
    "gate_evals_per_sec": 244258000000.0,
    "lane0_checksum_hex": "af63bd4c8601b7df",
    "lane0_cpu_mismatch": 0,
    "num_streams": 65536,
    "ok": true,
    "ops_per_cycle": 1306,
    "schema": "phoenix.vcs.gem_gpu_report.v1",
    "sram_local_bits": 8192,
    "total_gate_evals": 42795008000
  },
  "repcut_4t": {
    "cycles_per_sec": 31442600.0,
    "cycles_run": 2000,
    "elapsed_ms": 0.063608,
    "max_rep_pct_cap": 15,
    "mid_cycle_barriers": 0,
    "output_checksum_hex": "8a94af98d22cce1b",
    "replicated_ops": 0,
    "replication_overhead_pct": 0,
    "schema": "phoenix.vcs.repcut_report.v1",
    "threads": 4,
    "total_ops": 6
  },
  "slp": {
    "checkpoint_load_ms": 0,
    "checkpoint_load_ok": false,
    "checkpoint_save_ms": 0,
    "checkpoint_save_ok": false,
    "compile_ms": 0.049176,
    "cycles_per_sec": 398772000.0,
    "cycles_run": 50000,
    "dpi_calls": 0,
    "dpi_ok": true,
    "essent_skip_rate": 0,
    "fst_bytes": 0,
    "fst_dump_ms": 0,
    "fst_events": 0,
    "fst_ok": false,
    "fst_zstd_used": false,
    "mid_cycle_barriers": 0,
    "mode": "slp",
    "output_checksum_hex": "bfaf780a041048ad",
    "outputs": {
      "q": "0000000000000000",
      "y": "0000000000000000"
    },
    "pidx_bytes": 0,
    "pidx_hits": 0,
    "pidx_query_ms": 0,
    "ref_scalar_ms": 1.37377,
    "replication_overhead_pct": 0,
    "schema": "phoenix.vcs.sim_report.v1",
    "sim_ms": 0.125385,
    "threads": 1,
    "top": "\\cnt_top",
    "wx_jit_active": true,
    "xprop": "off"
  }
}
```
