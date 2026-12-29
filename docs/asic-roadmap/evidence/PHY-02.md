# Evidence Record — `PHY-02`

- **Task ID:** `PHY-02`
- **Milestone / Workstream:** `M4` / `PHY`
- **Requirement:** Specify netlist/ODB revision, topology, library/SDC/scenario identity, coordinate/RC units, model fidelity and freshness; reject mismatched context before candidate evaluation.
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

- `phoenix_tim_phy.cc` SHA-256: `2ba982d32db92290cfa59905daaafb222ec7617c0aacb5d818ae7e5d91a8632e`
- ODB A SHA-256: `f468777c4b12a79d7a6ac1081711219c269d8ce8647e2d212f9c87d46a761d32`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Specified `phoenix.phy.context.v1` with `odb_sha256`, `spef_sha256`, `netlist_sha256`, `liberty_sha256`, `sdc_sha256`, `dbu_per_um`, and `fidelity`, rejecting mismatches before candidate evaluation (`context_status=FRESH_VALID`, `stale_rejected_5_of_5=True`).

## Known Limitations

Any digest mismatch conservatively rejects physical context rather than attempting heuristic fuzzy matching.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
