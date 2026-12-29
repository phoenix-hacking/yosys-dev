# Evidence Record — `OLN-10`

- **Task ID:** `OLN-10`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Define OpenLane state invalidation on changed netlist/SDC/library; test resume-from-state separately from native synthesis reuse and forbid carrying stale ODB/parasitics into a clean-control lane.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: oln10 validate_state_handoff_freshness
```

## Input / Output Digests

- Prior A netlist SHA-256: `67b0831fa8518435c245373469713e1ee8a3807129509e220e9d23db388ad4aa`
- Updated B netlist SHA-256: `36c5130776bd8b34f6d6727ba102268b1c3a8078fa102077ba77cc1eeae41e65`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`validate_state_handoff_freshness` verified reusable state on unchanged `(netlist, SDC, Liberty)` (`True`) and deterministically invalidated physical state on changed B netlist (`['INVALIDATE_MAPPED_NETLIST_CHANGED']`) and changed SDC (`['INVALIDATE_AUTHORITATIVE_SDC_CHANGED']`).

## Known Limitations

Every S0/S1/S2 physical benchmark lane runs in a fresh `run_tag` directory with zero inherited `.odb`/`.spef` state.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
