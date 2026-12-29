# Evidence Record — `VAL-11`

- **Task ID:** `VAL-11`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Replay A→B→C→A, branch divergence, delete/recreate-under-same-name, rename and interrupted/corrupt artifact scenarios; prevent stale output resurrection and invalid cross-revision proof reuse.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val11 A->B->C->A + corrupt replay
```

## Input / Output Digests

- Toolchain lock SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Replayed `A1 -> B -> C -> A2_return` with 1-byte `.il` corruption injected prior to `A2_return`: `A2_return` detected & evicted `1` corrupt entry, reused `5` valid A entries, rebuilt `1` module, prevented stale B/C resurrection, and proved `PASS_PROVED` against A RTL.

## Known Limitations

Cross-revision proof results themselves are always re-executed freshly on the final B/A netlist in M0/M1 (proof caching is deferred to Stretch R08).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
