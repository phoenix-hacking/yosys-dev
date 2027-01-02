# Phoenix `yosys-dev` SOTA v4 Execution Plan (`Waves Y17–Y24` / `M25–M32` / `96` Deliverables)

Strict falsifiable checklist audited by [`tools/audit_sota_v4_deliverables.py`](tools/audit_sota_v4_deliverables.py).

## Wave Y17 (`M25`): 2D-NLDM Slew-Pareto `K=8` Supergate Mapper, Multi-DAG Choices & Exact Slack Area Recovery (`T64–T65`)
- [x] `NLD-01`: Add opt-in `-sota_v4`, `-nldm_pareto`, `-exact_area`, `-phase_opt`, and `-supergates` flags to `phoenix_mch_map` preserving v3 behavior
- [x] `NLD-02`: Filter non-standard ECO/delay/clock/power/level-shifter/gated cells in `MchLib::load` with safe small-library fallback
- [x] `NLD-03`: Attach `StaLibCell` 2D NLDM LUT pointers to `MchCell` and evaluate live bilinear `(in_slew, load_ff)` delay and output slew during forward DP
- [x] `NLD-04`: Propagate dual-phase `(req[u][0], req[u][1])` required times backward through active cells, `is_inv_copy`, `is_acd`, and `leaf_pol_mask`
- [x] `NLD-05`: Implement exact local MFFC reference-count (`deref`/`ref`) area-flow recovery strictly respecting required-time slack budgets
- [x] `NLD-06`: Add bidirectional `HeteroTimer` sizing (upsize critical path, downsize positive-slack cells) beating Stock ABC on both delay and cell count on `mock28` `dp_top`
- [x] `SGP-01`: Fix `build_mch_views` topological ordering via side-vector `equiv_alts` so alternative views evaluate before merge (`choices_added > 0`)
- [x] `SGP-02`: Implement View 1 associative AND/OR (`minv=1`) delay-balanced choice trees for `leaves >= 3`
- [x] `SGP-03`: Implement View 2 distributive & Majority-3 (`MIG`) structural choices plus View 3 XOR/XAG balanced associativity
- [x] `SGP-04`: Enable `-lut_k 8` (`core_k_effective == 8`) wide-cut support with `TruthTable512` and 2-stage ACD (`|X_bound|<=4, |X_free|<=4`)
- [x] `SGP-05`: Add 2-cell composite supergate matching (`NAND2/NOR2/XOR2/MX2` into `AOI/OAI/NAND/NOR`) with internal slew/cap composition
- [x] `SGP-06`: Add post-materialization inverter/bubble cancellation (`INV+INV`, `NAND2B`/`NOR2B`/`MXI2` absorption) and verify `mock7`/`mock3` mapping (`T65`)

## Wave Y18 (`M26`): Cross-Operator Fused Bit-Heap Datapath & Per-Bit Slack-Adaptive Mixed Prefix ILP (`T66–T67`)
- [x] `BHP-01`: Create `passes/phoenix/phoenix_bitheap_datapath.cc` and register in `passes/phoenix/CMakeLists.txt` with zero compiler warnings
- [x] `BHP-02`: Hoist `$mux` over shared addends (`sel ? (m+b) : (m+c) -> m + (sel ? b : c)`) and expand constant/variable `$mul`, `$sub`, and `$shl`
- [x] `BHP-03`: Build unified arrival-weighted bit-heap `cols[0..W-1]` across maximal chains/trees of `$add`/`$sub`/`$mul` with zero intermediate CPAs
- [x] `BHP-04`: Load and truth-table-verify Liberty `CMPR42` cells (`ICO`, `SUM`, `CO`) via `eval_liberty_func_tt512` and compress 4-bit columns directly
- [x] `BHP-05`: Schedule arrival-ordered `$fa`/`$ha` (mapped directly to Liberty `ADDF`/`ADDH` when `-liberty` supplied) so late bits bypass upper tree rows
- [x] `BHP-06`: Prove fused 4-operand MAC (`a*b + c*d + e`) beats Stock ABC on OpenSTA delay and area with `PASS_PROVED` formal LEC (`T66`)
- [x] `PFX-01`: Implement Han-Carlson parallel-prefix adder with exact `step * 2 < W` group-propagate updates (`log2(W)+1` depth, ~50% fewer black cells)
- [x] `PFX-02`: Support per-bit slack-adaptive prefix mode choosing dense Kogge-Stone links on tight columns and relaxed Brent-Kung links on positive-slack columns
- [x] `PFX-03`: Emit alternating-polarity `$_NAND_`/`$_NOR_`/`$_AND_`/`$_OR_`/`$_XOR_` cells for inverter-lean `AOI21`/`OAI21` tech mapping
- [x] `PFX-04`: Implement borrow/carry-only flag-direct prefix comparators for unsigned `$lt`/`$ge`/`$gt`/`$le` (`W >= 8`)
- [x] `PFX-05`: Wire optional delegation flag in `phoenix_eboost_datapath.cc` preserving all Wave Y12 CLI compatibility
- [x] `PFX-06`: Formally prove widths `W = 8, 12, 16, 32` adders, subtract chains, and comparators via `equiv_induct` + `sat -verify` (`T67`)

