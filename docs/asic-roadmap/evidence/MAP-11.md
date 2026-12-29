# Evidence Record — `MAP-11`

- **Task ID:** `MAP-11`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Replay real B edits through the chosen OpenLane step, prove B output, and compare fork-clean/fork-incremental results under the same partition/recipe; include output/export and cache overhead.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # runs A_fork_populate, S0_B_stock_clean, S1_B_fork_clean, S2_B_fork_incremental
```

## Input / Output Digests

- S1 Fork Clean mapped netlist SHA-256: `36c5130776bd8b34f6d6727ba102268b1c3a8078fa102077ba77cc1eeae41e65` (`10885.815 ms`)
- S2 Fork Incremental mapped netlist SHA-256: `36c5130776bd8b34f6d6727ba102268b1c3a8078fa102077ba77cc1eeae41e65` (`5282.378 ms`, `5/6` hits, `1` mapper exec)
- S2 routed GDSII SHA-256: `3d6c4176bace16d42bddfffa9541bcb8a8c1056745308d5f74e849fccddd9462` (`0` DRC errors)
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Replayed real local FIR tap edit (`A -> B`) through `Phoenix.YosysSynthesis` + full LibreLane 3.1.1 PnR: Fork Clean synth `10885.815 ms` (`6` mapper execs) -> Fork Incremental synth `5282.378 ms` (`1` mapper exec, `5/6` hits), matched post-route QoR (`area=2419.92 um^2`, `TT WNS=0.0 ns`, `0` DRC), and `PASS_PROVED` post-synth & post-route equivalence against B RTL.

## Known Limitations

Downstream physical PnR still executes clean full placement/CTS/routing in M1 (`S2`), so total RTL-to-GDS turnaround remains dominated by OpenROAD/KLayout until M7 physical ECO lands.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
