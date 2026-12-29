# Evidence Record — `BAS-12`

- **Task ID:** `BAS-12`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Run repeated clean trials, publish noise/variance and per-stage profiles, and identify the top three measured bottlenecks; lock aggregation and acceptance rules before optimizing those cases.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: bas12 N=5 clean trials & stage profile
```

## Input / Output Digests

- Input `val_soc_A.v` (`val_soc_4blk`) synthesized against `mock28_stdcell_svt` (`4a5e818008eb7fa14aa006eb7c44b7b700bdc8415113655e81e04455da4389bc`)
- Summary metrics SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`N = 5` clean `mock28` synthesis trials: Stock Clean mean `2775.228 ms` (stdev `133.891 ms`, CV `4.82%`); Fork Clean mean `1498.669 ms` (CV `15.13%`). Top-3 stage bottlenecks: `[('abc_techmap', 877.954), ('coarse_opt_techmap', 641.998), ('dfflibmap', 371.807)]` (`abc_techmap` #1!).

## Known Limitations

Per-stage breakdown uses RTLIL boundary checkpoints on trial 0 alongside undisturbed end-to-end wall-time trials across all 5 repetitions.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
