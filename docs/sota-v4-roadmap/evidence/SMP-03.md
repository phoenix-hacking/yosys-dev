# Evidence Receipt: `SMP-03` (Y22 / M30)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`backends/phoenix_sim/vcs_jit_compiler.h`): `2ae69dcb1cb9ecb691ded9d3fc501c321d9ccd8ea97b238eed97d0e2f44a908c`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: Reg-Allocated 2/4-State AVX-512 JIT, Intra-Design ARMOR/Dedup/ESSENT Jumps & True SimPart 0-Barrier Multicore
- Regression Tests: T74, T75

## Measured Telemetry (`Y22`)

```json
{
  "cycles": 20000,
  "vcs_wx_jit": {
    "schema": "phoenix.vcs.sim_report.v1",
    "top": "\\tile8_top",
    "mode": "jit",
    "xprop": "off",
    "threads": 1,
    "cycles_run": 20000,
    "time_ps": 0,
    "cow_dirty_pages": 0,
    "compile_ms": 0.252871,
    "sim_ms": 2.39908,
    "ref_scalar_ms": 19.8905,
    "cycles_per_sec": 8336530.0,
    "wx_jit_active": true,
    "wx4s_jit_active": false,
    "reg_alloc_hits": 80,
    "jit_4state_ops": 0,
    "essent_native_jumps": 0,
    "mid_cycle_barriers": 0,
    "replication_overhead_pct": 0,
    "essent_skip_rate": 0,
    "output_checksum_hex": "08328807b4eb6fed",
    "dpi_ok": true,
    "dpi_calls": 0,
    "checkpoint_save_ok": false,
    "checkpoint_save_ms": 0,
    "checkpoint_load_ok": false,
    "checkpoint_load_ms": 0,
    "fst_ok": false,
    "fst_events": 0,
    "fst_bytes": 0,
    "pidx_bytes": 0,
    "fst_zstd_used": false,
    "fst_dump_ms": 0,
    "pidx_query_ms": 0,
    "pidx_hits": 0,
    "outputs": {
      "y": "00000000"
    }
  },
  "vcs_wx4s_compile": {
    "schema": "phoenix.vcs.compile_report.v1",
    "top": "\\bool4_top",
    "mode": "jit",
    "xprop": "tmerge",
    "ok": true,
    "signals": 10,
    "ops": 4,
    "ffs": 1,
    "latches": 0,
    "mems": 0,
    "wide_ops": 0,
    "parallel_lower": false,
    "parallel_lower_ms": 0.050751,
    "two_state_ops": 0,
    "four_state_ops": 4,
    "feedback_arcs_broken": 0,
    "merkle_digest_hex": "dd8a937b7447f36c",
    "wx_jit_active": true,
    "wx4s_jit_active": true,
    "wx_errno": 0,
    "jit_code_bytes": 4096,
    "reg_alloc_hits": 0,
    "jit_4state_ops": 4,
    "essent_native_jumps": 1,
    "armor_ops_before": 4,
    "armor_ops_after": 4,
    "armor_macro_ops_fused": 0,
    "armor_unique_templates": 4,
    "armor_l1i_reduction_ratio": 1,
    "gear1_compile_ms": 0.028883,
    "gear2_shards_total": 0,
    "gear2_shards_cached": 0,
    "gear2_shards_rebuilt": 0,
    "gear2_compile_ms": 0,
    "lower_ms": 0.050751,
    "total_compile_ms": 0.081241
  },
  "vcs_scalar": {
    "schema": "phoenix.vcs.sim_report.v1",
    "top": "\\tile8_top",
    "mode": "scalar",
    "xprop": "off",
    "threads": 1,
    "cycles_run": 20000,
    "time_ps": 0,
    "cow_dirty_pages": 0,
    "compile_ms": 0.282303,
    "sim_ms": 19.9399,
    "ref_scalar_ms": 19.8581,
    "cycles_per_sec": 1003010.0,
    "wx_jit_active": true,
    "wx4s_jit_active": false,
    "reg_alloc_hits": 80,
    "jit_4state_ops": 0,
    "essent_native_jumps": 0,
    "mid_cycle_barriers": 0,
    "replication_overhead_pct": 0,
    "essent_skip_rate": 0,
    "output_checksum_hex": "08328807b4eb6fed",
    "dpi_ok": true,
    "dpi_calls": 0,
    "checkpoint_save_ok": false,
    "checkpoint_save_ms": 0,
    "checkpoint_load_ok": false,
    "checkpoint_load_ms": 0,
    "fst_ok": false,
    "fst_events": 0,
    "fst_bytes": 0,
    "pidx_bytes": 0,
    "fst_zstd_used": false,
    "fst_dump_ms": 0,
    "pidx_query_ms": 0,
    "pidx_hits": 0,
    "outputs": {
      "y": "00000000"
    }
  },
  "armor_intra": {
    "sim_ms": 2.03113,
    "cycles_per_sec": 2461690.0,
    "mismatches": 0
  },
  "simpart": {
    "T1": {
      "schema": "phoenix.vcs.simpart_report.v4",
      "top": "\tile8_top",
      "threads": 1,
      "total_ops": 163,
      "replicated_ops": 0,
      "replication_overhead_pct": 0,
      "mid_cycle_barriers": 0,
      "partitions_jitted": 1,
      "cycles_run": 20000,
      "elapsed_ms": 2.18977,
      "cycles_per_sec": 9133400.0,
      "output_checksum_hex": "08328807b4eb6fed"
    },
    "T2": {
      "schema": "phoenix.vcs.simpart_report.v4",
      "top": "\tile8_top",
      "threads": 2,
      "total_ops": 163,
      "replicated_ops": 2,
      "replication_overhead_pct": 1.22699,
      "mid_cycle_barriers": 0,
      "partitions_jitted": 2,
      "cycles_run": 20000,
      "elapsed_ms": 28.1924,
      "cycles_per_sec": 709411,
      "output_checksum_hex": "08328807b4eb6fed"
    },
    "T4": {
      "schema": "phoenix.vcs.simpart_report.v4",
      "top": "\tile8_top",
      "threads": 4,
      "total_ops": 163,
      "replicated_ops": 5,
      "replication_overhead_pct": 3.06748,
      "mid_cycle_barriers": 0,
      "partitions_jitted": 4,
      "cycles_run": 20000,
      "elapsed_ms": 312.838,
      "cycles_per_sec": 63931,
      "output_checksum_hex": "08328807b4eb6fed"
    }
  },
  "stock_yosys_sim": {
    "cycles": 200,
    "wall_ms": 18.87,
    "cycles_per_sec": 10600.7
  },
  "stock_cxxrtl_O3": {
    "compile_ms": 1462.04,
    "sim_ms": 0.9446,
    "cycles_per_sec": 21172983.3
  },
  "iverilog_12": {
    "compile_ms": 8.75,
    "sim_ms": 103.26,
    "cycles_per_sec": 193693.0
  },
  "verilator_O3": {
    "compile_ms": 6369.68,
    "sim_ms": 1.0961,
    "cycles_per_sec": 18246510.4
  }
}
```
