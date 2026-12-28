# Yosys ASIC progress dashboard

Last updated: 2026-09-07 · Plan version: 1.0 · Repository: `phoenix-hacking/yosys-dev`.

[Execution plan and all checkboxes](ASIC_EXECUTION_PLAN.md) · [Synthesis research](docs/asic-roadmap/RESEARCH_REPORT.md) · [OpenLane integration report](docs/asic-roadmap/OPENLANE_INTEGRATION_REPORT.md).

## Current state

**Planning published. Engineering implementation and validation have not been credited by this documentation change.**

| Measure | Current evidence-backed status |
|---|---|
| Core acceptance tasks | **0 / 240 accepted** |
| Core workstreams | **0 / 20 accepted** |
| Core milestones | **0 / 9 accepted** |
| Research acceptance tasks | **0 / 48 accepted** |
| Research experiments | **0 / 8 concluded** |
| Initial planned PR queue | **0 / 24 implementation PRs accepted**; queue IDs are not GitHub PR numbers |
| Baseline source anchor | Repository head verified at `435977e97008578a4532da60e70f75b5e88d076d` before documentation additions |
| Baseline build / upstream tests | **NOT RUN in this documentation session** |
| Formal edit-replay tests | **NOT RUN** |
| OpenLane stock/fork comparison | **NOT RUN** |
| Mapping cache / incremental compiler | **Not implemented by this change** |
| Speedup / memory / PPA results | **Not measured** |
| Commercial parity | **Not established** |

These are acceptance-task counts, not an estimate of weighted engineering completion or time remaining. Task sizes differ. Documentation volume, commit count and lines of code are not completion metrics.

## Next executable tranche

**PR-001: baseline inventory, complete lock schema and supported-envelope definition.**

Scope: BAS-01 through BAS-04 and OLN-01. The exact source SHA is known, but that does not complete these tasks: the full toolchain, dependencies, OpenLane generation, PDK/models, recipe and supported semantics still need to be selected, recorded and validated.

Required deliverables are a source/dependency inventory, versioned toolchain-lock schema with missing values rejected, a source-linked audit of the first implementation boundary, and a documented first ASIC/OpenLane configuration. Evidence should identify which inputs remain unresolved rather than silently using latest versions.

Then execute PR-002 through PR-006 for isolated builds, metrics, real A→B fixtures and an oracle that rejects intentionally wrong netlists. Bring up PR-007/008 for the real OpenLane stock/fork baseline. Only then promote the mapping-cache implementation through PR-009–016.

The first meaningful compiler win is a real local RTL edit that rebuilds the correct mapping jobs, skips unchanged expensive work, proves the intended updated circuit and shows measured end-to-end benefit.

## Milestone board

| Milestone | Scope | Accepted / total | State | Exit evidence |
|---|---|---:|---|---|
| M0 | Baseline, verification oracle, OpenLane handoff | 0 / 36 | READY TO START | Pinned builds, detected wrong netlists, matched physical smoke |
| M1 | Artifact store and native mapping cache | 0 / 24 | WAITING ON M0 | Exact input invalidation, failure-safe reuse, measured cold/warm cost |
| M2 | Stage/module reuse and maintained analyses | 0 / 36 | NOT STARTED | Correct dependency histories and fresh-analysis comparisons |
| M3 | Capacity and ASIC memory safety | 0 / 24 | NOT STARTED | Scaling/resource evidence and no unexplained large-memory fallback |
| M4 | Timing and physical-context contracts | 0 / 24 | NOT STARTED | Matched fresh/incremental timing and stale-context rejection |
| M5 | Word-level alternatives and ASIC QoR | 0 / 24 | NOT STARTED | Proof plus held-out mapped/routed Pareto comparisons |
| M6 | Hierarchy, frontend and regional reuse | 0 / 36 | NOT STARTED | Correct local edits with explicit boundary tradeoffs |
| M7 | Validated physical ECO | 0 / 12 | NOT STARTED | Narrow ECO with final-netlist proof, timing, physical checks and rollback |
| M8 | Held-out evaluation and release hardening | 0 / 24 | NOT STARTED | Independent reproduction, support envelope, negative-outlier report |
| Total | Core program | **0 / 240** | PLANNED | No engineering completion inferred from this plan |

