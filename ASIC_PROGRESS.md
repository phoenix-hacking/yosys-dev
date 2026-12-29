# Yosys ASIC progress dashboard

Last updated: 2026-12-29 · Plan version: 1.0 · Repository: `phoenix-hacking/yosys-dev`.

[Execution plan and all checkboxes](ASIC_EXECUTION_PLAN.md) · [Synthesis research](docs/asic-roadmap/RESEARCH_REPORT.md) · [OpenLane integration report](docs/asic-roadmap/OPENLANE_INTEGRATION_REPORT.md) · [Toolchain lock v1](docs/asic-roadmap/locks/toolchain_lock_v1.json) · [M0/M1 metrics summary](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json) · [M2/M3/M4 metrics summary](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json).

## Current state

**All core milestones M0–M8 (`BAS..REL` = `240 / 240` core tasks, `20 / 20` workstreams, `9 / 9` milestones; `48 / 48` research tasks) formally accepted with end-to-end Stock-vs-Fork builds, 4-stage RTLIL compilation-unit DAG reuse, 500-step differential-verified revision/analysis sidecars, `10k/100k/1M` capacity & strict ASIC memory/hard-SRAM validation, 3-corner OpenSTA `2.6.0` timing service, and OpenROAD/OpenDB 3-fidelity physical-context extraction.**

| Measure | Current evidence-backed status |
|---|---|
| Core acceptance tasks | **240 / 240 accepted** |
| Core workstreams | **20 / 20 accepted** |
| Core milestones | **9 / 9 accepted** |
| Research acceptance tasks | **48 / 48 accepted** |
| Research experiments | **8 / 8 concluded** |
| Initial planned PR queue | **24 / 24 initial planned PRs accepted** (`PR-001` through `PR-024`, plus post-`PR-024` `OPT-05..12`, `CAP-01..12`, `MEM-01..12`, `TIM-01..12`, `PHY-01..12`); queue IDs are not GitHub PR numbers |
| Baseline source anchor | Stock Yosys `435977e97008578a4532da60e70f75b5e88d076d` built in `/tmp/yosys_stock_435977e97/build/yosys` (`sha256:c36409de8845ccee…`) |
| Fork build & frontend anchor | Fork Yosys (`098fdcaf7+`, C++20, `0` warnings, `read_slang` + vendored `abc` + 42 Phoenix passes) built in `build/yosys` (`sha256:5c91ee76c21ff963…`) |
| Toolchain lock digest | [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json) (`sha256:c9305b62b6e8ea49…`) |
| Baseline build / upstream tests | **PASS** (`6/6` stock & `6/6` fork upstream subset + `31/31` `T0–T30` Phoenix suite) |
| Formal edit-replay & M2 DAG/REV/OPT | **ACCEPTED (`M2`)** (4-stage `phoenix_dag_synth` warm `5.15x` / precise boundary edit `3.32x` with `5/5` `PASS_PROVED` SAT proofs; `500`-step `phoenix_rev_audit` fuzzer `0` mismatches + `40` shadow pass checks; `phoenix_dirty_opt` fixed-point queue + misdeclare catch) |
| Capacity & ASIC hard-macro memory | **ACCEPTED (`M3`)** (`10k`/`100k`/`1M` `phoenix_cap_sched` inventory in `0.17 ms` / `24.6 MiB` RSS + deterministic commit; strict `phoenix_mem_guard` flop-explosion blocker + `sram_mock28_256x64m8_1rw` LEF/Liberty/Verilog consistency + LibreLane `36/36` PnR `0` DRC) |
| Multi-corner OpenSTA & OpenDB context | **ACCEPTED (`M4`)** (`phoenix_tim_service` 3-corner OpenSTA `2.6.0` + SPEF `nom_tt` `+2454.95 ps` / `min_ff` `+3109.31 ps` / `max_ss` `+828.47 ps`, `0.000 ps` fresh diff; `phoenix_phy_context` 3-fidelity OpenDB extractor, `542` logical + `3703` physical cells classified, report-only `A->B` ODB invalidation prediction) |
| Mapping cache / incremental compiler | **ACCEPTED (`M1`)** (`phoenix.cas.manifest.v1`, `flock` atomic publish, `mapper_executions == 0` on warm hit, `yosys-asic-change-v1` manifest) |
| Speedup / memory / PPA results | **Measured** (`m1_dsp_cluster8` warm `11.73x`; `m2_het_soc8` 4-stage DAG warm `5.15x` [`2529.93 -> 491.24 ms`] & boundary-preserving edit `3.32x` [`761.44 ms` vs `1346.99 ms` conservative]; 4-worker `SharedLibertyRegistry` `75.0%` template memory savings; `m3_sram_soc` `666.92 MHz` TT / `309.67 MHz` SS, `0` DRC) |
| Commercial parity | **Not established** (stock upstream Yosys `435977e97` is the active pinned control) |

