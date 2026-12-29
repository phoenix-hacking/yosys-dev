# Evidence Record — `DAG-02`

- **Task ID:** `DAG-02`
- **Milestone / Workstream:** `M2` / `DAG`
- **Requirement:** Implement deterministic stage export with preserved semantic attributes, selection context and relevant provenance; test output ordering and identical repeated runs before claiming byte-exact reuse.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- `phoenix_dag_stage.cc` SHA-256: `79e4e01dcce0dee223d12269143c562962a1259d76757970e2f3446f4b83a6ef`
- Cold mapped netlist SHA-256: `775fcd82ec43d0441caf2ce94a9fb5110e45c3fd5af4614eed703b48b9d703eb`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

`export_deterministic_stage_rtlil` clones each unit into an isolated `RTLIL::Design`, stamps `\phoenix_dag_stage`, normalizes ports, and verifies byte-identical repeated output (`byte_exact_repeat=True`, cold==warm netlist SHA-256 `True`).

## Known Limitations

Cross-design `TwinePool` handle numbering can re-index internal handle IDs on re-import while preserving 100% boundary/structural correspondence.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
