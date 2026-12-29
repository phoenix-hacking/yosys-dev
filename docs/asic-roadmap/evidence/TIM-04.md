# Evidence Record — `TIM-04`

- **Task ID:** `TIM-04`
- **Milestone / Workstream:** `M4` / `TIM`
- **Requirement:** Implement a clean file/sidecar provider using identical Liberty/SDC/parasitic assumptions to OpenLane; capture exact timing commands and reference inputs.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- SPEF A SHA-256: `12f8216bd3596017d07a6d3a678955b0bfdc0720e6a07d3c49a1b59b70032d6a`
- Netlist A SHA-256: `04f925f49597e41e7d9a5eec70ba488009beca34704892662c9f29eea2fd74ff`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Implemented `run_opensta_sidecar_query` consuming the exact mapped Verilog, merged stdcell+SRAM Liberty (`nom_tt`/`min_ff`/`max_ss`), authoritative SDC, and OpenRCX `.spef` parasitics used by LibreLane (`nom_tt WNS=2454.95 ps`, `min_ff WNS=3109.31 ps`, `max_ss WNS=828.466 ps`).

## Known Limitations

Each scenario spawns a clean isolated `sta` invocation; persistent daemon socket pooling is optional future optimization.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
