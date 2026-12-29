# Evidence Record — `QOR-08`

- **Task ID:** `QOR-08`
- **Milestone / Workstream:** `M5` / `QOR`
- **Requirement:** Implement feasibility-first Pareto selection across scenarios, area, electrical limits and setup/hold; keep original candidate and deterministic tie-breaking rather than an opaque unchecked weighted score.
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

- `phoenix_wir_qor.cc` SHA-256: `2655596295152ccc8a24dae42277708fa40cec5ae312d3a2d5af6dade688d97b`
- DSP RTL SHA-256: `e118069e9f41461258fe1bf4003c2992b1d1891fcb07c14a99d5acc010c981ca`
- Master M5–M8 metrics bundle (`docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json`): `deb5063f0efbb79fa4a8e6d7c93681b27d00ae84000b123ef68409ee0d6a3219`

## Measured Metrics & Outcomes

Executed `phoenix_qor_select -top m5_dsp_mac -liberty mock28_tt.lib -enable_icg_pilot -selftest`: `schema=phoenix.qor.decision_log.v1`, `passed=True`. Verified adder/CSA/Booth/arrival-aware tree/mux/share-dup/ICG-pilot portfolios with feasibility-first multi-scenario Pareto selection preserving original candidate.

## Known Limitations

No universal commercial PPA gain is claimed; selection operates strictly within the matched mock28/mock7 evaluation envelope.

## Verification Receipt

- **Automated Harness:** `tools/run_m5_m6_m7_m8_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`28/28` `T0–T27` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS, `240/240` core, `0/48` research).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, live OpenROAD/OpenSTA/LibreLane physical ECO + rollback checks, and clean `/tmp` cold reproduction.
