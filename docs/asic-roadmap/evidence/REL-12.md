# Evidence Record — `REL-12`

- **Task ID:** `REL-12`
- **Milestone / Workstream:** `M8` / `REL`
- **Requirement:** Publish a capability-specific release acceptance record, unresolved blockers and next tranche; do not declare complete commercial replacement or production signoff beyond the demonstrated envelope.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `bb948db7489ab681908a2022d8ad23f514d2e8a5` (tree `881be3f9f073d1e829bdd81ee6fcb8a4d255cfab`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh
python3 -B tools/run_m5_m6_m7_m8_acceptance.py
python3 -B tools/audit_asic_progress.py --selftest-negative
```

## Input / Output Digests

- `phoenix_eco_ppa_rel.cc` SHA-256: `07db9c05ccedd1c01c8cab0c8003cbf37cbbd753ad96f854a343c61178834067`
- Cold repro netlist SHA-256: `dc6243634bc0ffe9737f1cb54a5a175ebdbb8ab8be36e0a45210a10e44d9f83a`
- Master M5–M8 metrics bundle (`docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json`): `deb5063f0efbb79fa4a8e6d7c93681b27d00ae84000b123ef68409ee0d6a3219`

## Measured Metrics & Outcomes

Executed `phoenix_rel_gate -selftest` (`passed=True`, `schema_binary_compat_reject_ok=True`), clean `/tmp` cold byte-exact reproduction (`cold_repro_byte_exact=True`), published `UPSTREAM_PATCH_SERIES.md`, `OPERATOR_RUNBOOK.md`, and `RELEASE_ACCEPTANCE_V1.md`.

## Known Limitations

Stretch R&D tracks `R01..R08` (`0/48`) remain separate and unpromoted.

## Verification Receipt

- **Automated Harness:** `tools/run_m5_m6_m7_m8_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`28/28` `T0–T27` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS, `240/240` core, `0/48` research).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, live OpenROAD/OpenSTA/LibreLane physical ECO + rollback checks, and clean `/tmp` cold reproduction.
