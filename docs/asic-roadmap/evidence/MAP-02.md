# Evidence Record — `MAP-02`

- **Task ID:** `MAP-02`
- **Milestone / Workstream:** `M1` / `MAP`
- **Requirement:** Audit repeated pass invocations, option state, module script overrides and scratchpad defaults; add a two-invocation isolation regression, including `abc_new`'s persistent option member behavior.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: map10_abc_new two-invocation isolation
```

## Input / Output Digests

- `passes/techmap/abc_new.cc` SHA-256: `175fb30e11894221f21ccc77e72143db0bc72d791e6a02cacf2a8d64c467a5c1`
- `passes/phoenix/phoenix_map_cache.cc` SHA-256: `4b3e7c6fb7c80007091e35f8b9725c9c002ff360c3c376912684fd4a78bac1ec`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Audited `AbcNewPass::execute` (`abc_new.cc:102-128`, mutating `d->scratchpad['abc9.script']` across calls); isolated every mapper invocation inside a fresh `RTLIL::Design scratch` with explicit scratchpad clearing and per-module `\phoenix_abc_script` attribute hashing, verified across two consecutive `abc_new` runs (`{'cold_ms': 3467.51, 'warm_ms': 32.758, 'warm_mapper_executions': 0, 'formal_proof': 'PASS_PROVED'}`).

## Known Limitations

Global `RTLIL::constpad` mutations by user Tcl scripts outside `Design::scratchpad` are assumed constant within a run.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
