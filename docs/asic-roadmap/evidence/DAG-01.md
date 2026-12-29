# Evidence Record — `DAG-01`

- **Task ID:** `DAG-01`
- **Milestone / Workstream:** `M2` / `DAG`
- **Requirement:** Define elaborated, coarse, technology-independent and mapped stage contracts: consumed inputs, emitted artifacts, script boundaries, permitted side effects and default fallback for unclassified passes.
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

- `passes/phoenix/phoenix_dag_stage.cc` SHA-256: `79e4e01dcce0dee223d12269143c562962a1259d76757970e2f3446f4b83a6ef`
- Toolchain lock SHA-256: `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Defined explicit 4-stage `StageContractSpec` (`elaborated`, `coarse`, `tech_indep`, `mapped`) under `phoenix.dag.stage_abi.v1`, recording consumed inputs, boundary-fact usage, Liberty/delay dependencies, roundtrip guarantees, and clean cache-off fallback for unclassified passes.

## Known Limitations

Custom out-of-tree Yosys plugins not listed in `classified_coarse_passes()` trigger conservative clean fallback.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