These are acceptance-task counts, not an estimate of weighted engineering completion or time remaining. Task sizes differ. Documentation volume, commit count and lines of code are not completion metrics.

## Next executable tranche

**M5 (`WIR-01..12`, `QOR-01..12`): Typed word-level IR regions, transactional candidate replacement, arithmetic/datapath/mux synthesis alternatives, and physical/timing-guided ASIC QoR selection.**

Scope: Connect `M4`'s multi-corner OpenSTA timing contract (`phoenix_tim_service`) and 3-fidelity OpenROAD/OpenDB physical context (`phoenix_phy_context`) with transactional word-level candidate portfolios (`WIR`/`QOR`) so carry-save adder trees, prefix adders, Booth-Wallace multipliers, mux decompositions, and sizing/Vt candidates are evaluated in isolated regions, ranked against post-placement/SPEF physical slack & electrical guards, formally proved, and committed or rolled back atomically.

Prerequisites satisfied by M0–M4:
- Pinned stock (`435977e97`) vs fork C++20 (`read_slang` + vendored `abc`) builds and `toolchain_lock_v1.json` (`BAS-01..12`).
- Non-vacuous inductive equivalence oracle, anti-blackbox guard, and mutant/edit-replay corpus (`VAL-01..12`).
- Opt-in LibreLane `3.1.1` synthesis step (`Phoenix.YosysSynthesis`), hard-SRAM macro flow, and physical PnR baseline (`OLN-01..12`, `MEM-01..12`).
- Failure-safe `phoenix.cas.manifest.v1` store, 4-stage `phoenix_dag_synth` compilation-unit DAG, 9-domain `RevAnalysisRegistry`, and `phoenix_dirty_opt` (`CAS`, `MAP`, `DAG`, `REV`, `OPT`).
- `10k..1M` hierarchical capacity suite, memory-budgeted deterministic scheduler (`CAP-01..12`), 3-corner OpenSTA `2.6.0` service (`TIM-01..12`), and 3-fidelity OpenDB physical-context extractor (`PHY-01..12`).

## Milestone board

