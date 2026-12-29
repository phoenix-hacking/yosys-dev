# Evidence Record — `OLN-06`

- **Task ID:** `OLN-06`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Preserve a normal stock-Yosys route and a fork-cache-disabled route using equivalent scripts; test fallback when incremental features are unavailable, disabled or version-incompatible.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: S0 stock_clean, S1 fork_clean (-disable_cache), fallback check
```

## Input / Output Digests

- S0 Stock Clean netlist SHA-256: `3f42a5c4805bf189fd3bc0f8f2c2e00a5656b21fdf96d86bc8ef34e0b26ce66a`
- S1 Fork Clean netlist SHA-256: `36c5130776bd8b34f6d6727ba102268b1c3a8078fa102077ba77cc1eeae41e65`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Preserved `stock_clean` (`8888.75 ms`) and `fork_clean` (`-disable_cache`, `cache_fs_inspections == 0`, `10885.815 ms`) routes, plus automatic fallback to `stock_clean` when `phoenix_hier_synth` is absent on the selected binary.

## Known Limitations

`stock_clean` flattens through upstream `synth -noabc`, whereas `fork_clean` maps per module via `phoenix_hier_synth -disable_cache` before flattening (`S4` matched-boundary control).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
