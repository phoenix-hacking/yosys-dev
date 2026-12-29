# Evidence Record — `BAS-03`

- **Task ID:** `BAS-03`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Audit source entry points from the report at the pinned revision; record actual classes/functions and active upstream overlap, distinguishing confirmed facilities from proposed files and inherited research claims.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: bas03 source anchor audit
```

## Input / Output Digests

- `kernel/rtlil.h:112` (`struct Monitor`) SHA-256: `412053706729df97bb60c579c8b39cea0e47e6c84e0e2dde21d938e07412ef67`
- `kernel/register.h:52` (`struct Pass`) SHA-256: `f8e7ae659d6f5391ba54d82cc1d2d1dfaea3004f80e53c1da4cf1b50812f3e64`
- `passes/techmap/abc.cc:1715` (`AbcPass`) SHA-256: `8e9049fb7ba7316930e223d01687029a8b37b00d64909dabf7ca8d90dfdd075a`
- `passes/techmap/abc_new.cc:127` (`abc9.script`) SHA-256: `175fb30e11894221f21ccc77e72143db0bc72d791e6a02cacf2a8d64c467a5c1`
- `techlibs/common/synth.cc:28` (`SynthPass`) SHA-256: `a3d240112254d329fb0dd11149d5bf46666b5cff5196811202cfd147f97965f1`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Audited `8/8` source anchors distinguishing upstream facilities (`RTLIL::Monitor`, `AbcPass`, `AbcNewPass` persistent `abc9.script` scratchpad, `yosys_frontend(slang)`) from Phoenix C++20 passes (`passes/phoenix/*.cc`) and deferred M2–M8 proposals.

## Known Limitations

Proposed `kernel/content_digest.*` and `kernel/physical_context.*` remain implemented inside `passes/phoenix/` rather than modifying upstream `kernel/` headers in M0/M1.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
