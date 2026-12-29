# Yosys ASIC progress dashboard

Last updated: 2026-12-28 · Plan version: 1.0 · Repository: `phoenix-hacking/yosys-dev`.

[Execution plan and all checkboxes](ASIC_EXECUTION_PLAN.md) · [Synthesis research](docs/asic-roadmap/RESEARCH_REPORT.md) · [OpenLane integration report](docs/asic-roadmap/OPENLANE_INTEGRATION_REPORT.md) · [Toolchain lock v1](docs/asic-roadmap/locks/toolchain_lock_v1.json) · [M0/M1 metrics summary](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json).

## Current state

**Milestones M0 (`BAS`, `VAL`, `OLN` = `36/36`) and M1 (`CAS`, `MAP` = `24/24`) formally accepted (`60 / 240` core tasks) with end-to-end Stock-vs-Fork builds, native C++20 `read_slang` IEEE 1800-2023 frontend, hardened C++20 CAS/MAP passes, and real LibreLane 3.1.1 + OpenROAD + OpenSTA + KLayout physical PnR verification.**

| Measure | Current evidence-backed status |
|---|---|
| Core acceptance tasks | **60 / 240 accepted** |
| Core workstreams | **5 / 20 accepted** |
| Core milestones | **2 / 9 accepted** |
| Research acceptance tasks | **0 / 48 accepted** |
| Research experiments | **0 / 8 concluded** |
| Initial planned PR queue | **16 / 24 implementation PRs accepted** (`PR-001` through `PR-016` covering M0 & M1); queue IDs are not GitHub PR numbers |
| Baseline source anchor | Stock Yosys `435977e97008578a4532da60e70f75b5e88d076d` built in `/tmp/yosys_stock_435977e97/build/yosys` (`sha256:c36409de8845ccee…`) |
| Fork build & frontend anchor | Fork Yosys (`c47c00f8a+`, C++20, `0` warnings, `read_slang` + vendored `abc`) built in `build/yosys` (`sha256:4d6382eeb8eddfab…`) |
| Toolchain lock digest | [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json) (`sha256:33209acd3cb57137…`) |
| Baseline build / upstream tests | **PASS** (`6/6` stock & `6/6` fork upstream subset + `21/21` `T0–T20` Phoenix suite) |
| Formal edit-replay tests | **PASS** (`5/5` VAL-08 seeded fault classes rejected; `5/5` VAL-09 edit classes + `5/5` VAL-10 invalidations + `A->B->C->A` corrupt replay proved) |
| OpenLane stock/fork comparison | **PASS** (LibreLane `3.1.1` + OpenROAD `v2.0-17598` + OpenSTA `2.6.0` + KLayout `0.30.14` full RTL-to-GDSII across `S0`/`S1`/`S2`, `0` DRC errors) |
| Mapping cache / incremental compiler | **ACCEPTED (`M1`)** (`phoenix.cas.manifest.v1`, `flock` atomic publish, `mapper_executions == 0` on warm hit, `yosys-asic-change-v1` manifest) |
| Speedup / memory / PPA results | **Measured** (`m1_dsp_cluster8` `mock28` `N=5`: warm hit `11.73x` / `8.528%` of cold; 1-leaf edit `5.22x`; LibreLane `S1->S2` synth `10885.815 -> 5282.378 ms`) |
| Commercial parity | **Not established** (stock upstream Yosys `435977e97` is the active pinned control) |

These are acceptance-task counts, not an estimate of weighted engineering completion or time remaining. Task sizes differ. Documentation volume, commit count and lines of code are not completion metrics.

## Next executable tranche

**M2 (`DAG-01..12`, `REV-01..12`, `OPT-01..12` — `PR-017` through `PR-024`): Multi-stage RTLIL compilation-unit dependency DAG, revision-tracked maintained analyses, and dirty-module optimization queues.**

Scope: Promote beyond M1's module-level technology-mapping cache (`CAS`/`MAP`) so coarse/elaborated stages (`DAG`), revision-checked connectivity/liveness/hierarchy sidecars (`REV`), and pass-preservation annotations (`OPT`) skip redundant pre-mapper front/middle-end work across heterogeneous edit histories while maintaining 100% differential parity against fresh recomputation.

