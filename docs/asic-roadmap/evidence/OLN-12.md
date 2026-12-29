# Evidence Record — `OLN-12`

- **Task ID:** `OLN-12`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Publish the integration smoke report and compatibility matrix; identify ORFS-only options as precedents, not OpenLane configuration, and leave physical ECO disabled until ECO gates pass.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py && python3 -B tools/audit_asic_progress.py
```

## Input / Output Digests

- `docs/asic-roadmap/evidence/m0_m1_metrics_summary.json` SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- `integrations/openlane/phoenix_librelane_plugin.py` SHA-256: `7e14d481974e62d967c7244576755e27653be3ccb48e3386582c1d3762286055`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Published full LibreLane 3.1.1 smoke report (`S0` vs `S1` vs `S2`) and compatibility matrix distinguishing LibreLane 3.1.1 (`Config`/`Step`/`State`, `CELL_LIBS`, `PNR_SDC_FILE`) from ORFS-only precedents (`SYNTH_CHECKPOINT`, `SYNTH_HIERARCHICAL`), with `physical_eco_enabled: false` gated on M7.

## Known Limitations

Physical placement/routing ECO consumption of `yosys-asic-change-v1` remains intentionally disabled (`OLN-12_PHYSICAL_ECO_DISABLED_UNTIL_M7_ECO_GATES_PASS`).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