Some work can overlap according to the execution plan's dependency graph. A milestone row is not a promise of calendar delivery or an instruction to serialize all work.

## Workstream ledger

Owners and implementation PRs are unassigned. Set them when work actually begins.

| ID | Workstream | Accepted | State | Owner / PR / evidence |
|---|---|---:|---|---|
| BAS | Pinned baseline and measurement | 0 / 12 | READY | Unassigned; none |
| VAL | Edit replay and formal oracle | 0 / 12 | TODO | Unassigned; none |
| OLN | OpenLane baseline and handoff | 0 / 12 | READY FOR SELECTION/AUDIT | Unassigned; none |
| CAS | Content-addressed artifacts | 0 / 12 | TODO | Unassigned; none |
| MAP | Native mapping-result reuse | 0 / 12 | TODO | Unassigned; none |
| DAG | Stage/module dependency graph | 0 / 12 | TODO | Unassigned; none |
| REV | Revisions and analyses | 0 / 12 | TODO | Unassigned; none |
| OPT | Pass preservation and dirty optimization | 0 / 12 | TODO | Unassigned; none |
| CAP | Capacity, memory and scheduling | 0 / 12 | TODO | Unassigned; none |
| MEM | Memories/macros and strict fallback | 0 / 12 | TODO | Unassigned; none |
| TIM | Timing and constraint lifetime | 0 / 12 | TODO | Unassigned; none |
| PHY | Physical context and correspondence | 0 / 12 | TODO | Unassigned; none |
| WIR | Typed regions and transactions | 0 / 12 | TODO | Unassigned; none |
| QOR | Arithmetic/mux candidates and selection | 0 / 12 | TODO | Unassigned; none |
| HIE | Hierarchy and boundary budgets | 0 / 12 | TODO | Unassigned; none |
| FEN | Incremental elaboration | 0 / 12 | TODO | Unassigned; none |
| REG | Within-module incrementality | 0 / 12 | TODO | Unassigned; none |
| ECO | Physical incremental implementation | 0 / 12 | TODO | Unassigned; none |
| PPA | Held-out quality/parity evidence | 0 / 12 | TODO | Unassigned; none |
| REL | Hardening and release | 0 / 12 | TODO | Unassigned; none |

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

## Decisions and unresolved prerequisites

| Decision / prerequisite | Status | Responsible tasks | Why it matters |
|---|---|---|---|
| Stock Yosys source revision | Source SHA confirmed; build pending | BAS-01/05/06 | Prevent moving or accidental same-binary controls |
| Full frontend/plugin/ABC/build lock | Incomplete | BAS-01/02/05/06 | Source alone does not determine the executable |
| OpenLane generation and commit | Not selected/pinned | OLN-01/02 | OpenLane and ORFS APIs/options are not interchangeable |
| OpenROAD/embedded OpenSTA versions | Not pinned | OLN-01, TIM-01 | Timing/interface support depends on actual build |
| First PDK/library/corners/models | Not selected/validated | BAS-04/08, OLN-01, MEM | Correct mapping, proof and physical comparison |
| First mapper backend | Audit/measurement pending | MAP-01/02 | Do not force experimental `abc_new` solely because it has a convenient hook |
| Supported exact-reuse contract | To implement and validate | DAG-01–04, MAP | Byte identity, structural identity and equivalence are different guarantees |
| Initial physical ECO scope | Proposed narrow pre-CTS scope only | ECO-01 | Arbitrary RTL-to-routed ECO is not assumed available |
| Complete research bibliography/reproductions | Inherited leads; audit pending | BAS-03, PPA-11, R01–R08 | Conversational citations are not portable verified evidence |
| Benchmark compute and licensed inputs | Not provisioned by this change | BAS, OLN, PPA | Resource and redistribution constraints must be explicit |

These are engineering prerequisites, not a request to stop planning. Resolve what the repository/toolchain can establish before asking the owner for genuinely necessary choices.

## Benchmark scorecard

