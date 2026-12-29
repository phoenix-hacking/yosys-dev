# Evidence Record — `DAG-12`

- **Task ID:** `DAG-12`
- **Milestone / Workstream:** `M2` / `DAG`
- **Requirement:** Prove and benchmark heterogeneous local-edit histories, no-ops and broad edits; target meaningful multi-x improvement only on predeclared synthesis-dominated cases and publish residual bottlenecks.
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

- B_pres mapped SHA-256: `ba3fa70a037d5ecc41f961157469e56dc6288ceeb22600b6f011cb18a00fd8e7`
- Summary SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Benchmarked & formally proved `m2_het_soc8` across Cold (`2529.93 ms`), Warm no-op (`491.238 ms`, `5.15x`), Local boundary-preserving edit (`761.442 ms`, `3.32x`, proof `PASS_PROVED`), and Boundary-changing edit (`1024.204 ms`, proof `PASS_PROVED`).

## Known Limitations

Residual warm turnaround is dominated by initial RTL parsing and final top-level `write_verilog` serialization.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
