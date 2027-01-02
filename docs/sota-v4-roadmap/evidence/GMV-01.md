# Evidence Receipt: `GMV-01` (Y23 / M31)

- Status: ACCEPTED
- Lock SHA-256: `3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- Binary SHA-256 (`build/yosys`): `eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`
- Stock Control SHA-256 (`435977e97`): `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Primary Deliverable SHA-256 (`backends/phoenix_sim/vcs_gpu_gem.h`): `0209dcac22381f5528841cfe2955ebb752a38e067a033e7666999218999310f7`
- Summary JSON SHA-256 (`sota_v4_8wave_benchmark_summary.json`): `594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`
- Wave Title: Spatial GEM Virtual-VLIW GPU Compiler, SAT-Exact +xprop=exact_sat & Dynamic UPF NLP Sim
- Regression Tests: T76, T77

## Measured Telemetry (`Y23`)

```json
{
  "gem_vliw_tile8": {
    "schema": "phoenix.vcs.gem_vliw.v4",
    "ok": true,
    "spatial_vliw": true,
    "backend_tier": "AVX512_VLIW_LUT3_Parity",
    "vliw_bundles": 21,
    "lut3_instrs": 80,
    "max_level": 13,
    "sram_clusters": 2,
    "sram_local_bits": 8192,
    "cycles": 64,
    "cpu_mismatches": 0,
    "checksum_hex": "af63bd4c8601b7df",
    "compile_ms": 0.008894,
    "elapsed_ms": 0.256657
  },
  "gem_vliw_pcie_lcrc32": {
    "schema": "phoenix.vcs.gem_vliw.v4",
    "ok": true,
    "spatial_vliw": true,
    "backend_tier": "AVX512_VLIW_LUT3_Parity",
    "vliw_bundles": 737,
    "lut3_instrs": 2329,
    "max_level": 32,
    "sram_clusters": 49,
    "sram_local_bits": 8192,
    "cycles": 32,
    "cpu_mismatches": 0,
    "checksum_hex": "9ebd459806adbbfe",
    "compile_ms": 0.127212,
    "elapsed_ms": 5.40706
  },
  "xprop_nlp": {
    "schema": "phoenix.vcs.xprop_nlp.v4",
    "top": "\\xprop_top",
    "xprop_mode": "exact_sat",
    "false_x_healed": 1,
    "true_x_kept": 1,
    "upf_domains": 2,
    "isolation_checks": 1,
    "isolation_violations": 1,
    "retention_checks": 0,
    "retention_violations": 0,
    "elapsed_ms": 0.242193,
    "attributions": [
      {
        "output": "false_x",
        "bit": 0,
        "healed": true,
        "healed_val": 1,
        "root_causes": []
      },
      {
        "output": "true_x",
        "bit": 0,
        "healed": false,
        "healed_val": 0,
        "root_causes": [
          "s[0]"
        ]
      }
    ],
    "nlp_messages": [
      "MISSING_ISOLATION:PD_ACC->pd_in"
    ]
  }
}
```