## Wave Y19 (`M27`): Critical-Path `TI-Resyn`: Shannon/Davio Late-Pin Bypassing & Multi-Node Windowing (`T68–T69`)
- [x] `TIR-01`: Create `passes/phoenix/phoenix_tiresyn.cc` and register in `passes/phoenix/CMakeLists.txt` with live `HeteroTimer` integration
- [x] `TIR-02`: Identify critical stdcell cones (`depth 2..4`, `3..6` leaves) with a dominant late-arriving leaf (`>= 20 ps` gap, `>= 2` stages)
- [x] `TIR-03`: Extract exact `uint64_t` window truth table $F$ from Liberty pin functions and compute cofactors $F_0, F_1$ on $x_{\text{late}}$
- [x] `TIR-04`: Synthesize minimal stdcell cofactors ($0/1$, wire, `INV`, 1..2 Liberty cells) feeding fast Liberty `MX2` select pin driven by $x_{\text{late}}$
- [x] `TIR-05`: Speculatively verify every Shannon push-forward commit via `HeteroTimer` (revert if `new_wpd >= old_wpd - 0.5 ps`)
- [x] `TIR-06`: Emit forward-trail `LRAT` UNSAT proof for committed rewrites verified by `phoenix_proof_cert` (`T68`)
- [x] `MWN-01`: Implement near-critical 2..3 cell window extraction (`<= 5` leaves) with complex Liberty collapse (`AOI21`/`OAI21`/`NAND2B`/`XNOR2`/`MXI2`)
- [x] `MWN-02`: Implement arrival-filtered `ezMiniSAT` `k`-resubstitution restricting divisors to $t_{\text{arr}}(d) \le t_{\text{req}}(v) - \Delta_{\text{gate}} - 5\text{ ps}$
- [x] `MWN-03`: Add `-delay_mode` option to `passes/phoenix/phoenix_postmap_resyn.cc` preserving all Wave Y11 behavior
- [x] `MWN-04`: Enforce non-degrading `HeteroTimer` WNS acceptance gate for area/delay window replacements
- [x] `MWN-05`: Emit structured JSON metrics (`shannon_applied`, `multi_node_applied`, `wpd_before_ps`, `wpd_after_ps`, `lrat_written`)
- [x] `MWN-06`: Verify control/decode critical cone delay reduction and `PASS_PROVED` formal LEC (`T69`)

