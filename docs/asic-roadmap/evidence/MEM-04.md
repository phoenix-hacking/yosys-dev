# Evidence Record — `MEM-04`

- **Task ID:** `MEM-04`
- **Milestone / Workstream:** `M3` / `MEM`
- **Requirement:** Create semantic fingerprints for read/write ports, collision/read-during-write behavior, masks, latency and initialization; same dimensions with different semantics must not share implementations.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
bash tests/phoenix/run_phoenix_tests.sh  # [T21-T23]
python3 -B tools/run_m2_m3_m4_acceptance.py
```

## Input / Output Digests

- `phoenix_cap_mem.cc` SHA-256: `fa1e467085e929c5eecc5cf4a13a30a93fe0e4ae871be1ea07c4c8e7e5afc31c`
- Summary SHA-256: `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`
- Master M2/M3/M4 metrics bundle (`docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json`): `7161857dc031e1a5df1bc25927f63b45a8c8654d9a5f84b8373285aa65373ed6`

## Measured Metrics & Outcomes

Computed `phoenix.mem.semantic_fp.v1` SHA-256 fingerprints over width, depth, sync/async read ports, write ports, byte-mask granularity, read-during-write collision behavior, and init contents: verified 4/4 distinct digests on identical `16x8` dimensions (`{'sync_old_data': 'ff40f0cdca44d484689ff00db206a42d851daa9785be957f04700e14689bd24d', 'sync_new_data': 'c762cf29518b1c899eac492dbcbf81d7a52597b616efbcb0f0c643fb08c32bc4', 'async_comb_rd': '21d5d680377afde06da3395fef1f0bb79182b12f13c981576ecfd39d4dfaaaa5', 'sync_with_init': '247af92060ec36b9802833ee29cf0d41cc8a5439f70e5732d2bad230e93b86b1'}`).

## Known Limitations

Custom multi-cycle pipelined macro wrappers require explicit wrapper hashing (`-wrap_verilog`).

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
