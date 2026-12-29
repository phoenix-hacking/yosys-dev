# Evidence Record — `OPT-05`

- **Task ID:** `OPT-05`
- **Milestone / Workstream:** `M2` / `OPT`
- **Requirement:** Annotate `opt_clean` and selected `opt_expr` behavior first, with liveness/connectivity/function tests; keep unsupported attributes and unusual cells on a conservative path.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- `phoenix_rev_opt.cc` SHA-256: `329c9441b936f5901239462432771d8abe3d358e118857e4f46f0620a41ab220`
- Dirty-opt mapped SHA-256: `f5b0b2bb9008ffc2fa0d03e1687fb418b468c10dd6984b790838eb9423f6b5f0`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Annotated and shadow-verified `opt_clean` (`CD_NAMES | CD_CONNECTIVITY`, preserving `Hierarchy` & `Sequential` semantics) and `opt_expr` (`CD_CONNECTIVITY | CD_FUNC_PARAMS`, preserving `Hierarchy` & `Interfaces`), keeping `keep`-attributed wires/cells protected.

## Known Limitations

`opt_clean -purge` can rename/remove public internal wires, which is covered by `CD_NAMES`.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
