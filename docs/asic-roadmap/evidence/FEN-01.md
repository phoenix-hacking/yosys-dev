# Evidence Record — `FEN-01`

- **Task ID:** `FEN-01`
- **Milestone / Workstream:** `M6` / `FEN`
- **Requirement:** Profile frontend/elaboration contribution after stage reuse and audit the pinned frontend's actual incremental APIs; choose a limited compilation-unit prototype rather than assuming parsing is file-local.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `bb948db7489ab681908a2022d8ad23f514d2e8a5` (tree `881be3f9f073d1e829bdd81ee6fcb8a4d255cfab`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh
python3 -B tools/run_m5_m6_m7_m8_acceptance.py
python3 -B tools/audit_asic_progress.py --selftest-negative
```

## Input / Output Digests

- `phoenix_hie_fen_reg.cc` SHA-256: `2d36cf3971ec1ee15d74017f90fe7707c6b908d5d66892298baab3d111c9e018`
- Hier RTL SHA-256: `5bbfc61c46400069a70962689688006a980aae6994797f8880f2714d88dd0df0`
- Master M5–M8 metrics bundle (`docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json`): `deb5063f0efbb79fa4a8e6d7c93681b27d00ae84000b123ef68409ee0d6a3219`

## Measured Metrics & Outcomes

Executed cold/warm `phoenix_fen_elab -top m6_top -shadow_verify -selftest`: `cold_passed=True`, `warm_passed=True`. Verified include/package/define/file-order tracking, comment vs directive separation, revision reversal rejection, and clean-frontend shadow parity.

## Known Limitations

Exotic unparsed SystemVerilog preprocessor side effects fall back safely to clean full elaboration.

## Verification Receipt

- **Automated Harness:** `tools/run_m5_m6_m7_m8_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`28/28` `T0–T27` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS, `240/240` core, `0/48` research).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, live OpenROAD/OpenSTA/LibreLane physical ECO + rollback checks, and clean `/tmp` cold reproduction.
