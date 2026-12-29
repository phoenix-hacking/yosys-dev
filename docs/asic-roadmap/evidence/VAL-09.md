# Evidence Record — `VAL-09`

- **Task ID:** `VAL-09`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Add local/shared-module, parameter/generate, interface-width, package/include/define and memory-init edits; store expected dependency outcomes separately from measured compiler outcomes.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val09 5 RTL/structural edit classes
```

## Input / Output Digests

- Toolchain lock SHA-256: `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Replayed all 5 structural edit classes (`B_local_fir`, `B_shared_util`, `B_param_width`, `B_mem_init`, and `B_sv_package_read_slang` via `read_slang`): `5/5` matched predeclared expected invalidation sets (`100%` precision) and proved `PASS_PROVED` against B RTL.

## Known Limitations

Elaboration still parses the full compilation unit before `phoenix_hier_synth` skips unchanged module mapping (`FEN` incremental elaboration is Milestone M6).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
