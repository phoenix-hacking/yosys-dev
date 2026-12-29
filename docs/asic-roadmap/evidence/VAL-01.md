# Evidence Record — `VAL-01`

- **Task ID:** `VAL-01`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Define a case/transition manifest containing source revisions, ordered files, defines, parameters, intended edit, expected invalidation, models, constraints and required proof level; validate incomplete cases.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val01 transition manifest validation
```

## Input / Output Digests

- Toolchain lock SHA-256: `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Validated `phoenix.val.transition_manifest.v1` covering ordered A/B source files, defines, parameters, intended edit, expected rebuilt vs reused units, functional cell models, SDC constraints, and proof level; incomplete manifests deterministically rejected.

## Known Limitations

Multi-step >2-revision histories are chaining sequences of `transition_manifest.v1` transitions (exercised in `VAL-11`).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
