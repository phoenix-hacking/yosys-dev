# Evidence Record — `BAS-02`

- **Task ID:** `BAS-02`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Create a versioned toolchain-lock schema covering compiler, flags, frontend/plugins, ABC, formal tools, OpenLane/OpenROAD/OpenSTA, PDK and library/model digests; reject missing required identities.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py
python3 -B tools/audit_asic_progress.py --selftest-negative
```

## Input / Output Digests

- `docs/asic-roadmap/locks/toolchain_lock_v1.json` SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- `docs/asic-roadmap/locks/toolchain_lock_schema_v1.json` SHA-256: `cbc42dc4b619b23f121aec1740eb9599a5251743f984070729ef1ae8ef630d89`
- OpenROAD binary SHA-256: `f0085265dd4481ae13852335ee94afa18e7c43274a84b6a6719685a85a85bb8e`
- OpenSTA binary SHA-256: `332c81fb3bf6e7126ed5016a88d01002cfa0067625d63299360c981c025f4075`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Versioned `phoenix.asic.toolchain_lock.v1` validated across all 8 required sections; negative tests injecting `'latest'` or omitting `pdk_and_libraries` rejected with non-zero error count.

## Known Limitations

Commercial reference tools (Design Compiler / Genus) are intentionally excluded from required baseline lock fields per Section 1.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
