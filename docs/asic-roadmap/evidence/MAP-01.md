# Evidence Record — `MAP-01`

- **Task ID:** `MAP-01`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Measure the actual OpenLane mapper route and audit `abc`/`abc_new` job boundaries; choose the first supported production path explicitly while retaining the other as a comparison lane.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # audits librelane pyosys.py + BAS-12 stage profile
```

## Input / Output Digests

- `passes/techmap/abc.cc` SHA-256: `8e9049fb7ba7316930e223d01687029a8b37b00d64909dabf7ca8d90dfdd075a`
- `passes/techmap/abc_new.cc` SHA-256: `175fb30e11894221f21ccc77e72143db0bc72d791e6a02cacf2a8d64c467a5c1`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Audited LibreLane 3.1.1 (`SYNTH_ABC_NEW` default `False` -> standard `abc` pass) and measured `abc` as `877.954 ms` (#1 stage bottleneck); selected standard `abc` as primary M1 production mapper while retaining `cut_map` and `abc_new` as comparison lanes.

## Known Limitations

`abc` operates per selected module on combinational gates after `dfflibmap` (`-keepff` not enabled by default in M1).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
