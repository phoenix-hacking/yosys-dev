# Evidence Record — `BAS-08`

- **Task ID:** `BAS-08`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Create a redistributable tiny ASIC library and functional models with combinational cells/flops; validate their logic and units before using them as a fast regression oracle.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
./build/yosys -Q -p 'read_liberty -lib tests/phoenix/tiny_asic_m0.lib; ...'
bash tests/phoenix/run_phoenix_tests.sh
```

## Input / Output Digests

- `tests/phoenix/tiny_asic_m0.lib` SHA-256: `f74b0a21cdef990da42b4816acc137f351c1de5857d20f35b1ce77588b7b58ed`
- `tests/phoenix/tiny_asic_m0_cells.v` SHA-256: `2da3e2d1a666ca13064ede8422352c47875f32123c72cdae120404f2fd9c4bf4`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Validated all 14 combinational cells and 3 sequential DFFs (`DFFQX1`, `DFFRQX1`, `DFFSQX1`) in ISC-licensed `tiny_asic_m0.lib` (`1ns`/`1pF`/`1V` units) against `tiny_asic_m0_cells.v`: formal oracle `PASS_PROVED` in `66.541 ms`.

## Known Limitations

`tiny_asic_m0.lib` provides logical + NLDM timing models for fast synthesis/STA regressions without physical LEF/GDS views (physical PnR uses `mock28`).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
