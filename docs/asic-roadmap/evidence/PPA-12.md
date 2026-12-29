# Evidence Record — `PPA-12`

- **Task ID:** `PPA-12`
- **Milestone / Workstream:** `M8` / `PPA`
- **Requirement:** Publish a release-quality evidence bundle with tool/input locks, scripts, outputs or permitted digests, negative outliers and limitations; make the report independently rerunnable on authorized inputs.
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
- Held-out RTL SHA-256: `fe7af325c989995145ce2d0b6c75e85f114729381faf6214816edea0ee2fdb2b` / `mock7` Lib: `b6d427e55e42c8d4792d923788944ba89d5be69f60337b74c1c3720e8a9531a2`
- Master M5–M8 metrics bundle (`docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json`): `deb5063f0efbb79fa4a8e6d7c93681b27d00ae84000b123ef68409ee0d6a3219`

## Measured Metrics & Outcomes

Executed `phoenix_ppa_eval -selftest` (`passed=True`), 2-library (`mock28_svt` + `mock7_rvt`) matched Pareto sweep (`-D 1500/2500/4000 ps`, `6` design points), and 6-way ablation table recorded in `m5_m6_m7_m8_metrics_summary.json`.

## Known Limitations

Power figures are labeled as activity-declared proxies; commercial parity is NOT claimed without matched commercial runs.

## Verification Receipt

- **Automated Harness:** `tools/run_m5_m6_m7_m8_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`28/28` `T0–T27` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS, `240/240` core, `0/48` research).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, live OpenROAD/OpenSTA/LibreLane physical ECO + rollback checks, and clean `/tmp` cold reproduction.