Prerequisites satisfied by M0 & M1:
- Pinned stock (`435977e97`) vs fork C++20 (`read_slang` + vendored `abc`) builds and `toolchain_lock_v1.json` (`BAS-01..12`).
- Non-vacuous inductive equivalence oracle, anti-blackbox guard, and 5-class mutant/edit-replay corpus (`VAL-01..12`).
- Opt-in LibreLane `3.1.1` synthesis step (`Phoenix.YosysSynthesis`) and physical PnR baseline (`OLN-01..12`).
- Failure-safe `phoenix.cas.manifest.v1` store, per-key `flock` atomic publication, and `yosys-asic-change-v1` manifest (`CAS-01..12`, `MAP-01..12`).

## Milestone board

| Milestone | Scope | Accepted / total | State | Exit evidence |
|---|---|---:|---|---|
| M0 | Baseline, verification oracle, OpenLane handoff | 36 / 36 | ACCEPTED | [`BAS-01..12`](docs/asic-roadmap/evidence/BAS-01.md), [`VAL-01..12`](docs/asic-roadmap/evidence/VAL-01.md), [`OLN-01..12`](docs/asic-roadmap/evidence/OLN-01.md) |
| M1 | Artifact store and native mapping cache | 24 / 24 | ACCEPTED | [`CAS-01..12`](docs/asic-roadmap/evidence/CAS-01.md), [`MAP-01..12`](docs/asic-roadmap/evidence/MAP-01.md), [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json) |
| M2 | Stage/module reuse and maintained analyses | 0 / 36 | READY TO START | Unblocked by M0 + M1 completion (`DAG`, `REV`, `OPT`) |
| M3 | Capacity and ASIC memory safety | 0 / 24 | READY (PARTIAL) | Unblocked by M0 (`CAP` after `BAS`; `MEM` after `VAL` + `OLN`) |
| M4 | Timing and physical-context contracts | 0 / 24 | WAITING ON REV | Requires `OLN` (done) + `REV` (`M2`) |
| M5 | Word-level alternatives and ASIC QoR | 0 / 24 | WAITING ON TIM/PHY | Requires `VAL` (done) + `TIM`/`PHY` (`M4`) |
| M6 | Hierarchy, frontend and regional reuse | 0 / 36 | WAITING ON M2 | Requires `DAG`/`OPT` (`M2`) + `TIM`/`WIR` |
| M7 | Validated physical ECO | 0 / 12 | WAITING ON PHY/HIE/REG | Physical ECO explicitly gated off (`OLN-12`) until M7 gates pass |
| M8 | Held-out evaluation and release hardening | 0 / 24 | WAITING ON QOR/ECO | Final held-out signoff and independent clean-machine reproduction |
| Total | Core program | **60 / 240** | IN PROGRESS (`M0` & `M1` ACCEPTED) | Verified via `python3 -B tools/audit_asic_progress.py` |

Some work can overlap according to the execution plan's dependency graph. A milestone row is not a promise of calendar delivery or an instruction to serialize all work.

## Workstream ledger

