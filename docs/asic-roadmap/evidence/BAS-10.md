# Evidence Record — `BAS-10`

- **Task ID:** `BAS-10`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Implement concurrent process-tree memory accounting or isolated cgroup accounting; document sampling, shared-memory limitations and peak definition; do not sum independent per-process peaks as a concurrent peak.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: bas10_concurrent_rss
```

## Input / Output Digests

- Harness `tools/run_m0_m1_acceptance.py` SHA-256: `a217059d77b81fe706db3e25a40bb03cc0b03322bad759938cc73c1479786035`
- Metrics summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`ConcurrentTreeMemorySampler` sampled `/proc/<pid>/statm` across concurrent parent+child processes at `8 ms` cadence, measuring `peak_concurrent_rss_kb = 49144 KiB` (`>= 2` live processes simultaneously) without summing non-overlapping historical peaks.

## Known Limitations

`/proc/<pid>/statm` resident pages count shared glibc/executable pages once per active process rather than PSS (`smaps_rollup`), documented conservatively as an upper bound on concurrent physical footprint.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
