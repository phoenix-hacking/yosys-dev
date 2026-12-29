# Evidence Record — `PHY-01`

- **Task ID:** `PHY-01`
- **Milestone / Workstream:** `M4` / `PHY`
- **Requirement:** Inspect the pinned OpenROAD/OpenDB Tcl/Python/C++ interfaces and define the smallest supported provider; prefer existing interfaces and document any narrowly necessary upstream patch.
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

- `phoenix_librelane_plugin.py` SHA-256: `ac6b7f0172f48cc6dfb96cb2b4a84b69bd6fb2eca0cecf6ca6527c36cfd4485a`
- Toolchain lock SHA-256: `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Inspected pinned OpenROAD `v2.0-17598-ga008522d8` OpenDB Tcl API (`ord::get_db`, `getDieArea`, `getCoreArea`, `getInsts`, `getNets`, `getITerms`, `getBTerms`) and implemented `extract_openroad_physical_context` with zero upstream OpenROAD C++ patches.

## Known Limitations

Uses snapshot JSON transport (`phoenix.phy.context.v1`) decoupled from OpenROAD internal C++ ABI.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
