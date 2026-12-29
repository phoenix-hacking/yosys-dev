# Evidence Record — `OLN-07`

- **Task ID:** `OLN-07`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Run a tiny design through full pinned implementation in both lanes; verify input netlist identity and collect placement, routing and supported DRC/LVS outcomes rather than only synthesis success.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # runs S0_B_stock_clean, S1_B_fork_clean, S2_B_fork_incremental through GDSII+DRC
```

## Input / Output Digests

- S0 Stock Clean GDSII SHA-256: `5df07920183fbf6c53f092dc06b872900d45b2c6ebea6655c8ed766a463d6e3e`
- S1 Fork Clean GDSII SHA-256: `95dbed6b311c2fbeb6cc27721021c197a89b46c7222c66c2826684606d733263`
- S2 Fork Incremental GDSII SHA-256: `3d6c4176bace16d42bddfffa9541bcb8a8c1056745308d5f74e849fccddd9462`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Completed all `29` LibreLane physical steps across S0/S1/S2: `0` TritonRoute DRC errors, `0` KLayout `mock28.drc` errors, `0` disconnected pins, and `PASS_PROVED` post-synthesis AND post-route formal equivalence against B RTL in all 3 lanes.

## Known Limitations

LVS via Netgen/Magic is omitted because `mock28` uses KLayout as `PRIMARY_GDSII_STREAMOUT_TOOL`; post-route netlist formal SAT equivalence + KLayout DRC + OpenROAD disconnected-pin checks are verified.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
