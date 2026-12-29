# Evidence Record — `CAP-12`

- **Task ID:** `CAP-12`
- **Milestone / Workstream:** `M3` / `CAP`
- **Requirement:** Publish cold/warm wall time, aggregate memory and scaling, including worst regressions; assess the aspirational 30% RSS reduction only on predeclared cases with removable duplication.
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

- `docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json` SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Toolchain lock SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Published cold/warm wall time (`2529.93 -> 491.238 ms`), process-tree RSS (`75636 KiB`), 4-worker shared Liberty savings (`75.0%` reduction in Liberty template bytes: `107365696 -> 26841424` bytes), single-unit snapshot reduction (`26656 -> 3456` bytes), and `10k..1M` scaling curves.

## Known Limitations

30%+ memory savings apply specifically to multi-worker shared-library and single-unit snapshot structures rather than baseline single-module ABC RSS.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