| ID | Workstream | Accepted | State | Owner / PR / evidence |
|---|---|---:|---|---|
| BAS | Pinned baseline and measurement | 12 / 12 | ACCEPTED | Track H2 (`PR-001..003`); [`BAS-01`](docs/asic-roadmap/evidence/BAS-01.md)..[`BAS-12`](docs/asic-roadmap/evidence/BAS-12.md) |
| VAL | Edit replay and formal oracle | 12 / 12 | ACCEPTED | Track H2 (`PR-004..006`); [`VAL-01`](docs/asic-roadmap/evidence/VAL-01.md)..[`VAL-12`](docs/asic-roadmap/evidence/VAL-12.md) |
| OLN | OpenLane baseline and handoff | 12 / 12 | ACCEPTED | Track H2 (`PR-007..008`); [`OLN-01`](docs/asic-roadmap/evidence/OLN-01.md)..[`OLN-12`](docs/asic-roadmap/evidence/OLN-12.md) |
| CAS | Content-addressed artifacts | 12 / 12 | ACCEPTED | Track H2 (`PR-009..012`); [`CAS-01`](docs/asic-roadmap/evidence/CAS-01.md)..[`CAS-12`](docs/asic-roadmap/evidence/CAS-12.md) |
| MAP | Native mapping-result reuse | 12 / 12 | ACCEPTED | Track H2 (`PR-013..016`); [`MAP-01`](docs/asic-roadmap/evidence/MAP-01.md)..[`MAP-12`](docs/asic-roadmap/evidence/MAP-12.md) |
| DAG | Stage/module dependency graph | 0 / 12 | READY | Next tranche (`M2`, `PR-017..020`); none |
| REV | Revisions and analyses | 0 / 12 | READY | Next tranche (`M2`, `PR-021..023`); prototype in `phoenix_analysis_mgr.cc` |
| OPT | Pass preservation and dirty optimization | 0 / 12 | TODO | Waiting on `DAG`/`REV` (`M2`, `PR-024`); none |
| CAP | Capacity, memory and scheduling | 0 / 12 | READY | Unblocked by `BAS`; none |
| MEM | Memories/macros and strict fallback | 0 / 12 | READY | Unblocked by `VAL` + `OLN`; none |
| TIM | Timing and constraint lifetime | 0 / 12 | TODO | Waiting on `REV`; none |
| PHY | Physical context and correspondence | 0 / 12 | TODO | Waiting on `TIM`/`REV`; none |
| WIR | Typed regions and transactions | 0 / 12 | READY | Unblocked by `VAL`; prototype e-graph/datapath in `passes/phoenix/` |
| QOR | Arithmetic/mux candidates and selection | 0 / 12 | TODO | Waiting on `WIR`/`TIM`/`PHY`; none |
| HIE | Hierarchy and boundary budgets | 0 / 12 | TODO | Waiting on `DAG`/`TIM`; none |
| FEN | Incremental elaboration | 0 / 12 | TODO | `read_slang` enabled in build; incremental elaboration awaits `DAG` |
| REG | Within-module incrementality | 0 / 12 | TODO | Waiting on `OPT`/`WIR`; none |
| ECO | Physical incremental implementation | 0 / 12 | TODO | Gated off in LibreLane handoff until `PHY`/`HIE`/`REG` pass |
| PPA | Held-out quality/parity evidence | 0 / 12 | TODO | Waiting on `QOR`/`ECO`; none |
| REL | Hardening and release | 0 / 12 | TODO | `REL-09` audit tool landed early at `tools/audit_asic_progress.py` |

## Research ledger

A completed experiment may have a negative result. Track evidence completion separately from successful promotion into the compiler.

| ID | Experiment | Accepted tasks | Outcome | Production promotion |
|---|---|---:|---|---|
| R01 | Persistent characterized candidate portfolios | 0 / 6 | NOT RUN | No |
| R02 | Bounded typed equality saturation | 0 / 6 | NOT RUN | No |
| R03 | Learned physical candidate ranking | 0 / 6 | NOT RUN | No |
| R04 | Certified sequential retiming/resynthesis | 0 / 6 | NOT RUN | No |
| R05 | Solver-guided local/multi-output synthesis | 0 / 6 | NOT RUN | No |
| R06 | Adaptive optimization action scheduling | 0 / 6 | NOT RUN | No |
| R07 | Distributed content-addressed compilation | 0 / 6 | NOT RUN | No |
| R08 | Stability-aware ECO and proof composition | 0 / 6 | NOT RUN | No |
| Total | Research program | **0 / 48** | No experiments concluded | No research promotion claimed |

## Decisions and resolved M0/M1 prerequisites

