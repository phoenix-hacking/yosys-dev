# Evidence Record — `BAS-09`

- **Task ID:** `BAS-09`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Implement an isolated job runner with stdout/stderr, exit status, wall/CPU time, timeout and cancellation; ensure it terminates child ABC/solver processes and preserves failure artifacts.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `33209acd3cb571375e78224ef52a86e155b3185372ca9095bdf44bbbff26d4dd`

## Exact Commands Run

```bash
python3 -B tools/run_m0_m1_acceptance.py  # phase: bas09_timeout_killpg
```

## Input / Output Digests

- Harness `tools/run_m0_m1_acceptance.py` SHA-256: `a217059d77b81fe706db3e25a40bb03cc0b03322bad759938cc73c1479786035`
- Metrics summary SHA-256: `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

`IsolatedJobRunner` (`start_new_session=True` + `os.wait4` + `os.killpg(SIGKILL)`) timed out a 30s parent+child job at `250 ms`, terminated child process tree (`child_alive == False`, `timeout_killpg_verified == True`), and preserved `stdout.log`, `stderr.log`, and `job_meta.json`.

## Known Limitations

Uses POSIX process groups (`setsid`/`killpg`) on Linux; detached daemons that call `setsid()` again would require cgroup v2 freeze/kill.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
