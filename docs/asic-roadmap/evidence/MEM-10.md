# Evidence Record — `MEM-10`

- **Task ID:** `MEM-10`
- **Milestone / Workstream:** `M3` / `MEM`
- **Requirement:** Add macro-boundary invalidation to hierarchical artifacts and timing context; changed abstract/timing models may preserve RTL elaboration while invalidating characterization and physical state.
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
- Netlist A SHA-256: `04f925f49597e41e7d9a5eec70ba488009beca34704892662c9f29eea2fd74ff`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Recorded macro LEF/Liberty/GDS/blackbox-Verilog SHA-256 digests in `handoff_manifest.json['macro_manifest']` (`lef_sha256=1200f2d70c47f0b1…`, `liberty_sha256=95762dd1e731eedc…`) so abstract/timing changes invalidate physical & STA state without corrupting RTL elaboration.

## Known Limitations

Macro GDSII changes require KLayout streamout/DRC rerun even when macro Liberty/LEF stay unchanged.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