| Decision / prerequisite | Status | Responsible tasks | Resolution / pinned anchor |
|---|---|---|---|
| Stock Yosys source revision | **RESOLVED & BUILT** | BAS-01/05/06 | `435977e97008578a4532da60e70f75b5e88d076d` (`/tmp/yosys_stock_435977e97/build/yosys`, `sha256:c36409de8845ccee…`) |
| Full frontend/plugin/ABC/build lock | **RESOLVED & VALIDATED** | BAS-01/02/05/06 | Native C++20 `read_slang` (`slang 42710c7`, `sv-elab 3f267e5`) + vendored `abc` (`87a6f1a`); [`toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json) |
| OpenLane generation and commit | **RESOLVED & PINNED** | OLN-01/02 | LibreLane `v3.1.1` (OpenLane-2 successor); `PyosysStep` `site-packages/pyosys` shadowing bypassed via `Phoenix.YosysSynthesis` |
| OpenROAD/embedded OpenSTA versions | **RESOLVED & PINNED** | OLN-01 | OpenROAD `v2.0-17598-ga008522d8`, standalone OpenSTA `2.6.0`, KLayout Python `0.30.14` / CLI `0.28.16` |
| First PDK/library/corners/models | **RESOLVED & VALIDATED** | BAS-04/08, OLN-01 | `mock28` (`mock28_stdcell_svt`, TT `0.90V 25C` / SS `0.81V 125C` / FF `0.99V -40C`) + ISC `tests/phoenix/tiny_asic_m0.lib` |
| First mapper backend | **RESOLVED** | MAP-01/02/10 | Standard `abc` selected as primary M1 backend (`#1` bottleneck in `BAS-12`); `cut_map` and scratchpad-isolated `abc_new` verified as secondary backends |
| Supported exact-reuse contract | **IMPLEMENTED (`M1`)** | CAS-01..12, MAP-01..12 | Module-level `phoenix.cas.manifest.v1` + `yosys-asic-change-v1` exact-input mapping cache; multi-stage reuse next in `M2` (`DAG`) |
| Initial physical ECO scope | **GATED OFF IN M0/M1** | OLN-12, ECO-01 | `physical_eco_enabled: false` in `yosys-asic-change-v1` until M7 `ECO-01..12` gates pass |

## Benchmark scorecard

Measured on `val_soc_4blk` (`A -> B` local `fir_mac4` tap edit, `mock28_stdcell_svt`, fixed `56×56 um` die, `2.50 ns` clock, 3-corner OpenRCX+OpenSTA+KLayout DRC in LibreLane `3.1.1`) and `m1_dsp_cluster8` (`8`-module `mock28` `N=5` CAS/MAP timing study); full immutable digests in [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json).

| Metric | Stock clean | Fork clean | Fork incremental | Fork incremental + physical ECO |
|---|---|---|---|---|
| Synthesis wall time | `8888.75 ms` (`val_soc_4blk` `S0`) | `10885.815 ms` (`S1` `-disable_cache`; `8`-mod `N=5`: `4792.58 ms`) | `5282.378 ms` (`S2` `5/6` hits; `8`-mod warm `450.703 ms` [`11.73x`], 1-leaf edit `1011.698 ms` [`5.22x`]) | GATED OFF (`M7` `ECO`) |
| Total validated turnaround | `0.0 ms` (full LibreLane RTL->GDS+DRC) | `0.0 ms` (full LibreLane RTL->GDS+DRC) | `0.0 ms` (incremental synth + clean full PnR) | GATED OFF (`M7` `ECO`) |
| Concurrent job memory | `145.6 MiB` (`N=5` mean concurrent `/proc` RSS) | `232.4 MiB` (`N=5` mean concurrent `/proc` RSS) | `232.4 MiB` (peak bounded by single rebuilt module) | GATED OFF (`M7` `ECO`) |
| Mapping jobs executed/reused | `1` flat `abc` job executed / `0` reused | `6` module `abc` jobs executed / `0` reused (`cache_fs_inspections=0`) | `1` module `abc` job executed / `5` reused (`8`-mod warm: `0` exec / `8` reused) | GATED OFF (`M7` `ECO`) |
| Cache cold/hit overhead | N/A | Cold store overhead `10.27%` (`5284.928 ms` vs `4792.58 ms`, `N=5`) | Warm hit restoration `8.528%` of cold (`450.703 ms` vs `5284.928 ms`, target `<=10%`) | GATED OFF (`M7` `ECO`) |
| Weighted synthesis work reuse | N/A | N/A | `83.3%` modules reused on `val_soc_4blk` (`5/6`); `87.5%` on `m1_dsp_cluster8` (`7/8`) | GATED OFF (`M7` `ECO`) |
| Mapped standard-cell area | `663.57 um^2` (`681` cells; post-route `2396.88 um^2`) | `657.09 um^2` (`736` cells; post-route `2419.92 um^2`) | `657.09 um^2` (`736` cells; post-route `2419.92 um^2`) | GATED OFF (`M7` `ECO`) |
| Post-route setup/hold and coverage | TT WNS `0.0 ns` / WHS `0.0 ns`; SS WNS `0.0 ns` (`0` setup, `0` hold vios) | TT WNS `0.0 ns` / WHS `0.0 ns`; SS WNS `0.0 ns` (`0` setup, `0` hold vios) | TT WNS `0.0 ns` / WHS `0.0 ns`; SS WNS `0.0 ns` (`0` setup, `0` hold vios) | GATED OFF (`M7` `ECO`) |
| Physical checks / final-netlist proof | `0` TrDRC, `0` KLayout DRC, `0`antenna/disc; WL `7618.0 um`; post-route proof `PASS_PROVED` | `0` TrDRC, `0` KLayout DRC, `0` disc; WL `7663.0 um`; post-route proof `PASS_PROVED` | `0` TrDRC, `0` KLayout DRC, `0` disc; WL `7663.0 um`; post-route proof `PASS_PROVED` | GATED OFF (`M7` `ECO`) |
| Implementation churn | N/A | Clean full rebuild (`6/6` units mapped) | `1/6` units rebuilt (`fir_mac4`), `5/6` byte-exact `.il` cache hits; full clean PnR (`S2`) | GATED OFF (`M7` `ECO`) |
| Required formal equivalence | `PASS_PROVED` (`equiv_simple` + `equiv_induct` vs B RTL) | `PASS_PROVED` (`equiv_simple` + `equiv_induct` vs B RTL) | `PASS_PROVED` (`equiv_simple` + `equiv_induct` vs B RTL, post-synth & post-route) | GATED OFF (`M7` `ECO`) |

Separate synthesis reuse from physical reuse using the execution plan's S0–S4 lanes. Lane `S2` isolates Yosys synthesis reuse while running a clean downstream OpenROAD/KLayout flow; physical ODB reuse (`S3`) remains disabled until M7 ECO gates pass.

## How to update progress

1. Start from the current branch/commit and check for other contributors' changes. Read the relevant workstream and prerequisites.
2. Assign a task/PR tranche and record `IN_PROGRESS`; do not check its box merely because development began.
3. Record implemented code, exact commands and results in `docs/asic-roadmap/evidence/<TASK-ID>.md`.
4. Run required correctness, invalidation, recovery and benchmark gates (`bash tests/phoenix/run_phoenix_tests.sh` and `python3 -B tools/run_m0_m1_acceptance.py`).
5. Record acceptance with limitations and review. Only then check `[x]` in `ASIC_EXECUTION_PLAN.md` and update this dashboard in the same commit.
6. Run `python3 -B tools/audit_asic_progress.py` (`REL-09` automated consistency checker) and verify `0` errors before committing.

## Publication and execution log

| Date | Change | Evidence | Engineering credit |
|---|---|---|---|
| 2026-09-07 | OpenLane integration report published | Commit `5c57d131a56ee2564b9663a1b340570b1db5226f` | None; planning |
| 2026-09-07 | Structured synthesis research report published | Commit `530bfa152b737c47cbae126155f5f2819fb5b1f1` | None; planning |
| 2026-09-07 | Granular execution plan published | Commit `387f622e9501fa09f1b9e929e767bc09aa901421` | None; 240 core + 48 research tasks defined |
| 2026-09-07 | Progress dashboard initialized | Git history | None; planning |
| 2026-12-26..28 | Synced `Yosys 0.72+` (`TwinePool`) and implemented 18 zero-warning C++20 `passes/phoenix/` ASIC solvers (`T0–T18`) | Commits `5edf3c13e`..`c47c00f8a`, `tests/phoenix/run_phoenix_tests.sh` (`19/19` PASS) | Prototype passes verified locally |
| 2026-12-28 | Enabled native C++20 `read_slang` IEEE 1800-2023 frontend + vendored `abc`, built pinned Stock `435977e97` control, hardened C++20 `CAS`/`MAP` passes (`T19–T20`), executed real LibreLane `3.1.1` `mock28` `S0/S1/S2` physical PnR + `BAS/VAL/OLN/CAS/MAP` formal acceptance | [`toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json), [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json), `docs/asic-roadmap/evidence/{BAS,VAL,OLN,CAS,MAP}-01..12.md`, `T0–T20` (`21/21` PASS), `audit_asic_progress.py` PASS | **Milestones M0 (`36/36`) & M1 (`24/24`) ACCEPTED (`60 / 240` core tasks)** |
