# Evidence Record — `CAP-09`

- **Task ID:** `CAP-09`
- **Milestone / Workstream:** `M3` / `CAP`
- **Requirement:** Make worker outputs immutable proposals with revision preconditions and deterministic commit order; reject stale/conflicting outputs and test multiple completion orders.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `098fdcaf71a9f3346734ec97060671b775d1dfa3` (tree `0174949aa50f72e03509efe430aecfdf106a9973`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `4c99d2b985faabe78f6488a28aeae642fb73610b69fde48e290fadfa697b53b3`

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

`commit_proposals_deterministically` sorts immutable `WorkerProposal` records by canonical unit name, checks `expected_base_revision` (`proposals_committed=8`, `stale_proposals_rejected=1`), and produced identical state SHA-256 `c8e5107a9f72854f09ca0ddbdd0343b500d0e5aef6224316dbb9a3d7e9962d95` across forward, reverse, and RNG-shuffled completion orders.

## Known Limitations

Conflicting proposals targeting the same unit in one wave commit the first valid revision and reject duplicates.

## Verification Receipt

- **Automated Harness:** `tools/run_m2_m3_m4_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`24/24` `T0–T23` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and real LibreLane `3.1.1` + OpenROAD + OpenSTA + KLayout physical PnR runs.