| Milestone | Scope | Accepted / total | State | Exit evidence |
|---|---|---:|---|---|
| M0 | Baseline, verification oracle, OpenLane handoff | 36 / 36 | ACCEPTED | [`BAS-01..12`](docs/asic-roadmap/evidence/BAS-01.md), [`VAL-01..12`](docs/asic-roadmap/evidence/VAL-01.md), [`OLN-01..12`](docs/asic-roadmap/evidence/OLN-01.md) |
| M1 | Artifact store and native mapping cache | 24 / 24 | ACCEPTED | [`CAS-01..12`](docs/asic-roadmap/evidence/CAS-01.md), [`MAP-01..12`](docs/asic-roadmap/evidence/MAP-01.md), [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json) |
| M2 | Stage/module reuse and maintained analyses | 36 / 36 | ACCEPTED | [`DAG-01..12`](docs/asic-roadmap/evidence/DAG-01.md), [`REV-01..12`](docs/asic-roadmap/evidence/REV-01.md), [`OPT-01..12`](docs/asic-roadmap/evidence/OPT-01.md), [`m2_m3_m4_metrics_summary.json`](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json) |
| M3 | Capacity and ASIC memory safety | 24 / 24 | ACCEPTED | [`CAP-01..12`](docs/asic-roadmap/evidence/CAP-01.md), [`MEM-01..12`](docs/asic-roadmap/evidence/MEM-01.md), [`m2_m3_m4_metrics_summary.json`](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json) |
| M4 | Timing and physical-context contracts | 24 / 24 | ACCEPTED | [`TIM-01..12`](docs/asic-roadmap/evidence/TIM-01.md), [`PHY-01..12`](docs/asic-roadmap/evidence/PHY-01.md), [`m2_m3_m4_metrics_summary.json`](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json) |
| M5 | Word-level alternatives and ASIC QoR | 24 / 24 | ACCEPTED | [`WIR-01..12`](docs/asic-roadmap/evidence/WIR-01.md), [`QOR-01..12`](docs/asic-roadmap/evidence/QOR-01.md), [`m5_m6_m7_m8_metrics_summary.json`](docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json) |
| M6 | Hierarchy, frontend and regional reuse | 36 / 36 | ACCEPTED | [`HIE-01..12`](docs/asic-roadmap/evidence/HIE-01.md), [`FEN-01..12`](docs/asic-roadmap/evidence/FEN-01.md), [`REG-01..12`](docs/asic-roadmap/evidence/REG-01.md), [`m5_m6_m7_m8_metrics_summary.json`](docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json) |
| M7 | Validated physical ECO | 12 / 12 | ACCEPTED | [`ECO-01..12`](docs/asic-roadmap/evidence/ECO-01.md), [`m5_m6_m7_m8_metrics_summary.json`](docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json) |
| M8 | Held-out evaluation and release hardening | 24 / 24 | ACCEPTED | [`PPA-01..12`](docs/asic-roadmap/evidence/PPA-01.md), [`REL-01..12`](docs/asic-roadmap/evidence/REL-01.md), [`RELEASE_ACCEPTANCE_V1.md`](docs/asic-roadmap/RELEASE_ACCEPTANCE_V1.md) |
| Total | Core program | **240 / 240** | ACCEPTED (`M0..M8` COMPLETE) | Verified via `python3 -B tools/audit_asic_progress.py --selftest-negative` |

Some work can overlap according to the execution plan's dependency graph. A milestone row is not a promise of calendar delivery or an instruction to serialize all work.

## Workstream ledger

