# Evidence Record — `MAP-10`

- **Task ID:** `MAP-10`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Port the backend-neutral contract to the second mapping path or document its blocked support; never attribute mapper-algorithm changes to caching in performance/QoR reports.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: map10_cut_map & map10_abc_new
```

## Input / Output Digests

- `passes/phoenix/phoenix_cut_mapper.cc` SHA-256: `b4f171ee6afd6656ad9537a124fa0e7ca55729b20a33358af3d85aacc4a8a3aa`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Ported backend-neutral CAS/MAP contract across all 3 mapper paths (`-mapper abc`, `-mapper cut_map`, `-mapper abc_new`), keeping `mapper_backend` in the canonical key so QoR/runtime comparisons never conflate backend changes with caching: `cut_map` `{'cold_ms': 510.949, 'warm_ms': 35.138, 'warm_mapper_executions': 0, 'formal_proof': 'PASS_PROVED'}`, `abc_new` `{'cold_ms': 3467.51, 'warm_ms': 32.758, 'warm_mapper_executions': 0, 'formal_proof': 'PASS_PROVED'}`.

## Known Limitations

Benchmark scorecard comparisons in `ASIC_PROGRESS.md` strictly hold `-mapper abc` constant across Stock Clean, Fork Clean, and Fork Incremental.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
