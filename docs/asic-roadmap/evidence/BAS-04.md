# Evidence Record — `BAS-04`

- **Task ID:** `BAS-04`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Declare the first supported ASIC envelope: top/configuration, one library, flop/reset semantics, macro policy, allowed synthesis recipe and explicit unsupported constructs; publish the matching test matrix.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # writes & validates supported_envelope_m0_m1.json
```

## Input / Output Digests

- `docs/asic-roadmap/locks/supported_envelope_m0_m1.json` SHA-256: `9c1c7706b806b496c6ffb0f7901794cebf944b361ff35b80fd0f2f45965e1aa9`
- `mock28` TT Liberty plain SHA-256: `4a5e818008eb7fa14aa006eb7c44b7b700bdc8415113655e81e04455da4389bc`
- `tiny_asic_m0.lib` SHA-256: `f74b0a21cdef990da42b4816acc137f351c1de5857d20f35b1ce77588b7b58ed`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Published explicit M0/M1 ASIC support envelope covering Verilog-2005 + IEEE 1800-2023 `read_slang`, `mock28_stdcell_svt` + `tiny_asic_m0`, positive-edge async/sync reset DFFs, recipes, and 4 explicitly unsupported construct classes.

## Known Limitations

Large hard-macro SRAM inference/blackboxing policy is scoped to Milestone M3 (`MEM-01..12`).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
