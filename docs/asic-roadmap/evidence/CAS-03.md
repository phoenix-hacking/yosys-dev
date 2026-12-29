# Evidence Record — `CAS-03`

- **Task ID:** `CAS-03`
- **Milestone / Workstream:** `M1` / `CAS`
- **Requirement:** Define producer/build/plugin identity and effective dependency descriptors; keep filenames/timestamps separate from content and avoid name normalization until selection/constraint semantics are accounted for.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T20.4], [T20.6]
```

## Input / Output Digests

- Fork producer binary SHA-256 (`/proc/self/exe`): `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be`
- Fork vendored `yosys-abc` SHA-256: `fecd8bfdd815a10c39eaf24105ef7df23684602d96e3da10e5ed830408712e5c`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Producer identity hashes `yosys_version_str`, `/proc/self/exe` SHA-256, mapper backend & `yosys-abc` executable SHA-256; dependencies hash file contents (Liberty, script, constraints, SDC), proven 100% invariant to `+3600s` `utime` mtime changes while invalidating on nanosecond-preserved content edits.

## Known Limitations

Dynamically `dlopen`-loaded third-party plugins outside `build/yosys` would need explicit `-plugin` digest registration (none used in M0/M1).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
