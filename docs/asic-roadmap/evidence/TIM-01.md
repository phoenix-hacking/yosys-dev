# Evidence Record — `TIM-01`

- **Task ID:** `TIM-01`
- **Milestone / Workstream:** `M4` / `TIM`
- **Requirement:** Pin the actual OpenSTA version/API used by the flow and record scenario support; inspect integration/licensing requirements without assuming an upstream API exists in the pinned OpenROAD build.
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

- `passes/phoenix/phoenix_tim_phy.cc` SHA-256: `2ba982d32db92290cfa59905daaafb222ec7617c0aacb5d818ae7e5d91a8632e`
- Toolchain lock SHA-256: `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Pinned standalone OpenSTA `2.6.0` (`sha256:332c81fb3bf6e7126ed5016a88d01002cfa0067625d63299360c981c025f4075`) alongside OpenROAD `v2.0-17598-ga008522d8`, verifying multi-scenario (`nom_tt`, `min_ff`, `max_ss`) timing + SPEF parasitic reading.

## Known Limitations

Uses clean file/process sidecar invocation (`sta -no_init -exit`) rather than linking GPLv3 OpenSTA C++ libraries into Yosys core.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
