# Evidence Record — `OLN-08`

- **Task ID:** `OLN-08`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Capture post-synthesis/post-place/post-route metrics with units, scenarios and missing-value handling; normalize only presentation, not physically different definitions into apparently identical metrics.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # extracts normalized post-synth & post-route multi-corner metrics
```

## Input / Output Digests

- `docs/asic-roadmap/evidence/m0_m1_metrics_summary.json` SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- S2 post-route netlist SHA-256: `4f2c163dda2ca8591fdc92e9b0eb9897a22ab703cdb26a5862d20ffe9a3985bb`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Captured post-synth and 3-corner post-route OpenSTA metrics (`2.50 ns` clock): S0 (`area=2396.88 um^2`, `WL=7618.0 um`, `TT WNS=0.0 ns`, `SS WNS=0.0 ns`), S1 (`area=2419.92 um^2`, `WL=7663.0 um`, `TT WNS=0.0 ns`), S2 (`area=2419.92 um^2`, `WL=7663.0 um`, `TT WNS=0.0 ns`).

## Known Limitations

Synthesis pre-PnR area reports logic cells prior to CTS buffers/hold-repair/decap insertion; post-route stdcell area is reported separately without conflating the two.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
