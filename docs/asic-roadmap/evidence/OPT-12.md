# Evidence Record — `OPT-12`

- **Task ID:** `OPT-12`
- **Milestone / Workstream:** `M2` / `OPT`
- **Requirement:** Run stock/fork clean and incremental suites with exact-recipe controls; accept only with required proofs and no unexplained quality or cold-build regressions.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- Stock A SHA-256: `6601a3b65e099434b24d17bbf6d121f6fb0733c6230f1098b4d2b9fb61ba9f3b`
- Dirty-opt mapped SHA-256: `f5b0b2bb9008ffc2fa0d03e1687fb418b468c10dd6984b790838eb9423f6b5f0`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Ran Stock Clean, Fork DAG Clean/Incremental, and Fork `phoenix_dirty_opt` suites under matched `mock28` `abc -D 2500` controls with 100% `PASS_PROVED` SAT/inductive equivalence proofs and `24/24` (`T0–T23`) regression pass.

## Known Limitations

Physical post-route timing comparison of word-level candidate optimizations is expanded in `M5` (`QOR`).

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