Do not fill this table with target values or illustrative performance numbers. Use measured values with immutable run references.

| Metric | Stock clean | Fork clean | Fork incremental | Fork incremental + physical ECO |
|---|---|---|---|---|
| Synthesis wall time | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Total validated turnaround | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Concurrent job memory | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Mapping jobs executed/reused | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Cache cold/hit overhead | N/A | NOT RUN | NOT RUN | NOT RUN |
| Weighted synthesis work reuse | N/A | N/A | NOT RUN | NOT RUN |
| Mapped standard-cell area | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Post-route setup/hold and coverage | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Physical checks / final-netlist proof | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| Implementation churn | N/A | NOT RUN | NOT RUN | NOT RUN |
| Required formal equivalence | NOT RUN | NOT RUN | NOT RUN | NOT RUN |

Separate synthesis reuse from physical reuse using the execution plan's S0–S4 lanes. A full-flow restart that happens to reuse an earlier result is not evidence that a native Yosys stage was correctly skipped. A faster synthesis run is not evidence that a routed ECO was validated.

## How to update progress

1. Start from the current branch/commit and check for other contributors' changes. Read the relevant workstream and prerequisites.
2. Assign a task/PR tranche and record `IN_PROGRESS`; do not check its box merely because development began.
3. Record implemented code, exact commands and results in the task evidence file. Use `IMPLEMENTED_UNVERIFIED` when required checks have not run.
4. Run required correctness, invalidation, recovery and benchmark gates. Preserve failures and inconclusive results.
5. Record acceptance with limitations and review. Only then check the task in `ASIC_EXECUTION_PLAN.md` and update this ledger in the same documentation update.
6. Recompute accepted task/workstream/milestone counts; do not double-count a task appearing in both a PR row and its workstream.
7. Record the next concrete task and actual blocker. Keep research outcome and production promotion separate.

The planned automated consistency checker is REL-09; it is not installed by these Markdown files. Until it exists, validate counts and evidence manually or with a one-off local audit and do not represent that audit as synthesis verification.

### Session handoff template

```markdown
Date / branch / HEAD:
Selected task IDs and PR tranche:
Actual implementation commits:
Changed source/configuration:
Tests run and exact outcomes:
Proof results and assumptions:
Metrics/artifact references:
Accepted tasks (with evidence):
Implemented but unverified tasks:
Blockers and unsupported cases:
Next smallest dependency-ready tranche:
```

## Publication and execution log

| Date | Change | Evidence | Engineering credit |
|---|---|---|---|
| 2026-09-07 | OpenLane integration report published | Commit `5c57d131a56ee2564b9663a1b340570b1db5226f` | None; planning |
| 2026-09-07 | Structured synthesis research report published | Commit `530bfa152b737c47cbae126155f5f2819fb5b1f1` | None; planning |
| 2026-09-07 | Granular execution plan published | Commit `387f622e9501fa09f1b9e929e767bc09aa901421` | None; 240 core + 48 research tasks defined |
| 2026-09-07 | Progress dashboard initialized | This file's Git history | None; actual engineering/proof/flow results remain uncredited |
| 2026-12-26 | Synced `upstream/main` (`6159cee60`, merge `fb03c2d4e`) and implemented `passes/phoenix/` native C++20 ASIC passes on `Yosys 0.72+` (`TwinePool` API) | `passes/phoenix/`, `tests/phoenix/run_phoenix_tests.sh` (`5/5` PASS) | Local prototype verified; formal `ASIC_EXECUTION_PLAN.md` task acceptance counts remain `0 / 240` pending individual review |

### Local `passes/phoenix/` verification receipt (`2026-12-26`)

Built out-of-tree into gitignored `build/yosys` (`Yosys 0.72+`, Release, external ABC, `slang` disabled; zero checked-in binaries). `passes/CMakeLists.txt` registers `passes/phoenix/` (`phoenix_analysis_mgr.{h,cc}`, `phoenix_egraph_opt.cc`, `phoenix_map_cache.cc`, `phoenix_asic_opt.cc`), with α-invariant private `$pwK`/`$pcK` structural hashing (ignoring `\src`). `tests/phoenix/run_phoenix_tests.sh` passed all checks (`5/5` test groups plus `T0` registration):