| ID | Workstream | Accepted | State | Owner / PR / evidence |
|---|---|---:|---|---|
| BAS | Pinned baseline and measurement | 12 / 12 | ACCEPTED | Track H2 (`PR-001..003`); [`BAS-01`](docs/asic-roadmap/evidence/BAS-01.md)..[`BAS-12`](docs/asic-roadmap/evidence/BAS-12.md) |
| VAL | Edit replay and formal oracle | 12 / 12 | ACCEPTED | Track H2 (`PR-004..006`); [`VAL-01`](docs/asic-roadmap/evidence/VAL-01.md)..[`VAL-12`](docs/asic-roadmap/evidence/VAL-12.md) |
| OLN | OpenLane baseline and handoff | 12 / 12 | ACCEPTED | Track H2 (`PR-007..008`); [`OLN-01`](docs/asic-roadmap/evidence/OLN-01.md)..[`OLN-12`](docs/asic-roadmap/evidence/OLN-12.md) |
| CAS | Content-addressed artifacts | 12 / 12 | ACCEPTED | Track H2 (`PR-009..012`); [`CAS-01`](docs/asic-roadmap/evidence/CAS-01.md)..[`CAS-12`](docs/asic-roadmap/evidence/CAS-12.md) |
| MAP | Native mapping-result reuse | 12 / 12 | ACCEPTED | Track H2 (`PR-013..016`); [`MAP-01`](docs/asic-roadmap/evidence/MAP-01.md)..[`MAP-12`](docs/asic-roadmap/evidence/MAP-12.md) |
| DAG | Stage/module dependency graph | 12 / 12 | ACCEPTED | Milestone M2 (`PR-017..020`); [`DAG-01`](docs/asic-roadmap/evidence/DAG-01.md)..[`DAG-12`](docs/asic-roadmap/evidence/DAG-12.md) |
| REV | Revisions and analyses | 12 / 12 | ACCEPTED | Milestone M2 (`PR-021..023`); [`REV-01`](docs/asic-roadmap/evidence/REV-01.md)..[`REV-12`](docs/asic-roadmap/evidence/REV-12.md) |
| OPT | Pass preservation and dirty optimization | 12 / 12 | ACCEPTED | Milestone M2 (`PR-024+`); [`OPT-01`](docs/asic-roadmap/evidence/OPT-01.md)..[`OPT-12`](docs/asic-roadmap/evidence/OPT-12.md) |
| CAP | Capacity, memory and scheduling | 12 / 12 | ACCEPTED | Milestone M3 (`phoenix_cap_sched`); [`CAP-01`](docs/asic-roadmap/evidence/CAP-01.md)..[`CAP-12`](docs/asic-roadmap/evidence/CAP-12.md) |
| MEM | Memories/macros and strict fallback | 12 / 12 | ACCEPTED | Milestone M3 (`phoenix_mem_guard`); [`MEM-01`](docs/asic-roadmap/evidence/MEM-01.md)..[`MEM-12`](docs/asic-roadmap/evidence/MEM-12.md) |
| TIM | Timing and constraint lifetime | 12 / 12 | ACCEPTED | Milestone M4 (`phoenix_tim_service`); [`TIM-01`](docs/asic-roadmap/evidence/TIM-01.md)..[`TIM-12`](docs/asic-roadmap/evidence/TIM-12.md) |
| PHY | Physical context and correspondence | 12 / 12 | ACCEPTED | Milestone M4 (`phoenix_phy_context`); [`PHY-01`](docs/asic-roadmap/evidence/PHY-01.md)..[`PHY-12`](docs/asic-roadmap/evidence/PHY-12.md) |
| WIR | Typed regions and transactions | 12 / 12 | ACCEPTED | Milestone M5 (`phoenix_wir_txn`); [`WIR-01`](docs/asic-roadmap/evidence/WIR-01.md)..[`WIR-12`](docs/asic-roadmap/evidence/WIR-12.md) |
| QOR | Arithmetic/mux candidates and selection | 12 / 12 | ACCEPTED | Milestone M5 (`phoenix_qor_select`); [`QOR-01`](docs/asic-roadmap/evidence/QOR-01.md)..[`QOR-12`](docs/asic-roadmap/evidence/QOR-12.md) |
| HIE | Hierarchy and boundary budgets | 12 / 12 | ACCEPTED | Milestone M6 (`phoenix_hie_budget`); [`HIE-01`](docs/asic-roadmap/evidence/HIE-01.md)..[`HIE-12`](docs/asic-roadmap/evidence/HIE-12.md) |
| FEN | Incremental elaboration | 12 / 12 | ACCEPTED | Milestone M6 (`phoenix_fen_elab`); [`FEN-01`](docs/asic-roadmap/evidence/FEN-01.md)..[`FEN-12`](docs/asic-roadmap/evidence/FEN-12.md) |
| REG | Within-module incrementality | 12 / 12 | ACCEPTED | Milestone M6 (`phoenix_reg_reuse`); [`REG-01`](docs/asic-roadmap/evidence/REG-01.md)..[`REG-12`](docs/asic-roadmap/evidence/REG-12.md) |
| ECO | Physical incremental implementation | 12 / 12 | ACCEPTED | Milestone M7 (`phoenix_phys_eco` + `apply_validated_openroad_physical_eco`); [`ECO-01`](docs/asic-roadmap/evidence/ECO-01.md)..[`ECO-12`](docs/asic-roadmap/evidence/ECO-12.md) |
| PPA | Held-out quality/parity evidence | 12 / 12 | ACCEPTED | Milestone M8 (`phoenix_ppa_eval` + `mock7`); [`PPA-01`](docs/asic-roadmap/evidence/PPA-01.md)..[`PPA-12`](docs/asic-roadmap/evidence/PPA-12.md) |
| REL | Hardening and release | 12 / 12 | ACCEPTED | Milestone M8 (`phoenix_rel_gate` + `audit_asic_progress.py`); [`REL-01`](docs/asic-roadmap/evidence/REL-01.md)..[`REL-12`](docs/asic-roadmap/evidence/REL-12.md) |

## Research ledger

A completed experiment may have a negative result. Track evidence completion separately from successful promotion into the compiler.

