# Phoenix Yosys-Dev Release Acceptance Record — v1.0 (`REL-12`)

- **Repository:** `phoenix-hacking/yosys-dev`
- **Core Acceptance:** **240 / 240** core tasks across **20 / 20** workstreams (`BAS..REL`) and **9 / 9** milestones (`M0..M8` `ACCEPTED`).
- **Research Program:** **0 / 48** stretch R&D tasks (`R01..R08`) — explicitly separated from core production acceptance; no research hypothesis promotion claimed.
- **Control Baseline:** Stock upstream Yosys `435977e97008578a4532da60e70f75b5e88d076d` (tree `619f1ede8b8fb31305838ed2593f0d06058f2c67`).
- **Physical Toolchain:** LibreLane `v3.1.1`, OpenROAD `v2.0-17598-ga008522d8`, standalone OpenSTA `2.6.0`, KLayout Python `0.30.14` / CLI `0.28.16`, native C++20 `read_slang` + vendored `abc` (`87a6f1a`), 34 zero-warning Phoenix C++20 passes.

## Accepted capability envelope

1. **Reproducible baseline, oracle & LibreLane handoff (`M0`):** Matched `stock_clean` / `fork_clean` / `fork_incremental` lanes, non-vacuous formal equivalence oracle rejecting `5/5` seeded mutants, strict `PHOENIX_YOSYS_EXPECTED_SHA256` verification.
2. **Failure-safe CAS & mapping reuse (`M1`):** `phoenix.cas.manifest.v1`, `flock` atomic publish, corruption eviction, `mapper_executions == 0` on warm hit.
3. **4-stage DAG, revision tracking & dirty optimization (`M2`):** Boundary-summary invalidation, `500`-step mutation differential fuzzer (`0` mismatches), fixed-point dirty-module queue.
4. **Capacity & strict ASIC memory policy (`M3`):** `10k`/`100k`/`1M` hierarchical inventory, memory-budgeted deterministic scheduler, strict pre-lowering flop-explosion blocking, `sram_mock28_256x64m8_1rw` LEF/Liberty/Verilog validator.
5. **Timing & physical-context contracts (`M4`):** 3-corner OpenSTA `2.6.0` + SPEF contract with orphan-SDC blocking and `0.000 ps` fresh diff; 3-fidelity OpenDB snapshot extractor with 5/5 stale-context rejections.
6. **Word-level transactional IR & QoR selection (`M5`):** Bitvector-safe region extraction/roundtrip, transactional rollback, SAT equivalence gating, feasibility-first multi-scenario Pareto candidate selection (`phoenix_wir_txn`, `phoenix_qor_select`).
7. **Hierarchical budgets, incremental elaboration & regional reuse (`M6`):** Per-instance timing budgets, compilation-unit dependency tracking with clean-frontend fallback, within-module cutpoint region reuse (`phoenix_hie_budget`, `phoenix_fen_elab`, `phoenix_reg_reuse`).
8. **Validated bounded physical ECO (`M7`):** Pre-CTS combinational standard-cell ECO envelope (`phoenix_phys_eco` + `apply_validated_openroad_physical_eco`) with isolated OpenDB copy, local legalization, changed-net RC invalidation, routing/SPEF/3-corner OpenSTA, Yosys SAT proof against `B` RTL, and deterministic rollback on `mid_edit`/`legalize`/`timing`/`route` faults.
9. **Held-out PPA evaluation & hardening (`M8`):** Second-library (`mock7`) + held-out benchmark split, matched Pareto sweep, 6-way ablation report, clean `/tmp` cold reproduction (`phoenix_ppa_eval`, `phoenix_rel_gate`), `REL-09` automated audit.

## Explicit non-claims & residual blockers

- **Commercial parity is NOT claimed**; all performance/QoR comparisons are measured against the pinned stock upstream Yosys `435977e97` control.
- **Silicon qualification is NOT claimed** (`LITERATURE_STANDIN_PRE_SILICON`, `ESTIMATED_NOT_MEASURED`); PDK models are research-literature stand-ins pending physical wafer telemetry.
- Post-CTS, sequential, macro-boundary, clock-tree, power-domain, and top-port-interface edits remain outside the `M7` ECO envelope and trigger `FALLBACK_FULL_REBUILD`.
- Stretch R&D tracks `R01..R08` (`0/48`) remain unpromoted.
