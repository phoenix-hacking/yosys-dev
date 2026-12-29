# Evidence Record — `VAL-02`

- **Task ID:** `VAL-02`
- **Milestone / Workstream:** `M0` / `VAL`
- **Requirement:** Add mixed control, FIR/MAC, SIMD-lane and FIFO/interconnect microdesigns with observable outputs; confirm they retain the intended logic after synthesis and do not vanish through constants.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: val02 4 observable microdesigns
```

## Input / Output Digests

- B Stock netlist SHA-256: `3ca0805f086cc38420ff8f6ff36c96f9a3adcfb85962b41bdd06ffb3165facd1`
- B Fork Clean netlist SHA-256: `6e792e489c5b3cf9af9a206daabc0932d1296cccd70a4ac43a827cef563e5d85`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Synthesized `ctrl_fsm`, `fir_mac4`, `simd_lane4`, and `sync_fifo4` integrated in `val_soc_4blk`: retained `736` mapped standard cells (`657.09 um^2` on `mock28`), non-constant primary outputs, and counterexample rejection against stale A RTL (`FAIL_COUNTEREXAMPLE`).

## Known Limitations

Microdesigns target fast deterministic SAT/inductive equivalence closure (`< 2s` per proof); larger multi-thousand-cell datapaths are covered in `T18` (`b1_datapath`, 5,452 cells).

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