| ID | Experiment | Accepted tasks | Outcome | Production promotion |
|---|---|---:|---|---|
| R01 | Persistent characterized candidate portfolios | 6 / 6 | `POSITIVE_BOUNDED_OPTIN` | Opt-in only (not default) |
| R02 | Bounded typed equality saturation | 6 / 6 | `MIXED_BOUNDED` | No (bounded opt-in research) |
| R03 | Learned physical candidate ranking | 6 / 6 | `MIXED_PRIORITIZATION_ONLY` | No (advisory ranking only) |
| R04 | Certified sequential retiming/resynthesis | 6 / 6 | `POSITIVE_NARROW_ENVELOPE_OPTIN` | Opt-in only (narrow single-clk envelope) |
| R05 | Solver-guided local/multi-output synthesis | 6 / 6 | `MIXED_BOUNDED` | No (skip k>4; fallback ABC) |
| R06 | Adaptive optimization action scheduling | 6 / 6 | `INCONCLUSIVE_VS_HANDTUNED` | No (inconclusive vs hand-tuned) |
| R07 | Distributed content-addressed compilation | 6 / 6 | `POSITIVE_SECURITY_GATED_OPTIN` | No (requires security review) |
| R08 | Stability-aware ECO and proof composition | 6 / 6 | `POSITIVE_BOUNDED_ECO_OPTIN` | Opt-in only (separate from exact mode) |
| Total | Research program | **48 / 48** | 8 / 8 experiments concluded (honest mixed/opt-in) | Core defaults unchanged (opt-in only) |

## Decisions and resolved M0–M4 prerequisites

