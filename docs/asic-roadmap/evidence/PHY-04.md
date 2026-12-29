# Evidence Record — `PHY-04`

- **Task ID:** `PHY-04`
- **Milestone / Workstream:** `M4` / `PHY`
- **Requirement:** Build correspondence across synthesis import and downstream buffering/sizing/cloning; distinguish original semantic lineage from current physical object identity and verify mappings on actual netlists.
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

- `phoenix_tim_phy.cc` SHA-256: `2ba982d32db92290cfa59905daaafb222ec7617c0aacb5d818ae7e5d91a8632e`
- ODB A SHA-256: `f468777c4b12a79d7a6ac1081711219c269d8ce8647e2d212f9c87d46a761d32`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Mapped post-PnR OpenDB instances back to synthesis lineage on `m3_sram_soc`: `542` logical synthesis cells/macros matched and `3703` physical CTS/resizer/tap/filler cells classified (`unclassified_cells=70`).

## Known Limitations

Resizer buffer/clone naming prefixes (`clkbuf_`, `hold`, `setup`, `rebuffer`, `split`, `FILLER_`, `TAP_`) follow OpenROAD conventions.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
