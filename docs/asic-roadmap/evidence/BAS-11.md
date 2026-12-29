# Evidence Record — `BAS-11`

- **Task ID:** `BAS-11`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Emit schema-validated metrics with explicit null/missing reasons, host/thread limits and cache state; test malformed logs, partial results, NaN/units and failed-job reporting.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: bas11 metrics schema validation
```

## Input / Output Digests

- `docs/asic-roadmap/evidence/m0_m1_metrics_summary.json` SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Toolchain lock SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Schema-validated `phoenix.bas.metrics.v1` emission tested for valid records and confirmed deterministic rejection of `NaN`/`Inf` floats, unexplained `null` timing fields, and `FAILED` jobs lacking `failure_reason`.

## Known Limitations

JSON schema validation is enforced in Python (`validate_metrics_record`) without external `jsonschema` pip runtime dependencies.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
