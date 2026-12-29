# Evidence Record — `VAL-08`

- **Task ID:** `VAL-08`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Seed wrong constants, swapped pins, off-by-one widths, wrong reset polarity and missing logic into candidate netlists; demonstrate that the oracle rejects each fault for the expected reason.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T9b] & tools/run_m0_m1_acceptance.py val08
```

## Input / Output Digests

- `passes/phoenix/phoenix_cas_oracle.cc` SHA-256: `cf41b751ec2bffbd0929baa0721dc54278ad96eb2d03e05c662d229def048fc4`
- Summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Seeded all 5 fault classes (`const_flip`, `pin_swap`, `width_trunc`, `rst_invert`, `drop_term`) via `phoenix_mutate_fault` into `val_soc_4blk`: `5/5` rejected with `FAIL_COUNTEREXAMPLE`.

## Known Limitations

Fault seeding targets deterministic single-fault structural mutations per netlist candidate.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
