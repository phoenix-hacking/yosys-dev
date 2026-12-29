# Evidence Record — `VAL-10`

- **Task ID:** `VAL-10`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Add mapping-script, library-content-with-unchanged-timestamp, mapper-binary, SDC and exclusion-list changes; confirm the harness distinguishes semantic, mapping and analysis invalidation.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val10 non-RTL invalidation matrix
```

## Input / Output Digests

- Toolchain lock SHA-256: `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Verified exact invalidation across unchanged-timestamp Liberty mutation (`{'hits': 0, 'misses': 6, 'mapper_executions': 6}`), ABC script change (`6/6` misses), ABC binary change (`6/6` misses), `-dont_use` change (`6/6` misses), and SDC change manifest tracking while baseline warm run hit `6/6` (`0` mapper execs).

## Known Limitations

Pass-through SDC changes update `yosys-asic-change-v1` `constraint_digest` and invalidate physical state (`OLN-10`), while `-D`/`-constr` changes directly invalidate mapping keys.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