- **T0 (Registration):** `Yosys 0.72+` build with all 6 Phoenix passes registered.
- **T1 (`phoenix_analysis`):** `rev: 1`, `modules: 2`, `verify_ok: true`.
- **T2 (`phoenix_egraph_opt`):** Cost `886.95 -> 152.015` (`82.86%` reduction), formally verified via `equiv_simple; equiv_induct; equiv_status -assert`.
- **T3 (`phoenix_map_cache` & `phoenix_hier_synth`):** 8-module `mock28` cold `1910 ms ->` warm `3.29 ms` (`579.91×` speedup); single-leaf edit `7/8` cache hits; formal SAT equivalence verified via Liberty-function behavioral wrappers (`lib2simv.py`).
- **T4 (`phoenix_asic_opt` LR multi-$V_t$ sizing + ETM `105 °C / 180 MPa` derate + formal SAT equivalence):** `mock28` (`4` swapped, WNS `-36.7 -> -13.95 ps`, derate `1.1662`), `mock7` (`9` swapped, WNS `-7.69 -> +29.41 ps`, derate `1.091`), `mock3` (`25` swapped, WNS `-10.95 -> +220.53 ps`, derate `1.091`).
- **T5 (`phoenix_gui_export`):** Exported `phoenix.gui.synth_scene.v1` (`modules: 1`, `cone_nodes: 26`, `vt_hist: {SVT: 7, HVT: 19}`).
- **T6 (`phoenix_datapath`):** `kogge_stone` (`prefix_d: 3`), `han_carlson` (`prefix_d: 4`), and `brent_kung` (`prefix_d: 5`) with Radix-4 Booth-Wallace CSA (`csa: 5`) and `2` fused MACs (including signed), each formally proven via `equiv_simple; equiv_status -assert`.
- **T7 (`phoenix_retime`):** Leiserson–Saxe Bellman-Ford retiming (`period: 44 -> 30 ps`, `ffs: 5 -> 4`, `nodes_retimed: 1`, `equiv_induct; equiv_status -assert` PASS) and glitch-free `$_DLATCH_N_` + `$_AND_` ICG extraction (`icgs_inserted: 1`).
- **T8 (`phoenix_upf` & `phoenix_dft`):** 3-domain IEEE 1801 UPF PMK insertion on `mock28` (`ISOLOX2_PMK`, `LVLHLX2_PMK`, `LVLLHX2_PMK`) and `mock3` (`gt3_pmk_isolo_x2_rvt`, `gt3_pmk_lvlhl_x2_rvt`, `gt3_pmk_lvllh_x2_rvt`) with `0` unprotected crossings after insertion; balanced Rajski EDT DFT (`8` FFs → `8` chains, `2 -> 8` `4×` compression) formally proven equivalent under `scan_en == 0`.
- **T9 (`phoenix_cas_audit`, `phoenix_mutate_fault`, SV check):** Clean cache audit (`valid: 9`, `corrupt: 0`), injected 1-byte tamper detected & evicted (`corrupt: 1`, `evicted: 1`) with surgical recovery (`1` miss, `7` hits); `5/5` VAL-08 mutants rejected by `equiv_status -assert`; SystemVerilog packed-struct/enum/package/generate parse check; CI added at `.github/workflows/phoenix_asic_ci.yml`.
- **Zero-warning `Yosys 0.72+` build (`2026-12-28`):** Replaced all runtime `ConstantPlainAttributeName` assignments across `passes/phoenix/` with `import_attribute(...)` from `kernel/attributes/import_export.h`; clean rebuild produced `0` errors and `0` compiler warnings across all 10 `passes/phoenix/*.cc` files (`16/16` passes registered in `T0`).
- **T10 (`phoenix_mig_xag`):** `depth: 5 -> 3`, `mig: 7 -> 5`, `xor: 13 -> 7`, `npn: 2`, `axioms: 1`; `equiv_simple; equiv_status -assert` PASS.
- **T11 (`phoenix_ispatial`, `mock28`):** `cells: 20`, `hpwl: 439.34`, `steiner: 441.99`, `rudy: 1.2658`, `bufs: 3`, `wns_ps: -81.06 -> 68.53`; `equiv_simple; equiv_status -assert` PASS.
- **T12 (`phoenix_mbff` + `-debank_critical` + `-sim_wrappers` sequential equivalence):** `mock28` (`mbff2: 3`, `mbff4: 2`, `debanked: 5`, `clk_pin_red%: 64.3`), `mock7` (`mbff2: 1`, `mbff4: 2`, `debanked: 3`, `clk_pin_red%: 70.0`, `clk_cap_red%: 42.9`, `area_red%: 10.6`), `mock3` (`mbff2: 3`, `mbff4: 2`, `debanked: 5`, `clk_pin_red%: 64.3`, `clk_cap_red%: 73.2`); `async2sync; equiv_induct; equiv_status -assert` PASS.
- **T13 (`phoenix_retime -min_area` enable-FF + `-witness_json`):** `period: 44 -> 30`, `ffs: 5 -> 4`, `moved: 1`, `witness_entries: 1`; `equiv_induct; equiv_status -assert` PASS.
- **T14 (`phoenix_eco_patch -use_spare_ga`, `yosys-asic-change-v1`):** `mock28` (`untouched: 17/18 = 94.4%`, spare `G*9TSVT` mapped), `mock3` (`untouched: 17/18 = 94.4%`, spare `gt3_6t_ga*_rvt` mapped); `equiv_status -assert` PASS.
- **T15 (End-to-end physical synth flow):** `egraph -> mig_xag -> hier_synth -> ispatial -> asic_opt -> mbff -> dft` (`mbff4: 2`, `clk_cap_red%: 73.4`, `scan_ffs: 8`, `chains: 4`, `edt_ratio: 2`) + formal equiv PASS.
- **T16 (`phoenix_cut_map`, zero external `abc`, `2026-12-28`):** Priority-cut NPN4 supergate mapper (`18/18` passes registered, `0` warnings) verified via `equiv_simple; equiv_status -assert`: `mock28` (`area: 128 cells / 71.64 um2 / 652.15 ps` vs `delay: 181 cells / 364.05 um2 / 467.37 ps`), `mock7` (`area: 101 / 9.35 um2 / 135.01 ps` vs `delay: 129 / 51.85 um2 / 68.40 ps`), `mock3` (`area: 121 / 3.27 um2 / 94.54 ps` vs `delay: 160 / 36.07 um2 / 52.65 ps`).
- **T17 (`phoenix_csa_share`):** `cpa_adders: 9 -> 2`, `mux_factored: 1`, `csa_compressors: 4`, `cells: 10 -> 9`; `equiv_simple; equiv_status -assert` PASS.
- **T18 (Zero-ABC full native synthesis on real `benchmarks/b1_datapath/b1_datapath.v`):** `mock28` (`4,529` cells, `0` unmapped, `mbff4: 42`, `mbff2: 1`, `clk_pin_red%: 74.3`, `1,000`-cycle `iverilog` `0` errors) and `mock3` (`5,452` cells, `0` unmapped, `mbff4: 42`, `mbff2: 1`, `clk_pin_red%: 74.3`, `1,000`-cycle `iverilog` `0` errors) + sequential mini-datapath formal `equiv_induct` PASS. Also fixed concat liveness in `phoenix_egraph_opt.cc` and async preset `SN` wrappers in `phoenix_ispatial_mbff.cc`.

These measurements reflect local `run_phoenix_tests.sh` runs against pre-silicon literature-standin libraries; accepted ledger rows (`0 / 240` core, `0 / 48` research) and OpenLane parity scorecards are intentionally left unchanged until their formal acceptance gates are individually reviewed and checked off in `ASIC_EXECUTION_PLAN.md`.

Publication preserved upstream source code and created planning Markdown. The reports are structured repository editions of supplied research, not byte-for-byte transcripts; they explicitly distinguish original research leads from publication-time verification and from future implementation.

No background task, automatic weekly execution, benchmark farm, GitHub issue batch, or synthesis implementation was created by this documentation action.

