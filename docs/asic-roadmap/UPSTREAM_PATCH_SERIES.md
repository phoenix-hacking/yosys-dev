# Upstream Patch Series Inventory (`REL-08`)

Repository: `phoenix-hacking/yosys-dev` · Base upstream anchor: `435977e97008578a4532da60e70f75b5e88d076d` (`Yosys 0.72+`, `TwinePool`, `abc 87a6f1a`, `read_slang` enabled).

## Separable upstreamable patch groups

| Series ID | Scope | Primary files | Upstream status | Notes |
|---|---|---|---|---|
| `UP-01` | Opt-in content-addressed digest & manifest codec (`phoenix.cas.manifest.v1`, `flock` atomic publish) | `passes/phoenix/phoenix_map_cache.cc`, `passes/phoenix/phoenix_analysis_mgr.h` | `READY_FOR_SPLIT` | Zero core `kernel/` ABI breaks; pure C++20 opt-in pass |
| `UP-02` | Revision & analysis sidecar invalidation (`CD_NAMES..CD_UNKNOWN`, shadow pass effect audit) | `passes/phoenix/phoenix_rev_opt.cc`, `passes/phoenix/phoenix_analysis_mgr.h` | `READY_FOR_SPLIT` | Leaves unannotated passes on conservative full invalidation |
| `UP-03` | 4-stage compilation-unit DAG export/import & boundary summaries | `passes/phoenix/phoenix_dag_stage.cc` | `FORK_PLUGIN` | Safe fallback on unclassified passes |
| `UP-04` | ASIC pre-lowering memory guard & macro LEF/Liberty/Verilog consistency checker | `passes/phoenix/phoenix_cap_mem.cc` | `READY_FOR_SPLIT` | Standalone pass; blocks accidental large flop expansion |
| `UP-05` | Multi-corner OpenSTA sidecar contract & 3-fidelity OpenDB physical-context reader | `passes/phoenix/phoenix_tim_phy.cc` | `FORK_PLUGIN` | Decoupled JSON sidecar transport; zero GPLv3 linkage into core |
| `UP-06` | Typed word-level transactional regions & QoR Pareto selector | `passes/phoenix/phoenix_wir_qor.cc` | `FORK_PLUGIN` | Preserves original candidate; formal `$equiv` check before commit |
| `UP-07` | Hierarchical budgets, incremental elaboration & within-module region reuse | `passes/phoenix/phoenix_hie_fen_reg.cc` | `FORK_PLUGIN` | Clean-frontend fallback preserved |
| `UP-08` | Reversible physical ECO manifest generator, PPA evaluator & release gate | `passes/phoenix/phoenix_eco_ppa_rel.cc`, `integrations/openlane/phoenix_librelane_plugin.py` | `FORK_ADAPTER` | LibreLane `3.1.1` + OpenROAD `v2.0-17598` adapter; zero OpenROAD C++ patches |

## Rebase discipline

- Upstream rebases MUST create a newly named benchmark series rather than overwriting historical `m0_m1`, `m2_m3_m4`, or `m5_m6_m7_m8` evidence bundles.
- Upstream status is tracked independently from fork acceptance (`240/240` core tasks).