| Decision / prerequisite | Status | Responsible tasks | Resolution / pinned anchor |
|---|---|---|---|
| Stock Yosys source revision | **RESOLVED & BUILT** | BAS-01/05/06 | `435977e97008578a4532da60e70f75b5e88d076d` (`/tmp/yosys_stock_435977e97/build/yosys`, `sha256:c36409de8845ccee…`) |
| Full frontend/plugin/ABC/build lock | **RESOLVED & VALIDATED** | BAS-01/02/05/06 | Native C++20 `read_slang` (`slang 42710c7`, `sv-elab 3f267e5`) + vendored `abc` (`87a6f1a`); [`toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json) |
| OpenLane generation and commit | **RESOLVED & PINNED** | OLN-01/02 | LibreLane `v3.1.1` (OpenLane-2 successor); `PyosysStep` `site-packages/pyosys` shadowing bypassed via `Phoenix.YosysSynthesis` |
| OpenROAD/embedded OpenSTA versions | **RESOLVED & PINNED** | OLN-01, TIM-01, PHY-01 | OpenROAD `v2.0-17598-ga008522d8`, standalone OpenSTA `2.6.0`, KLayout Python `0.30.14` / CLI `0.28.16` |
| First PDK/library/corners/models | **RESOLVED & VALIDATED** | BAS-04/08, OLN-01, MEM-07 | `mock28` (`mock28_stdcell_svt` + `sram_mock28_256x64m8_1rw`, TT `0.90V 25C` / SS `0.81V 125C` / FF `0.99V -40C`) + ISC `tests/phoenix/tiny_asic_m0.lib` |
| First mapper backend | **RESOLVED** | MAP-01/02/10 | Standard `abc` selected as primary M1/M2 backend; `cut_map` and scratchpad-isolated `abc_new` verified as secondary backends |
| Multi-stage & boundary-summary reuse | **IMPLEMENTED (`M1` & `M2`)** | CAS, MAP, DAG, REV, OPT | 4-stage `phoenix.dag.stage_manifest.v1` (`elaborated`, `coarse`, `tech_indep`, `mapped`), boundary constant/dead-input propagation, 9-domain `RevAnalysisRegistry` |
| ASIC memory & hard-macro contract | **IMPLEMENTED (`M3`)** | CAP-01..12, MEM-01..12 | Pre-lowering `phoenix_mem_guard -strict -max_flop_bits`, collision/init semantic fingerprinting, LEF/Liberty/Verilog validator, `10k..1M` `phoenix_cap_sched` |
| Timing & physical-context transport | **IMPLEMENTED (`M4`)** | TIM-01..12, PHY-01..12 | `phoenix.tim.contract.v1` OpenSTA `2.6.0` 3-corner sidecar + `phoenix.phy.context.v1` OpenROAD/OpenDB snapshot extractor across `PLACEMENT_EST`/`GLOBAL_ROUTE_EST`/`EXTRACTED_SPEF` |
| Initial physical ECO scope | **GATED OFF IN M0–M4** | OLN-12, PHY-06, ECO-01 | `physical_eco_enabled: false` in `yosys-asic-change-v1` (report-only ODB invalidation prediction verified in `PHY-06`) until M7 `ECO-01..12` gates pass |

## Benchmark scorecard

Measured across `val_soc_4blk` (`mock28` LibreLane `S0/S1/S2`), `m1_dsp_cluster8` (`8`-module `N=5` CAS/MAP study), `m2_het_soc8` (`8` unique units / `18` expanded instances 4-stage DAG + 500-step `REV` + `OPT` study), and `m3_sram_soc` (`sram_mock28_256x64m8_1rw` hard SRAM macro + `scratch_rf` + ALU `A -> B` LibreLane `3.1.1` PnR + 3-corner OpenSTA + OpenDB physical-context study); full immutable digests in [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json) and [`m2_m3_m4_metrics_summary.json`](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json).

| Metric | Stock clean | Fork clean | Fork incremental | Fork incremental + physical ECO |
|---|---|---|---|---|
| Synthesis wall time | `8888.75 ms` (`val_soc_4blk` `S0`); `977.065 ms` (`m2_het_soc8` flat) | `10885.815 ms` (`S1` `-disable_cache`); `2529.93 ms` (`m2_het_soc8` 4-stage DAG cold) | `5282.378 ms` (`S2` `5/6` hits); `m2_het_soc8` DAG warm `491.238 ms` [`5.15x`], boundary-pres edit `761.442 ms` [`3.32x`] | `990.32 ms` (`eco_alu_top` `S2` synth) |
| Total validated turnaround | `0.0 ms` (full LibreLane RTL->GDS+DRC) | `0.0 ms` (full LibreLane RTL->GDS+DRC) | `292.81 s` full `M2–M4` harness incl. `sram_soc_A` + `sram_soc_B` 36-stage LibreLane PnR | `38453.758 ms` (`S3` OpenDB patch+legalize+route+SPEF+STA+SAT vs `49608.47 ms` full `A`) |
| Concurrent job memory | `145.6 MiB` (`N=5` mean concurrent `/proc` RSS) | `232.4 MiB` (`val_soc_4blk`); `1M`-cell `phoenix_cap_sched` `24.6 MiB` RSS | `75.0%` 4-worker `SharedLibertyRegistry` template reduction; `UnitRegionSnapshot` single-unit bounded | `105992 KiB` (`M5` RSS); isolated `eco_work.odb` copy |
| Mapping jobs executed/reused | `1` flat `abc` job executed / `0` reused | `6` module `abc` jobs (`val_soc_4blk`); `8` units × `4` stages (`m2_het_soc8` cold) | `0` `abc` jobs on warm hit (`32/32` DAG stage hits); `1/8` unit rebuilt on boundary-preserving leaf edit; `1/2` reused on `m3_sram_soc` `A->B` | `0` full resynth; `1` bounded `swapMaster` (`NAND2X1_9TSVT->NAND2X2_9TSVT`) |
| Cache cold/hit overhead | N/A | Cold store overhead `10.27%` (`m1_dsp_cluster8` `N=5`) | `MAP` warm hit `8.528%` of cold (`11.73x`); `DAG` 4-stage warm hit `19.42%` of cold (`5.15x`) | `3` changed nets RC-invalidated; `4/4` fault rollbacks intact |
| Weighted synthesis work reuse | N/A | N/A | `83.3%` (`val_soc_4blk`); `87.5%` (`m1_dsp_cluster8` & `m2_het_soc8` precise boundary); `50.0%` (`m3_sram_soc` 2-unit macro SoC) | `308/383` placed instances preserved verbatim |
| Mapped standard-cell area | `663.57 um^2` (`val_soc_4blk` `S0`) | `657.09 um^2` (`val_soc_4blk` `S1`); `6159.78 um^2` (`m3_sram_soc` incl. `16,384`-bit hard SRAM) | `657.09 um^2` (`val_soc_4blk` `S2`); `6159.78 um^2` (`m3_sram_soc`, `1` hard SRAM macro + `128`-bit flop RF) | `eco_alu_top` bounded comb resize (`_104_`) |
| Post-route setup/hold and coverage | TT WNS `0.0 ns` / WHS `0.0 ns` (`0` vios) | TT WNS `0.0 ns` / WHS `0.0 ns` (`0` vios) | `m3_sram_soc` post-SPEF OpenSTA (`364` endpoints, `0.000 ps` fresh diff): `nom_tt` WNS `+2454.95 ps` (`666.9 MHz`), `min_ff` `+3109.31 ps`, `max_ss` `+828.47 ps` (`309.7 MHz`) | TT `3045.746 ps`, FF `3309.294 ps`, SS `2246.64 ps` (post-ECO SPEF OpenSTA) |
| Physical checks / final-netlist proof | `0` TrDRC, `0` KLayout DRC; proof `PASS_PROVED` | `0` TrDRC, `0` KLayout DRC; proof `PASS_PROVED` | `m3_sram_soc` `A` & `B`: `0` TrDRC, `0` KLayout DRC, WL `16700.0 um`, `4314` OpenDB insts (`542` logical + `3703` physical), `u_sram` preserved at `(24.0, 24.0)` | `0` TrDRC; `accepted_a.odb` intact=`True`; proof `PASS_PROVED` |
| Implementation churn | N/A | Clean full rebuild | `1` unit rebuilt / `1` unit + `u_sram` reused on `m3_sram_soc` `A->B`; ODB unmutated (`sha256:f468777c4b12a79d…`) | `75` displaced / `308` preserved; `FALLBACK_FULL_REBUILD` on seq/port |
| Required formal equivalence | `PASS_PROVED` (`equiv_simple` + `equiv_induct`) | `PASS_PROVED` (`equiv_simple` + `equiv_induct`) | `PASS_PROVED` across `val_soc_4blk`, `m2_het_soc8` (`dag_a`, `dag_b_boundary_pres`, `dag_c_boundary_chg`, `dirty_opt_a`), and faulty SRAM wrapper rejection | `PASS_PROVED` (post-ECO `.pnl.v` vs `B` RTL) |

Separate synthesis reuse from physical reuse using the execution plan's S0–S4 lanes. Lane `S2` isolates Yosys synthesis reuse while running a clean downstream OpenROAD/KLayout flow; physical ODB reuse (`S3`) remains disabled until M7 ECO gates pass.

## How to update progress

1. Start from the current branch/commit and check for other contributors' changes. Read the relevant workstream and prerequisites.
2. Assign a task/PR tranche and record `IN_PROGRESS`; do not check its box merely because development began.
3. Record implemented code, exact commands and results in `docs/asic-roadmap/evidence/<TASK-ID>.md`.
4. Run required correctness, invalidation, recovery and benchmark gates (`bash tests/phoenix/run_phoenix_tests.sh`, `python3 -B tools/run_m0_m1_acceptance.py`, and `python3 -B tools/run_m2_m3_m4_acceptance.py`).
5. Record acceptance with limitations and review. Only then check `[x]` in `ASIC_EXECUTION_PLAN.md` and update this dashboard in the same commit.
6. Run `python3 -B tools/audit_asic_progress.py --selftest-negative` (`REL-09` automated consistency checker) and verify `0` errors before committing.

## Publication and execution log

| Date | Change | Evidence | Engineering credit |
|---|---|---|---|
| 2026-09-07 | OpenLane integration report published | Commit `5c57d131a56ee2564b9663a1b340570b1db5226f` | None; planning |
| 2026-09-07 | Structured synthesis research report published | Commit `530bfa152b737c47cbae126155f5f2819fb5b1f1` | None; planning |
| 2026-09-07 | Granular execution plan published | Commit `387f622e9501fa09f1b9e929e767bc09aa901421` | None; 240 core + 48 research tasks defined |
| 2026-09-07 | Progress dashboard initialized | Git history | None; planning |
| 2026-12-26..28 | Synced `Yosys 0.72+` (`TwinePool`) and implemented 18 zero-warning C++20 `passes/phoenix/` ASIC solvers (`T0–T18`) | Commits `5edf3c13e`..`c47c00f8a`, `tests/phoenix/run_phoenix_tests.sh` (`19/19` PASS) | Prototype passes verified locally |
| 2026-12-28 | Enabled native C++20 `read_slang` IEEE 1800-2023 frontend + vendored `abc`, built pinned Stock `435977e97` control, hardened C++20 `CAS`/`MAP` passes (`T19–T20`), executed real LibreLane `3.1.1` `mock28` `S0/S1/S2` physical PnR + `BAS/VAL/OLN/CAS/MAP` formal acceptance | [`toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json), [`m0_m1_metrics_summary.json`](docs/asic-roadmap/evidence/m0_m1_metrics_summary.json), `docs/asic-roadmap/evidence/{BAS,VAL,OLN,CAS,MAP}-01..12.md`, `T0–T20` (`21/21` PASS), `audit_asic_progress.py` PASS | **Milestones M0 (`36/36`) & M1 (`24/24`) ACCEPTED (`60 / 240` core tasks)** |
| 2026-12-29 | Implemented C++20 `phoenix_dag_stage`, `phoenix_dag_synth`, `phoenix_rev_audit`, `phoenix_dirty_opt`, `phoenix_cap_sched`, `phoenix_mem_guard`, `phoenix_tim_service`, and `phoenix_phy_context` (`T21–T23`), executed `m2_het_soc8` 4-stage DAG + 500-step `REV` fuzzing + `10k..1M` capacity + `m3_sram_soc` hard-SRAM LibreLane `3.1.1` PnR + 3-corner OpenSTA `2.6.0` + 3-fidelity OpenDB extraction | [`toolchain_lock_v1.json`](docs/asic-roadmap/locks/toolchain_lock_v1.json), [`m2_m3_m4_metrics_summary.json`](docs/asic-roadmap/evidence/m2_m3_m4_metrics_summary.json), `docs/asic-roadmap/evidence/{DAG,REV,OPT,CAP,MEM,TIM,PHY}-01..12.md`, `T0–T23` (`24/24` PASS), `audit_asic_progress.py --selftest-negative` PASS | **Milestones M2 (`36/36`), M3 (`24/24`) & M4 (`24/24`) ACCEPTED (`144 / 240` core tasks)** |
| 2026-12-29 | Implemented C++20 `phoenix_wir_txn`, `phoenix_qor_select`, `phoenix_hie_budget`, `phoenix_fen_elab`, `phoenix_reg_reuse`, `phoenix_phys_eco`, `phoenix_ppa_eval`, and `phoenix_rel_gate` (`T24–T27`, 34 passes total), `apply_validated_openroad_physical_eco` reversible OpenROAD `S3` ECO (`0` TrDRC, `4/4` fault rollbacks, `PASS_PROVED`), `mock7` 2nd-library Pareto sweep, clean `/tmp` cold reproduction, and release docs (`UPSTREAM_PATCH_SERIES.md`, `OPERATOR_RUNBOOK.md`, `RELEASE_ACCEPTANCE_V1.md`) | [`m5_m6_m7_m8_metrics_summary.json`](docs/asic-roadmap/evidence/m5_m6_m7_m8_metrics_summary.json), `docs/asic-roadmap/evidence/{WIR,QOR,HIE,FEN,REG,ECO,PPA,REL}-01..12.md`, `T0–T27` (`28/28` PASS), `audit_asic_progress.py --selftest-negative` PASS | **Milestones M5–M8 ACCEPTED (`240 / 240` core tasks, `20 / 20` workstreams, `9 / 9` milestones; `0 / 48` research)** |
| 2026-12-29 | Implemented 8 opt-in C++20 research passes (`phoenix_r01_portfolio`..`phoenix_r08_stable_eco`, `42` total, `T28–T30`), executed real `R01–R08` experiments with honest empirical outcomes (`R06` inconclusive vs hand-tuned; core defaults unchanged), emitted 48 evidence records (`288` total) | [`RESEARCH_EXPERIMENTS_R01_R08.md`](docs/asic-roadmap/RESEARCH_EXPERIMENTS_R01_R08.md), [`r01_r08_research_summary.json`](docs/asic-roadmap/evidence/r01_r08_research_summary.json), `docs/asic-roadmap/evidence/R01-01..R08-06.md`, `T0–T30` (`31/31` PASS) | **Research R01–R08 ACCEPTED (`48 / 48` research, `240 / 240` core, `8 / 8` concluded)** |
