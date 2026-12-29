# Evidence Record — `MEM-07`

- **Task ID:** `MEM-07`
- **Milestone / Workstream:** `M3` / `MEM`
- **Requirement:** Validate macro timing/LEF/netlist/power-pin interface consistency in OpenLane; separate synthesis blackboxing, functional proof and physical integration responsibilities.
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
- Summary SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

`validate_macro_lef_lib_verilog` verified 100% pin/bus/direction/power-pin (`VDD`/`VSS`) consistency across `sram_mock28_256x64m8_1rw.lef`, `sram_mock28_256x64m8_1rw_tt_0p90v_25c.lib.gz`, and `sram_mock28_256x64m8_1rw_blackbox.v` (`consistent=True`, `7` signal buses/pins + `VDD`/`VSS`).

## Known Limitations

Internal transistor-level CDL LVS of hard SRAM bitcells is handled by physical signoff (`KLayout`/`open-pv-drc-lvs`) rather than Yosys.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
