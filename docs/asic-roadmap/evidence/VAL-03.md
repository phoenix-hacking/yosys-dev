# Evidence Record — `VAL-03`

- **Task ID:** `VAL-03`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Implement isolated A population and B stock-clean/fork-clean/fork-incremental lanes; ensure no lane accidentally consumes another lane's outputs, environment or cache namespace.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val03 isolated A/B lanes
```

## Input / Output Digests

- `B_stock_clean` netlist SHA-256: `3ca0805f086cc38420ff8f6ff36c96f9a3adcfb85962b41bdd06ffb3165facd1`
- `B_fork_clean` netlist SHA-256: `6e792e489c5b3cf9af9a206daabc0932d1296cccd70a4ac43a827cef563e5d85`
- `B_fork_incremental` netlist SHA-256: `6e792e489c5b3cf9af9a206daabc0932d1296cccd70a4ac43a827cef563e5d85`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Executed `A_populate`, `B_stock_clean`, `B_fork_clean` (`-disable_cache`, `0` cache inspections), and `B_fork_incremental` in isolated subdirectories and isolated process sessions with zero cross-lane artifact or cache leakage.

## Known Limitations

Lanes run sequentially on the 4-core benchmark VM to avoid CPU contention skewing wall-time comparisons.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
