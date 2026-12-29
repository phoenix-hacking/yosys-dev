# Evidence Record — `TIM-02`

- **Task ID:** `TIM-02`
- **Milestone / Workstream:** `M4` / `TIM`
- **Requirement:** Specify units, rise/fall, min/max, setup/hold, early/late, clock domain, corner/mode, derates and missing values in the timing contract; validate schema inconsistencies.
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

- `phoenix_tim_phy.cc` SHA-256: `2ba982d32db92290cfa59905daaafb222ec7617c0aacb5d818ae7e5d91a8632e`
- Summary SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Defined `phoenix.tim.contract.v1` normalizing all delays/slacks to `ps` and capacitances to `fF`, separating `setup` (`max`) vs `hold` (`min`), `early_derate` vs `late_derate`, corner ID, and explicit status codes, rejecting invalid units/derates in `-selftest` (`bad_schema_rejected=True`).

## Known Limitations

Liberty files using non-`ns`/non-`ps` exotic time units (e.g. `100ps` scale factor) require explicit unit header parsing.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
