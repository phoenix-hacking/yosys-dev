# Evidence Record — `DAG-10`

- **Task ID:** `DAG-10`
- **Milestone / Workstream:** `M2` / `DAG`
- **Requirement:** Compare precise-summary invalidation against conservative full recomputation across changed child behavior, unchanged ports, package edits and revision reversals; keep a forced-conservative debug mode.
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

- RTL B (boundary-preserving) SHA-256: `c7401beb51729f48f088734c63c75c89f537798892364dadf2b97057d6af862b`
- RTL C (boundary-changing) SHA-256: `97f548db1843b707fd770e9e9393ba298afc5a2c749ea86fabb7a821ec468265`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Compared `-precise_boundary` (`761.442 ms`, `7/8` units hit cache when `het_const_tap` changed internally without altering boundary facts) vs `-conservative` (`1346.994 ms`, ancestor chain rebuilt), boundary-changing edit `C` (`1024.204 ms`, propagated cleanly, proof `PASS_PROVED`), and revision reversal `C -> A` (`499.489 ms`, `32/32` stage hits!).

## Known Limitations

`-conservative` remains available as a debug/verification flag whenever exact structural ancestor rebuild is desired.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
