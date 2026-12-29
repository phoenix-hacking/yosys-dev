# Evidence Record — `MAP-03`

- **Task ID:** `MAP-03`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Build an effective job descriptor covering network, boxes, correspondence, libraries, sequential-map dependencies, constraints, exclusions, script, executable/plugins and relevant options; explain every key field.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T20] & tools/run_m0_m1_acceptance.py
```

## Input / Output Digests

- `passes/phoenix/phoenix_map_cache.cc` SHA-256: `4b3e7c6fb7c80007091e35f8b9725c9c002ff360c3c376912684fd4a78bac1ec`
- Toolchain lock SHA-256: `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`build_effective_job_descriptor` encodes 12 documented fields: `stage_abi`, `yosys_version`, `producer_exe_sha256`, `mapper_backend`, `mapper_exe_sha256`, `module_name`, `network_sha256` (including sequential `\init`), `boxes_sha256`, `correspondence_sha256`, `liberty_sha256_list`, `script_sha256`, and `constraints_sha256` (`-D`, `-load_ff`, `-driver`, `-constr`, `-sdc`, `-dont_use`).

## Known Limitations

Sequential `dfflibmap` + `abc` are cached together as one isolated module-mapping unit in M1 (`DAG` splits coarse/mapped stages in M2).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
