# Evidence Record — `CAS-01`

- **Task ID:** `CAS-01`
- **Milestone / Workstream:** `M1` / `CAS`
- **Requirement:** Select a maintained strong digest implementation and document dependency/licensing/build policy; add known-answer, empty-input, streaming and large-input tests without replacing Yosys's in-memory hash tables.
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

- `passes/phoenix/phoenix_analysis_mgr.cc` SHA-256: `25cea3a8ae45747d90d451f254d6336b566786af1780c7137897eaf437949e30`
- NIST empty SHA-256 KAT: `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`
- NIST 1,000,000 `'a'` streaming SHA-256 KAT: `cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Self-contained ISC-compatible FIPS 180-4 `Sha256` passed all 4 NIST KAT vectors (empty, `'abc'`, 448-bit two-block, and 1 MB streaming vs single-buffer parity) while leaving Yosys's in-memory `IdString`/`dict` hash tables untouched.

## Known Limitations

Uses software FIPS 180-4 C++20 implementation without architecture-specific SHA-NI intrinsics (hashing 8 modules takes `< 1.5 ms`).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
