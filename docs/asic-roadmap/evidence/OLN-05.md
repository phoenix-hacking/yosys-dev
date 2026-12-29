# Evidence Record — `OLN-05`

- **Task ID:** `OLN-05`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Define the external handoff: mapped Verilog, authoritative SDC references, macro manifest, correspondence and diagnostics; distinguish pass-through constraints from any deliberate rewritten constraints.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: oln05 handoff_manifest.json & yosys_asic_change_v1.json
```

## Input / Output Digests

- S2 mapped netlist SHA-256: `36c5130776bd8b34f6d6727ba102268b1c3a8078fa102077ba77cc1eeae41e65`
- Authoritative SDC SHA-256: `efab9d32c5c024422331d5b9fa5059e79aebe2410672241f7eb68c74c544a386`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Emitted `phoenix.openlane.handoff.v1` (`handoff_manifest.json`) and `yosys-asic-change-v1` (`yosys_asic_change_v1.json`) pairing mapped Verilog `.nl.v`, `PASS_THROUGH_UNMODIFIED` authoritative SDC digest, macro list, unit port correspondence, and cache stats.

## Known Limitations

Macro manifest array is empty on standard-cell-only `val_soc_4blk` (`MEM` hard-macro handoff lands in Milestone M3).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
