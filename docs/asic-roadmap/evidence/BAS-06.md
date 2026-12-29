# Evidence Record — `BAS-06`

- **Task ID:** `BAS-06`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Record executable/build fingerprints, feature availability, frontend help and mapper identity; add a deliberate wrong-binary test that must stop before benchmarking.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
/tmp/yosys_stock_435977e97/build/yosys -V
./build/yosys -V
./build/yosys -q -p 'help read_slang; help abc; help phoenix_hier_synth'
```

## Input / Output Digests

- Stock binary SHA-256: `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`
- Fork binary SHA-256: `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be`
- Metrics summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Recorded executable/ABC/frontend (`read_slang`) fingerprints; deliberate wrong-binary test (passing stock executable with fork expected SHA-256) deterministically raised `BAS-06 wrong-binary guard` before execution.

## Known Limitations

Dynamic plugin `.so` loading after startup is tracked by pass registration checks rather than `dlopen` hooks in M0.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