## Wave Y20 (`M28`): `iSpatial`-Class Spectral `(x,y)` Virtual Placer, `E-Layout` Spatial E-Graphs, Cloning & Pin-Swap (`T70–T71`)
- [x] `SPL-01`: Add `HeteroTimer::set_net_wire_rc_map(...)` in `phoenix_hetero_sta.{h,cc}` enabling zero-disk analytical Steiner RC injection
- [x] `SPL-02`: Create `passes/phoenix/phoenix_ispatial_closure.cc` with Jacobi-preconditioned CG spectral `(x,y)` placer (`<= 80` iters) and die-box anchoring
- [x] `SPL-03`: Implement 2D bin density spreading and RUDY routing-congestion detour scaling into wire `R`, `C`, Pi-model, and Elmore delay
- [x] `SPL-04`: Support `-def_in` component coordinate ingestion and DEF 5.8 `-def_out` export (`UNITS DISTANCE MICRONS 1000`, `DIEAREA`, `COMPONENTS`)
- [x] `SPL-05`: Wire `-spatial` flag into `passes/phoenix/phoenix_diff_phy_opt.cc` preserving all Wave Y13 behavior
- [x] `SPL-06`: Cross-check pre-route vs OpenROAD `v2.0-17598-ga008522d8` post-placement WNS/wirelength on `mock28` (`T70`)
- [x] `ELY-01`: Implement `E-Layout` spatial e-graph associative refactoring on wire-dominated critical cones placing proximate/early pins together
- [x] `ELY-02`: Implement deterministic 2-means spatial sink-clustered critical gate cloning for high-fanout (`>= 4`) wide-span nets
- [x] `ELY-03`: Recompute Steiner RC and `HeteroTimer` after every clone/refactor candidate, reverting unless WNS or TNS strictly improves
- [x] `ELY-04`: Implement exact Liberty truth-table commutative pin-swapping (`eval_liberty_func_tt512`) swapping inputs when delay drops `>= 0.2 ps`
- [x] `ELY-05`: Emit JSON report covering `place_ms`, `rudy_peak`, `elayout_refactors`, `clones_inserted`, `pins_swapped`, `wns_before_ps`, `wns_after_ps`
- [x] `ELY-06`: Verify wire-aware WNS/TNS improvement and `PASS_PROVED` formal LEC on `mock28` (`T71`)

## Wave Y21 (`M29`): Parallel Sharded Lowering, `>64b` AVX-512 Wide Buses, CoW `$mem_v2` SRAMs & Stratified Multi-Clock Wheel (`T72–T73`)
- [x] `SHD-01`: Extend `VcsSigDesc`, `VcsOp`, and `VcsState` with `full_width`, `wide_offset`, `num_words`, `wide_val`, and `wide_xz` preserving `<= 64b` fast path
- [x] `SHD-02`: Implement AVX-512 + scalar multi-word dual-rail 4-state ops (`BUF`, `NOT`, `AND`, `NAND`, `OR`, `NOR`, `XOR`, `XNOR`, `ADD`, `SUB`, `SHL`, `SHR`, `EQ`, `NE`, `LT`, `MUX`, `CONST`)
- [x] `SHD-03`: Implement `> 64b` partial slice extraction/concatenation, wide `VcsFf` sequential capture, and `format_4state_wide`
- [x] `SHD-04`: Implement `VcsSimIR::lower_parallel_sharded(...)` using `WorkStealingPool` with deterministic merge and `parallel_lower_ms` telemetry
- [x] `SHD-05`: Expose `-parallel_lower` flag on `phoenix_vcs_compile` while preserving all existing Wave Y6..Y8 behavior
- [x] `SHD-06`: Verify `512b` wide-bus arithmetic/logic bit-exact match vs `iverilog 12.0` (`T72`)
- [x] `MEM-01`: Implement 4KB-page Copy-on-Write `VcsCowMemState` (`std::shared_ptr<Page>`) with zero-copy clone and write-time page copy
- [x] `MEM-02`: Lower RTLIL `$mem_v2`, `$memrd*`, `$memwr*`, `$meminit*` into `ir.mems` supporting sync/async read/write ports and init images
- [x] `MEM-03`: Lower RTLIL `$dlatch` (`EN`, `D`, `Q`, `EN_POLARITY`) into `ir.latches` converged inside `eval_comb`
- [x] `MEM-04`: Persist dirty CoW memory pages in optional trailing section of `PHXCHK01` checkpoints (`vcs_save_checkpoint`/`vcs_load_checkpoint`)
- [x] `MEM-05`: Implement IEEE 1800 stratified Active/NBA/Observed/Postponed multi-clock scheduler (`-clocks "clk_a:1000,clk_b:1370"`)
- [x] `MEM-06`: Verify `16 MB` CoW SRAM (`< 1 ms` checkpoint), `$dlatch`, and dual-async-clock CDC FIFO bit-exact vs `iverilog 12.0` (`T72`, `T73`)

