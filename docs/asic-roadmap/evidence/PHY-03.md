# Evidence Record — `PHY-03`

- **Task ID:** `PHY-03`
- **Milestone / Workstream:** `M4` / `PHY`
- **Requirement:** Export cell/pin placement, net topology, estimated/routed RC, macro/blockage and congestion summaries; encode unavailable fields explicitly and test unit conversion.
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

- `phoenix_librelane_plugin.py` SHA-256: `ac6b7f0172f48cc6dfb96cb2b4a84b69bd6fb2eca0cecf6ca6527c36cfd4485a`
- SPEF A SHA-256: `12f8216bd3596017d07a6d3a678955b0bfdc0720e6a07d3c49a1b59b70032d6a`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Exported real `mock28` OpenDB placement (`1422` instances), global-route nets (`832` signal nets), macro blocks (`[{'inst': 'u_sram', 'master': 'sram_mock28_256x64m8_1rw', 'master_type': 'BLOCK', 'status': 'FIRM', 'orient': 'R0', 'x_um': 24.0, 'y_um': 24.0}]`), and OpenRCX SPEF net capacitances in normalized `um` (`dbu_per_um=2000`) and `fF`.

## Known Limitations

Per-GCell 3D routing congestion maps are summarized at net/stage level when GRT guides are present.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
