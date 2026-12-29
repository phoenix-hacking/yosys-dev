# Evidence Record — `MEM-11`

- **Task ID:** `MEM-11`
- **Milestone / Workstream:** `M3` / `MEM`
- **Requirement:** Replay mixed CPU/DSP/GPU memory-interface fixtures through proof and physical smoke lanes with licensed/redistributable models; include a deliberately incorrect wrapper rejected by the oracle.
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

- Netlist A SHA-256: `04f925f49597e41e7d9a5eec70ba488009beca34704892662c9f29eea2fd74ff`
- ODB A SHA-256: `f468777c4b12a79d7a6ac1081711219c269d8ce8647e2d212f9c87d46a761d32`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Executed full LibreLane `3.1.1` physical PnR (`PhoenixPhysicalFlow` with `Odb.ManualMacroPlacement` + `OpenROAD.CutRows` + `OpenROAD.RCX` + `KLayout.DRC`) on `m3_sram_soc` (`sram_mock28_256x64m8_1rw` + `scratch_rf` + ALU): `run_a_tr_drc=0`, `run_b_tr_drc=0`, `A->B` incremental cache hit on unchanged parent, AND rejected seeded faulty byte-mask wrapper via sequential SAT (`mem_faulty_wrapper_rejected=True`).

## Known Limitations

Physical macro placement coordinates (`22.0, 22.0`, `Orientation.N`) are supplied explicitly via LibreLane `MACROS` config.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
