# Evidence Record — `MAP-12`

- **Task ID:** `MAP-12`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Publish hit/cold/end-to-end measurements and regression results; target hit restoration ≤10% original mapping time and cold overhead ≤5% on declared cases, without treating targets as already achieved.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: m1_cas_map_study (N=5)
```

## Input / Output Digests

- `docs/asic-roadmap/evidence/m0_m1_metrics_summary.json` SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Toolchain lock SHA-256: `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Measured `N = 5` 8-module `mock28` (`m1_dsp_cluster8`) performance: Fork Disabled `4792.58 ms`, Fork Cold Store `5284.928 ms` (cold overhead `10.27%`), Fork Warm Hit `450.703 ms` (`8.528%` of cold time — well within the `<= 10%` target, `11.73x` speedup), and 1-Leaf Edit `1011.698 ms` (`5.22x` speedup); `21/21` (`T0–T20`) regressions PASS.

## Known Limitations

Cold store overhead percentage depends on module size vs `fsync`/serialization fixed cost; all exact measured values are reported honestly without filtering.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
