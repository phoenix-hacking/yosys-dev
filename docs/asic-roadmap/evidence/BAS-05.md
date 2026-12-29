# Evidence Record — `BAS-05`

- **Task ID:** `BAS-05`
- **Milestone / Workstream:** `M0` / `BAS`
- **Requirement:** Build stock and fork in isolated worktrees/directories with matching flags and dependencies; prove the runner selects different requested binaries rather than finding the same executable twice.
- **Status:** `ACCEPTED`
- **Commit / Tree Anchor:** Fork base `c47c00f8a95d1aa6b46964c88c7bbdff6160d6a7` (tree `05733eac3e26cceb86b2d9882ae6ec135c106334`) vs Pinned Stock Baseline `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`)
- **Toolchain Lock Reference:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](../locks/toolchain_lock_v1.json)
- **Toolchain Lock Digest:** `c9305b62b6e8ea4965775561009826cd57b22f135a6285c618b4d3d51a02495e`

## Exact Commands Run

```bash
cmake -S /tmp/yosys_stock_435977e97 -B /tmp/yosys_stock_435977e97/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DYOSYS_WITHOUT_SLANG=OFF -DYOSYS_WITHOUT_ABC=OFF
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DYOSYS_WITHOUT_SLANG=OFF -DYOSYS_WITHOUT_ABC=OFF -UYOSYS_ABC_EXECUTABLE
sha256sum /tmp/yosys_stock_435977e97/build/yosys build/yosys
```

## Input / Output Digests

- Stock `/tmp/yosys_stock_435977e97/build/yosys` SHA-256: `c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff` (`Yosys 0.68+195 (git sha1 435977e97, Release, GNU /usr/bin/c++ 13.3.0) [/home/antigravity/phoenix-hacking/yosys-dev at HEAD]`)
- Fork `build/yosys` SHA-256: `4d6382eeb8eddfab1bafcc98fa5bf91fead9a8f4e5178c9d919dfd22cd6408be` (`Yosys 0.72+ (git sha1 c47c00f8a-dirty, Release, GNU /usr/bin/c++ 13.3.0) [github.com/phoenix-hacking/yosys-dev at main]`)
- Stock `yosys-abc` SHA-256: `e8a0831d81e7801474bb202032ca6587f8c433b49b59d1f086ec3113a794b7d9`
- Fork `yosys-abc` SHA-256: `fecd8bfdd815a10c39eaf24105ef7df23684602d96e3da10e5ed830408712e5c`
- Master M0/M1 metrics bundle (`docs/asic-roadmap/evidence/m0_m1_metrics_summary.json`): `11ffa0a641a76a99b3bb09c620c1c5eb94dce055b5b9a0c87b47d89d1ed45998`

## Measured Metrics & Outcomes

Stock and Fork built in isolated directories with matching Release C++20 + Slang + vendored ABC flags (`0` warnings in `passes/phoenix/`); runner verified distinct executable paths, distinct `-V` banners, and distinct SHA-256 digests.

## Known Limitations

Stock build resides in `/tmp/yosys_stock_435977e97` outside the git repository so zero binaries or dirty worktrees enter git.

## Verification Receipt

- **Automated Harness:** `tools/run_m0_m1_acceptance.py` (`0` errors) & `tests/phoenix/run_phoenix_tests.sh` (`21/21` `T0–T20` PASS).
- **Consistency Audit:** `python3 -B tools/audit_asic_progress.py` (`REL-09` cross-check PASS).
- **Acceptance Reviewer Note:** Verified end-to-end on pinned Ubuntu 24.04 x86_64 environment with real binary/artifact SHA-256 digests, non-vacuous formal SAT/inductive equivalence proofs, and zero modifications to `pre-pdk` or `pdks`.
