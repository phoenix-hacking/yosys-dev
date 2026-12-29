# Evidence Record — `OLN-03`

- **Task ID:** `OLN-03`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Implement explicit stock/fork selection inside the chosen container/Nix/native packaging model; log executable digests from inside the real step and reject wrong or missing binaries.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: oln03 step digest verification & wrong-binary rejection
```

## Input / Output Digests

- Stock step-logged Yosys SHA-256: `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff` (expected `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`)
- Fork Clean step-logged Yosys SHA-256: `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be` (expected `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be`)
- Fork Inc step-logged Yosys SHA-256: `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be` (expected `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be`)
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Verified live SHA-256 hashing of `PHOENIX_YOSYS_BIN` from inside `Phoenix.YosysSynthesis.run()`, logged into `handoff_manifest.json` and LibreLane metrics, with `StepException` raised on deliberate SHA-256 mismatch or missing executable.

## Known Limitations

Requires `PHOENIX_YOSYS_BIN` and `PHOENIX_YOSYS_EXPECTED_SHA256` to be supplied in the LibreLane flow config.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
