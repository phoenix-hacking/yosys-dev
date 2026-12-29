# Evidence Record — `CAS-02`

- **Task ID:** `CAS-02`
- **Milestone / Workstream:** `M1` / `CAS`
- **Requirement:** Specify canonical length-delimited encoding, field tags, byte order, list ordering and domain/schema separation; test ambiguous concatenations and all semantically significant single-field mutations.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

## Exact Commands Run

```bash
./build/yosys -q -p 'phoenix_cas_audit -selftest'
bash tests/phoenix/run_phoenix_tests.sh  # [T20.1]
```

## Input / Output Digests

- `passes/phoenix/phoenix_analysis_mgr.h` SHA-256: `3aa56198b3ecebaa6fbd326383ffedac0c2ee18c72dffb30e95100cd4afbcb11`
- `passes/phoenix/phoenix_map_cache.cc` SHA-256: `4b3e7c6fb7c80007091e35f8b9725c9c002ff360c3c376912684fd4a78bac1ec`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`CanonicalKeyEncoder` frames `PHXCAS1\0` magic, 64-bit big-endian domain/schema strings (`phoenix.cas.key.v1` / `phoenix.cas.manifest.v1`), typed scalar/u64/list markers (`0x01`/`0x02`/`0x03`), 16-bit BE field tags, and 64-bit BE lengths; selftest proved freedom from `('ab','c')` vs `('a','bc')` and `['A,B']` vs `['A','B']` collisions.

## Known Limitations

Lists such as `dont_use` are canonicalized by lexicographic sorting prior to encoding; ordered Liberty lists preserve explicit search order.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
