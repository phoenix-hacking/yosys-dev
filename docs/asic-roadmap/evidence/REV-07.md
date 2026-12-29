# Evidence Record — `REV-07`

- **Task ID:** `REV-07`
- **Milestone / Workstream:** `M2` / `REV`
- **Requirement:** Integrate canonical signal mapping with conservative rebuild on potentially splitting deletion/reconnection; add regressions that fail under naïve persistent union-find reuse.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- `phoenix_rev_opt.cc` SHA-256: `329c9441b936f5901239462432771d8abe3d358e118857e4f46f0620a41ab220`
- Summary SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Integrated `CanonSigMapSnapshot` with conservative rebuild on potentially-splitting `new_connections`/cell-removal events and proved the built-in regression fails under naive persistent union-find while passing under `RevAnalysisRegistry` (`union_find_split_regression_caught=True`).

## Known Limitations

Potentially-splitting edits rebuild the module `SigMap` in `O(W + C)` linear time rather than maintaining dynamic decremental graph connectivity.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
