# Evidence Receipt: `JIT-04` (Y6 / M14)

Status: ACCEPTED

- **Wave / Milestone:** `Y6` / `M14` — Phoenix::VcsEngine Core: SV-2023 Lowering, 2/4-State Dual-Rail IR, Sub-Second JIT & ARMOR/ESSENT
- **Hardware & ISA Lock v2 SHA-256:** `789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`
- **Deliverables Manifest SHA-256:** `ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`
- **Benchmark Summary SHA-256:** `2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`
- **Wave Measured Telemetry SHA-256:** `248a051952a022afdf013ff27d6916f70ab2ac76f35d8251f43ec3a56a1423bd`
- **Yosys Binary SHA-256:** `da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`
- **Deliverable Files:** `backends/phoenix_sim/CMakeLists.txt`, `backends/phoenix_sim/vcs_ir.h`, `backends/phoenix_sim/vcs_ir.cc`, `backends/phoenix_sim/vcs_jit_compiler.h`, `backends/phoenix_sim/vcs_jit_compiler.cc`, `backends/phoenix_sim/vcs_armor_essent.cc`
- **CLI Passes:** `phoenix_vcs_compile`, `phoenix_vcs_sim`
- **Regression Tests:** `T42, T43` (via `tests/phoenix/run_sota_v2_tests.sh`)

## Verification Command

```bash
bash tests/phoenix/run_sota_v2_tests.sh
python3 -B tools/run_sota_v2_8wave_benchmarks.py
```

## Measured Output Summary (`Y6`)

```json
{
  "gear1": {
    "armor_l1i_reduction_ratio": 1,
    "armor_macro_ops_fused": 0,
    "armor_ops_after": 6,
    "armor_ops_before": 6,
    "armor_unique_templates": 5,
    "feedback_arcs_broken": 0,
    "ffs": 1,
    "four_state_ops": 0,
    "gear1_compile_ms": 0.018402,
    "gear2_compile_ms": 0,
    "gear2_shards_cached": 0,
    "gear2_shards_rebuilt": 0,
    "gear2_shards_total": 0,
    "jit_code_bytes": 4096,
    "lower_ms": 0.109038,
    "merkle_digest_hex": "f8652f1308ccc196",
    "mode": "jit",
    "ok": true,
    "ops": 6,
    "schema": "phoenix.vcs.compile_report.v1",
    "signals": 14,
    "top": "\\cnt_top",
    "total_compile_ms": 0.128405,
    "two_state_ops": 6,
    "wx_errno": 0,
    "wx_jit_active": true,
    "xprop": "off"
  },
  "gear2_cold": {
    "armor_l1i_reduction_ratio": 1,
    "armor_macro_ops_fused": 0,
    "armor_ops_after": 6,
    "armor_ops_before": 6,
    "armor_unique_templates": 5,
    "feedback_arcs_broken": 0,
    "ffs": 1,
    "four_state_ops": 0,
    "gear1_compile_ms": 0.013687,
    "gear2_compile_ms": 37.9999,
    "gear2_shards_cached": 0,
    "gear2_shards_rebuilt": 1,
    "gear2_shards_total": 1,
    "jit_code_bytes": 4096,
    "lower_ms": 0.037846,
    "merkle_digest_hex": "f8652f1308ccc196",
    "mode": "native-cached",
    "ok": true,
    "ops": 6,
    "schema": "phoenix.vcs.compile_report.v1",
    "signals": 14,
    "top": "\\cnt_top",
    "total_compile_ms": 38.0533,
    "two_state_ops": 6,
    "wx_errno": 0,
    "wx_jit_active": true,
    "xprop": "off"
  },
  "gear2_warm": {
    "armor_l1i_reduction_ratio": 1,
    "armor_macro_ops_fused": 0,
    "armor_ops_after": 6,
    "armor_ops_before": 6,
    "armor_unique_templates": 5,
    "feedback_arcs_broken": 0,
    "ffs": 1,
    "four_state_ops": 0,
    "gear1_compile_ms": 0.014663,
    "gear2_compile_ms": 0.077114,
    "gear2_shards_cached": 1,
    "gear2_shards_rebuilt": 0,
    "gear2_shards_total": 1,
    "jit_code_bytes": 4096,
    "lower_ms": 0.033628,
    "merkle_digest_hex": "f8652f1308ccc196",
    "mode": "native-cached",
    "ok": true,
    "ops": 6,
    "schema": "phoenix.vcs.compile_report.v1",
    "signals": 14,
    "top": "\\cnt_top",
    "total_compile_ms": 0.126425,
    "two_state_ops": 6,
    "wx_errno": 0,
    "wx_jit_active": true,
    "xprop": "off"
  },
  "sim_jit": {
    "checkpoint_load_ms": 0,
    "checkpoint_load_ok": false,
    "checkpoint_s
```