## Wave Y22 (`M30`): Reg-Allocated 2/4-State AVX-512 JIT, Intra-Design `ARMOR`/`Dedup`/`ESSENT` Jumps & True `SimPart` 0-Barrier Multicore (`T74–T75`)
- [x] `RJT-01`: Upgrade `X64Emitter` with symmetric callee-saved prologue/epilogue (`rbx, r12..r15`) and 10-GPR linear-scan live-interval register allocator
- [x] `RJT-02`: Emit native dual-rail 4-state W^X x86-64 JIT (`Jit4sFn(val, xz, dirty)`) eliminating `EVAL_4S_IDX` fallback on 4-state Boolean/mux ops
- [x] `RJT-03`: Emit native compiled `ESSENT` `test/jz` basic-block jumps skipping idle `group_id` spans in 1 CPU cycle
- [x] `RJT-04`: Expose `reg_alloc_hits`, `jit_4state_ops`, and `essent_native_jumps` telemetry in `phoenix_vcs_compile` / `phoenix_vcs_sim`
- [x] `RJT-05`: Implement `run_armor_intra_design_sim` packing 8 structurally isomorphic single-testbench tiles into AVX-512 `__m512i` lanes + `Dedup` stats
- [x] `RJT-06`: Verify reg-alloc 2/4-state JIT and intra-design `ARMOR` bit-exactness vs scalar ref and speedup over SOTA v2 mem-JIT (`T74`)
- [x] `SMP-01`: Remove serial `ir.eval_comb(front)` bottleneck from `vcs_partitioner.cc` and trace full fanin cones back to `FF.q`/`PI` (no 256-op cap)
- [x] `SMP-02`: Respect `max_rep_pct` cleanly (`0` mid-cycle barriers when full cone fits; level-0 shared prefix with `<= 1` barrier otherwise)
- [x] `SMP-03`: Compile each `SimPart` partition's `owned_ops` into its own native W^X x86-64 JIT thunk (`VcsGear1Jit`)
- [x] `SMP-04`: Build persistent lock-free sense-reversing atomic barrier thread pool (`alignas(128)` worker slabs, zero per-cycle thread spawns)
- [x] `SMP-05`: Guarantee 100% deterministic bit-exact checksum identity across `T = 1, 2, 4` on multi-tile sequential designs
- [x] `SMP-06`: Benchmark head-to-head vs Stock Yosys `sim`, Stock Yosys `cxxrtl -O3`, and `verilator 5.020 -O3` (`T75`)

