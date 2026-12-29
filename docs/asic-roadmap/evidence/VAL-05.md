# Evidence Record — `VAL-05`

- **Task ID:** `VAL-05`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Provide functional mapped-cell models and an explicit model-selection contract; test that empty blackboxes cannot accidentally turn a required correctness claim into a vacuous pass.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val05_vacuity_reject
```

## Input / Output Digests

- Functional `tiny_asic_m0_cells.v` SHA-256: `2da3e2d1a666ca13064ede8422352c47875f32123c72cdae120404f2fd9c4bf4`
- Functional `mock28_stdcell_svt.v` SHA-256: `86848ceb2a555211427edaa781e9b244cc13fc7d4d818b6fa20990de3dfda266`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Enforced explicit functional mapped-cell model contract and structural anti-vacuity pre-check: substituting empty `module ... endmodule` stubs deterministically failed with `FAIL_VACUOUS_BLACKBOX`.

## Known Limitations

Liberty-derived behavioral wrappers model functional logic and async clear/preset polarity, not gate-level setup/hold X-propagation (timing is checked separately by OpenSTA).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
