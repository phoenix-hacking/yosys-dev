# Evidence Record — `ECO-06`

- **Task ID:** `ECO-06`
- **Milestone / Workstream:** `M7` / `ECO`
- **Requirement:** Invalidate changed-net routing/parasitics and update loads/timing through supported APIs; do not retain old RC after topology changes or assume an incremental router applies arbitrary netlist patches itself.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `bb948db7489ab681908a2022d8ad23f514d2e8a5` (tree `881be3f9f073d1e829bdd81ee6fcb8a4d255cfab`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh
python3 -B tools/run_m5_m6_m7_m8_acceptance.py
python3 -B tools/audit_asic_progress.py --selftest-negative
```

## Input / Output Digests

- `phoenix_eco_ppa_rel.cc` SHA-256: `07db9c05ccedd1c01c8cab0c8003cbf37cbbd753ad96f854a343c61178834067`
- Plugin SHA-256: `8d5e902841aeb1bf2b8bdf3ce70408247b4b6a8e7ed138083f8a475003124313` / Base ODB: `fea0bd3f1ea9ee31a1bcb8ddb36d9db4048060b9835eccd2dae64a376053265d`
- Master M5–M8 metrics bundle (`docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json`): `deb5063f0efbb79fa4a8e6d7c93681b27d00ae84000b123ef68409ee0d6a3219`

## Measured Metrics & Outcomes

Executed 4-lane `mock28` `eco_alu_top` (`S0=924.65 ms`, `S1=1134.19 ms`, `S2=990.32 ms`, `S3=38453.758 ms`): swapped `_104_` (`NAND2X1_9TSVT->NAND2X2_9TSVT`), `invalidated_rc_nets=3`, `unaffected_preserved=308`, `displaced=75`, `TrDRC=0`, `formal_proof=PASS_PROVED`, `4/4` fault rollbacks (`mid_edit`/`legalize`/`timing`/`route`) intact, and unsupported seq/port edit returned `FALLBACK_FULL_REBUILD`.

## Known Limitations

Supported `M7` ECO envelope is strictly bounded pre-CTS combinational standard-cell edits; post-CTS/sequential/macro/port/clock edits fall back to full rebuild.

## Verification Receipt

- **Automated Harness:** `tools/run_m5_m6_m7_m8_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`28/28` `T0–T27` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS, `240/240` core, `0/48` research).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, live OpenROAD/OpenSTA/LibreLane physical ECO + rollback checks, and clean `/tmp` cold reproduction.
