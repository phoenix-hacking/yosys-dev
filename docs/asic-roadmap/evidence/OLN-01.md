# Evidence Record — `OLN-01`

- **Task ID:** `OLN-01`
- **Milestone / Workstream:** `M0` / `OLN`
- **Requirement:** Select and pin the OpenLane generation/commit and inspect its actual synthesis entry points, packaging and supported PDK; record OpenROAD/embedded OpenSTA and model versions before creating an adapter.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
librelane --version && openroad -version && sta -version && klayout -v
```

## Input / Output Digests

- Toolchain lock SHA-256: `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`
- OpenROAD (`v2.0-17598-ga008522d8`) SHA-256: `f0085265dd4481ae13852335ee94afa18e7c43274a84b6a6719685a85a85bb8e`
- OpenSTA (`2.6.0`) SHA-256: `332c81fb3bf6e7126ed5016a88d01002cfa0067625d63299360c981c025f4075`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Selected and pinned LibreLane `v3.1.1` (OpenLane-2 successor), OpenROAD `v2.0-17598-ga008522d8`, OpenSTA `2.6.0`, KLayout Python `0.30.14` / CLI `KLayout 0.28.16`, and `mock28` (`mock28_stdcell_svt`).

## Known Limitations

Native host packaging is pinned by exact binary SHA-256 digests in `toolchain_lock_v1.json` rather than Nix/Docker container image digests inside this VM.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
