# Evidence Record — `CAS-10`

- **Task ID:** `CAS-10`
- **Milestone / Workstream:** `M1` / `CAS`
- **Requirement:** Add opt-in configuration and stats for lookup/hit/miss/rejection/hash/load/store costs; prove disabled mode does not inspect or depend on cache state.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T20.2 -disable_cache zero-inspection proof]
```

## Input / Output Digests

- `passes/phoenix/phoenix_map_cache.cc` SHA-256: `4b3e7c6fb7c80007091e35f8b9725c9c002ff360c3c376912684fd4a78bac1ec`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Emits fine-grained `hash_ms`, `lookup_ms`, `load_ms`, `mapper_ms`, `store_ms`, `gc_ms`, and `cache_fs_inspections`; in `-disable_cache` / `-cache_mode off`, verified `cache_fs_inspections == 0` and non-creation of `-cache_dir` in both standalone `T20` and LibreLane `S1_B_fork_clean`.

## Known Limitations

Cache remains strictly opt-in via `phoenix_map_cache` / `phoenix_hier_synth`; upstream `synth` and `abc` passes remain 100% unmodified.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
