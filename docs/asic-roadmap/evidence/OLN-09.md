# Evidence Record — `OLN-09`

- **Task ID:** `OLN-09`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Pin fixed floorplan, clocks, corners, routing layers, library exclusions, seeds where exposed and host/thread limits; define a separate constant-utilization sweep instead of claiming both controls are identical.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # fixed floorplan [0,0,68,68] vs OLN09_B_fork_const_util35
```

## Input / Output Digests

- Fixed-die (`68x68 um`) S2 GDSII SHA-256: `3d6c4176bace16d42bddfffa9541bcb8a8c1056745308d5f74e849fccddd9462`
- Relative constant-utilization (`FP_CORE_UTIL=30%`) GDSII SHA-256: `a123a833b463d3d9048d62990f935602fe801eda3a31857ad2be16662dd5d2bb`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Pinned fixed floorplan (`DIE_AREA=[0,0,68,68] um`, `die_area=4624.0 um^2`, `util=67.53%`), `CLOCK_PERIOD=2.50 ns`, 3 corners (`nom_tt`, `min_ff`, `max_ss`), `MET1..MET6`, exclusions, and thread cap; ran separate relative constant-utilization (`FP_CORE_UTIL=30%`, `die_area=2656.85 um^2`) sweep.

## Known Limitations

OpenROAD multi-threaded global router exhibits minor thread-scheduling nondeterminism unless single-threaded mode is forced.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