## Wave Y23 (`M31`): Spatial `GEM` Virtual-VLIW GPU Compiler, SAT-Exact `+xprop=exact_sat` & Dynamic UPF `NLP` Sim (`T76–T77`)
- [x] `GMV-01`: Add `GemVliwInstr`, `GemVliwResult`, and `run_gem_vliw_spatial_sim` in `backends/phoenix_sim/vcs_gpu_gem.{h,cc}` keeping `T45` intact
- [x] `GMV-02`: Compile real `VcsSimIR` DAGs into levelized 3-input Boolean LUT (`lut3_imm8`) VLIW bundles folding AND/OR/XOR/MUX/NAND/NOR cones
- [x] `GMV-03`: Pack VLIW bundles into bank-conflict-free `128 x uint64_t` (`8,192b`) local-SRAM clusters for OpenCL `gem_vliw_spatial_eval`
- [x] `GMV-04`: Maintain AVX-512 / scalar execution parity path and expose `-spatial_vliw` flag on `phoenix_vcs_gem`
- [x] `GMV-05`: Cross-check every final PO bit between spatial `GEM` VLIW execution and CPU scalar reference (`cpu_mismatches == 0`)
- [x] `GMV-06`: Verify `pcie_lcrc32_calc` and multi-tile MAC spatial `GEM` VLIW execution (`T76`)
- [x] `XPR-01`: Create `backends/phoenix_sim/vcs_xprop_nlp.cc` and register in `backends/phoenix_sim/CMakeLists.txt` (`phoenix_vcs_xprop_nlp`)
- [x] `XPR-02`: Implement `+xprop=exact_sat` bounded-cone (`<= 128` ops) `ezMiniSAT` checks healing false reconvergent `tmerge` `X` bits (`false_x_healed`)
- [x] `XPR-03`: Identify minimal root-cause `X` source signal(s) for every genuine `X` output (`true_x_kept`)
- [x] `XPR-04`: Parse dynamic IEEE 1801 UPF directives (`create_power_domain`, `set_isolation`, `set_retention`, `power_step`)
- [x] `XPR-05`: Enforce cycle-by-cycle `OFF` corruption, missing-isolation boundary assertions, and `SAVE -> OFF -> ON -> RESTORE` retention checks
- [x] `XPR-06`: Verify `100%` false-X healing, true-X root-cause attribution, and UPF isolation/retention bug detection (`T77`)

## Wave Y24 (`M32`): Coverage-Guided `QF_BV` CRV, Glushkov SVA + `Sim-to-BMC`, Full `cocotb` VPI & Zero-I/O `VcsEngine->Synthesis` PPA Signoff (`T78–T79`)
- [x] `CRV-01`: Upgrade `SvaNfaProp` in `vcs_sva_cov.cc` for `##[a:$]`, `[*a:b]`, `throughout`, `$past`, `$stable`, `$changed`, and `disable iff`
- [x] `CRV-02`: Implement `-crv_guided` `ezMiniSAT` greybox `QF_BV` coverage-directed stimulus reporting `prng_cycles_to_target` vs `guided_cycles_to_target`
- [x] `CRV-03`: Implement `-handoff_bmc <ckpt.phxchk> -bmc_depth K` loading `PHXCHK01` checkpoint state into `ezMiniSAT` BMC safety verification
- [x] `CRV-04`: Export full `cocotb`-compatible VPI callbacks (`vpi_register_cb`, `vpi_remove_cb`, `vpi_get_time`, `vpi_iterate`, `vpi_scan`, `vpi_free_object`, `vpiVectorVal`, `vpiBinStrVal`)
- [x] `CRV-05`: Export SV open-array helpers (`svLow`, `svHigh`, `svLength`, `svGetArrayPtr`) and dispatch `cbStartOfSimulation`/`cbValueChange`/`cbAfterDelay`/`cbReadOnlySynch`/`cbEndOfSimulation`
- [x] `CRV-06`: Verify Glushkov SVA, `QF_BV` CRV speedup, `PHXCHK01->BMC` handoff, and live compiled VPI callback `.so` (`T78`)
- [x] `PPA-01`: Create `passes/phoenix/phoenix_sim_ppa_opt.cc` integrating `HeteroTimer` and in-memory `VcsSimIR` (`zero_saif_io: true`)
- [x] `PPA-02`: Compute per-net functional toggle activity plus `-sdf_glitches` arrival-skew inertial glitch/hazard counts
- [x] `PPA-03`: Execute slack-preserving cell downsizing, high-toggle commutative pin-swapping, and ICG bank candidate extraction
- [x] `PPA-04`: Add opt-in `"sota_v4_ppa_vcs"` mode to `integrations/openlane/phoenix_librelane_plugin.py` leaving all 4 prior routes untouched
- [x] `PPA-05`: Build `tools/run_sota_v4_8wave_benchmarks.py` emitting JSON summary, `stock_vs_sota_v4_report.md`, and 96 receipts across `mock55..mock3` & `5/5` prod IPs
- [x] `PPA-06`: Verify `>= 15%` dynamic+glitch+leakage power reduction at non-degraded WNS, `PASS_PROVED` LEC, `80/80` tests, and `4/4` strict audits (`T79`)
