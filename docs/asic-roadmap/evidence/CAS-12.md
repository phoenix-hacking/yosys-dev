# Evidence Record — `CAS-12`

- **Task ID:** `CAS-12`
- **Milestone / Workstream:** `M1` / `CAS`
- **Requirement:** Run full unit/fault/concurrency/roundtrip suites and publish a cold-overhead study; do not accept the infrastructure based solely on successful no-op cache hits.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: m1_cas_map_study (N=5 cold/warm/edit)
```

## Input / Output Digests

- `docs/asic-roadmap/evidence/m0_m1_metrics_summary.json` SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Toolchain lock SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Full unit/fault/concurrency/roundtrip suite (`T20` + `VAL-11`) passed alongside `N = 5` `mock28` 8-module cold-overhead study: Fork Disabled mean `4792.58 ms` vs Fork Cold Store mean `5284.928 ms` (cold overhead `10.27%`) vs Warm Hit `450.703 ms` (`11.73x`).

## Known Limitations

On small fast-mapping modules, fixed file `fsync` + `write_rtlil` serialization cost can exceed 5% relative cold overhead if each module maps in `< 40 ms`.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
