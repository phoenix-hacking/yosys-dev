# Evidence Record — `BAS-01`

- **Task ID:** `BAS-01`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Write the baseline source record with Yosys commit/tree, ABC gitlink and all other submodule identities; verify objects exist and retain immutable references without moving the comparison baseline silently.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
git cat-file -p 435977e97008578a4532da60e70f75b5e88d076d
git ls-tree -r 435977e97008578a4532da60e70f75b5e88d076d | grep '^160000'
git -C /tmp/yosys_stock_435977e97 submodule status
```

## Input / Output Digests

- Baseline Yosys commit: `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- Baseline ABC gitlink: `a51bf4a7bb38ce06ea3a544b1463b40832213917`; slang: `e222e7dc0250231312f14c37d47404a49df00fe2`; sv-elab: `b6e440d6a2586b93c2a43da676c207c8c2a15778`
- Fork Yosys commit: `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`); ABC: `87a6f1a1462d9aea58216913bf98e21c67b91949`; slang: `42710c788ce76cd08ce2080773e0b8286c428a05`; sv-elab: `3f267e5e86bf843369d298fb36d8e35e671aa83b`
- Toolchain lock JSON SHA-256: `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

All 8 baseline submodule gitlinks and all 8 fork submodule gitlinks verified as immutable reachable Git objects without moving the `435977e97` comparison anchor.

## Known Limitations

Shallow (`--depth 1`) submodule clones in `/tmp/yosys_stock_435977e97` retain exact pinned commits rather than full historical commit graphs.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
