# Phoenix `yosys-dev` SOTA v2 Execution Plan (8 Waves: `Y1–Y8` / Milestones `M9–M16`)

Version: 2.0 · Created: 2027-01-02 · Repository: `phoenix-hacking/yosys-dev`.

**Start here:** [SOTA v2 progress dashboard](SOTA_V2_PROGRESS.md) · [Completed M0–M8 & R01–R08 dashboard](ASIC_PROGRESS.md) · [Hardware & ISA lock v2](docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json) · [8-Wave Deliverables Manifest](docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json).

---

## 1. Mission, Baseline Anchor, and Non-Negotiable Scope

Upgrade `phoenix-hacking/yosys-dev` beyond its accepted `M0–M8` (`240 / 240` core tasks), `R01–R08` (`48 / 48` research tasks), and `T0–T31` (`32 / 32` tests) baseline into an **`100M+`-gate, heterogeneous (`AVX2` / `AVX-512` + `OpenCL` / `CUDA` GPU), physical-timing-driven synthesis and Synopsys VCS-class compiled verification suite**.

### Non-Negotiable Invariants
1. **Zero Regression on `M0–M8` & `R01–R08`:** `python3 -B tools/audit_asic_progress.py --selftest-negative` and `tests/phoenix/run_phoenix_tests.sh` (`T0–T31`) must pass after every wave.
2. **Pure C++20 & Deterministic Scalar Fallback:** Clean `-std=c++20 -Wall -Wextra -Werror` compilation (`0` warnings). Every `AVX2`, `AVX-512`, `OpenCL`, and `CUDA` kernel must pass differential bit-exact netlist and cycle-by-cycle simulation checks against the C++20 `Scalar` reference tier.
3. **Zero GUI Frontend Files:** `0` frontend UI files (`.html`, `.css`, `.js`, `.ts`, `.jsx`, `.tsx`, `.vue`, `.svelte`, `.qml`, `.ui`) anywhere in `yosys-dev`.
4. **Evidence-Backed Acceptance Discipline:** Checkboxes `[x]` represent **ACCEPTED** deliverables only. Every checked `[x]` item requires a verified evidence receipt at `docs/sota-v2-roadmap/evidence/<TASK-ID>.md` referencing `accel_hardware_lock_v2.json` (`sha256:789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`), exact commands, 64-hex input/output SHA-256 digests, and measured speedup/QoR metrics audited by `python3 -B tools/audit_sota_v2_deliverables.py --selftest-negative`.

---

## 2. Eight-Wave Architecture & Dependency DAG (`Waves Y1–Y8`)

| Wave | Milestone | Workstreams | Deliverables | Target Engineering Outcome |
| :--- | :--- | :--- | ---: | :--- |
| **Wave Y1** | `M9` | `ARN`, `PAR` | 12 | `16 B/node` CSR/SoA `FlatGraphArena`, `PackedSigChunk`, sharded `IdString`, Chase-Lev work-stealing & `AVX-512`/`OpenCL`/`CUDA` runtime dispatch (`T32–T33`) |
| **Wave Y2** | `M10` | `FRG`, `RWR` | 12 | `512`-way `vpternlogq` AVX-512 & `65,536`-way GPU FRAIGing, ODC SAT-sweeping, and `DACPara` level-parallel AIG/MIG/XAG rewriting + choice DAGs (`T34–T35`) |
| **Wave Y3** | `M11` | `CUT`, `NPN` | 12 | Vectorized `K=6..9` `__m512i` priority-cut enumeration, `AVX-512VBMI`/`GFNI` NPN matching, depth-3 Liberty supergates & dual-output `HA`/`FA`/`CSA` mapper (`T36–T37`) |
| **Wave Y4** | `M12` | `STA`, `RCX` | 12 | Embedded `Phoenix::HeteroTimer`: 16-arc/instr AVX-512 & GPU NLDM + CCS Pi-model + Flute/2-pole Arnoldi RC + 10-corner POCV/CPPR `< 0.2 ms` incremental STA (`T38–T39`) |
| **Wave Y5** | `M13` | `ESN`, `LRS` | 12 | `HeteroTimer`-coupled `E-Syn` delay/congestion E-graph extraction, continuous Lagrangian `\lambda`-gate sizing + Multi-Vt, van Ginneken cloning & skew/hold retiming (`T40–T41`) |
| **Wave Y6** | `M14` | `VIR`, `JIT` | 12 | `Phoenix::VcsEngine` Core: `read_slang` SV-2023 lowering, branchless dual-rail `(val, xz)` 4-state + 2-state prover, `< 0.5 s` W^X JIT + 256-shard native cache & `ARMOR`/`ESSENT` (`T42–T43`) |
| **Wave Y7** | `M15` | `SLP`, `GEM` | 12 | `Phoenix::VcsEngine` Turbo: cross-instance `AVX-512` SLP & bit-slicing, `RepCut`/`SimPart` 0-barrier multicore fibers & `GEM` 8192-bit GPU boomerang + `65k`-stream fault engine (`T44–T45`) |
| **Wave Y8** | `M16` | `VRF`, `VRL` | 12 | Full VCS Signoff Parity: IEEE 1497 SDF timing wheel + glitch/setup/hold, bit-NFA SVA + SIMD coverage, `svdpi.h`/`vpi_user.h` + CoW checkpoints, async LZ4/Zstd FST & `10M+`-gate SoC signoff (`T46–T47`) |
| **Total** | **`M9–M16`** | **`16` Streams** | **96** | **Beyond-commercial synthesis QoR (`mock55..mock3`) & Synopsys VCS-class compiled verification** |

```mermaid
flowchart TD
    Y1["Wave Y1 (M9): FlatGraphArena + PackedSigChunk + Work-Stealing + SIMD/GPU Dispatch"]
    Y2["Wave Y2 (M10): AVX-512 & GPU FRAIG + ODC SAT Sweeper + Parallel DAG Rewrite"]
    Y3["Wave Y3 (M11): Vectorized K=6..9 Priority-Cut & Dual-Output NPN Supergate Mapper"]
    Y4["Wave Y4 (M12): Embedded HeteroTimer (10-Corner CSR NLDM/CCS + Arnoldi RC + POCV)"]
    Y5["Wave Y5 (M13): Delay-Aware E-Syn + Lagrangian Gate Sizer/Multi-Vt + Skew/Hold Retimer"]
    Y6["Wave Y6 (M14): Phoenix::VcsEngine 2/4-State IR + Sub-Second JIT + ARMOR/ESSENT"]
    Y7["Wave Y7 (M15): AVX-512 SLP Vectorizer + RepCut 0-Barrier Multicore + GEM GPU Boomerang"]
    Y8["Wave Y8 (M16): IEEE 1497 SDF + SVA/Coverage + DPI-C/VPI + Async FST + 10M+ SoC Signoff"]

    Y1 --> Y2 --> Y3 --> Y5
    Y1 --> Y4 --> Y5
    Y4 --> Y3
    Y1 --> Y6 --> Y7 --> Y8
    Y4 --> Y8
    Y5 --> Y8
```

---

## 3. Wave-by-Wave Deliverables Checklist (`96` Tasks Across `Waves Y1–Y8`)

### Wave Y1 (`M9`): Ultra-Scale `100M+`-Gate Kernel, CSR/SoA Arena & Heterogeneous Build Dispatch
**Deliverable Files:** `kernel/flat_arena.h`, `kernel/flat_arena.cc`, `kernel/packed_sig.h`, `kernel/work_stealing_pool.h`, `kernel/phoenix_accel.h`, `kernel/phoenix_accel.cc`, `CMakeLists.txt`, `tests/phoenix/run_sota_v2_tests.sh` (`T32–T33`).

#### Workstream `ARN` — `16 B/Node` CSR/SoA `FlatGraphArena`, `PackedSigChunk` & Zero-Copy `mmap`
- [ ] `ARN-01`: Implement 64-byte cache-line-aligned SoA `Phoenix::FlatGraphArena` (`<= 16 B/node` core footprint: `node_op`, `node_flags`, `fanin_edge_begin`, `fanout_count_lvl`, `equiv_or_choice`, complemented-LSB `fanin_lit`) in `kernel/flat_arena.{h,cc}`.
- [ ] `ARN-02`: Implement `O(V + E)` radix-counted lazy `fanout_csr` builder, topological levelizer, and MFFC root indexer over `FlatGraphArena` without pointer chasing.
- [ ] `ARN-03`: Implement `Phoenix::PackedSigChunk` (`16 B` interval slice `(wire_id, lo, width, stride_or_const)`) in `kernel/packed_sig.h`, eliminating eager per-bit `std::vector<RTLIL::SigBit>` expansion on 64–4096-bit buses.
- [ ] `ARN-04`: Implement bi-directional `FlatGraphArena <-> RTLIL::Module` lazy coherency bridge (`phoenix_arena_sync`) preserving UPF power-domain tags, `keep`/`dont_touch` attributes, and hard macro blackboxes.
- [ ] `ARN-05`: Implement zero-copy `mmap` (`MAP_SHARED` / `64B`-aligned header + CRC64/SHA-256) `.phx_arena` stage checkpointing integrated with `phoenix_dag_stage.cc`.
- [ ] `ARN-06`: Verify `<= 200 MB` arena memory footprint and `< 1.5 s` roundtrip on `10M`-node tiled SoC graphs (`T32`).

#### Workstream `PAR` — Sharded `IdString`, Epoch `SigMap`, Chase-Lev Pool & Multi-ISA/GPU Dispatch
- [ ] `PAR-01`: Implement 64-shard lock-free read / thread-local bump-slab `IdString` interning with deterministic barrier ID assignment for parallel module elaboration and pass execution.
- [ ] `PAR-02`: Implement monotonic `conn_epoch_`-tracked O(1) incremental `SigMap` union-find array inside `RTLIL::Module`, eliminating redundant per-pass `SigMap` rebuilds.
- [ ] `PAR-03`: Implement lock-free Chase-Lev circular atomic `WorkStealingPool` (`kernel/work_stealing_pool.h`) with deterministic lexicographic commit reduction across `-j 1..128` threads.
- [ ] `PAR-04`: Upgrade `CMakeLists.txt` with `YOSYS_ENABLE_THINLTO`, `YOSYS_ENABLE_SIMD_DISPATCH` (`baseline`, `avx2+bmi2+fma`, `avx512f+bw+vl+vbmi+vpopcntdq+gfni`), `YOSYS_ENABLE_OPENCL` (`dlopen` ICD), and `YOSYS_ENABLE_CUDA`.
- [ ] `PAR-05`: Implement `Phoenix::AccelContext` (`kernel/phoenix_accel.{h,cc}`) with runtime CPUID/OpenCL/CUDA probing (`phoenix_accel_probe`), persistent pinned/SVM device memory pools, and `-accel auto|cuda|opencl|avx512|avx2|scalar` override.
- [ ] `PAR-06`: Verify bit-identical SHA-256 outputs across `-j 1`, `-j 4`, `-j 16`, `-j 32` and across `scalar`, `avx2`, `avx512`, and `opencl` (`pocl` `cpu-skylake-avx512`) backends (`T33`).

---

### Wave Y2 (`M10`): Bit-Parallel `AVX-512` & GPU FRAIGing, ODC SAT-Sweeping & Parallel DAG Rewriting
**Deliverable Files:** `passes/phoenix/phoenix_simd_fraig.cc`, `passes/phoenix/phoenix_gpu_rewrite.cc`, upgraded `passes/phoenix/phoenix_mig_xag.cc` (`T34–T35`).

#### Workstream `FRG` — `512`-Way `vpternlogq` AVX-512 & `65,536`-Way GPU FRAIG + ODC SAT Sweeper
- [ ] `FRG-01`: Implement `512`-pattern/instruction `AVX-512` (`_mm512_ternarylogic_epi64`) and `256`-pattern `AVX2` bit-parallel combinational & toggle-seeded wave simulator over `FlatGraphArena` (collapsing 3-input `AIG`/`MIG`/`XAG`/`MUX2` cones into 1 instruction).
- [ ] `FRG-02`: Implement `65,536`-pattern OpenCL/CUDA wavefront bit-parallel simulation kernel with persistent device-resident `FlatGraphArena` buffers.
- [ ] `FRG-03`: Implement vectorized 64-byte simulation signature hashing and incremental equivalence-class splitting (`> 99%` non-equivalent pair filtering prior to SAT).
- [ ] `FRG-04`: Implement depth-4 Observability Don't-Care (ODC) bitmask propagation via `vpternlogq` to prune unobservable equivalence candidates.
- [ ] `FRG-05`: Implement portfolio parallel incremental CDCL SAT miter sweeping over surviving equivalence classes with dynamic `512`-bit counterexample (`CEX`) feedback re-simulation.
- [ ] `FRG-06`: Verify `>= 10x` speedup vs. scalar FRAIG and `PASS_PROVED` inductive equivalence across `ate`, `memory`, `pcie`, and `phoenix_quad_rv32imc_soc` (`T34`).

#### Workstream `RWR` — `DACPara` / `NovelRewrite` Level-Parallel AIG/MIG/XAG Rewriting & Choice Graphs
- [ ] `RWR-01`: Implement parallel conflict-free Maximum Fanout-Free Cone (MFFC) wave partitioning over `FlatGraphArena` via atomic label propagation.
- [ ] `RWR-02`: Precompile 4-input AIG (222 NPN classes) and MIG/XAG minimum-area and minimum-depth replacement subgraphs into compact constant-cache tables.
- [ ] `RWR-03`: Implement parallel shared-node gain evaluation $\Delta G(v) = |MFFC(v)| - |Subgraph_{shared}(v')|$ across AVX-512 worker threads and OpenCL/CUDA warps against read-only structural hash snapshots.
- [ ] `RWR-04`: Implement deterministic node-ID-ordered non-conflicting graph commit, parallel refactoring (`K<=12` reconvergent cones), and logarithmic tree balancing (`phoenix_gpu_rewrite`).
- [ ] `RWR-05`: Implement lossless structural choice linked-lists (`equiv_or_choice` in `FlatGraphArena`, `&synch2`/`dch`-class) with cycle-freedom guards and zero external `abc` process forks.
- [ ] `RWR-06`: Verify deterministic bit-identical netlists across thread/GPU tiers, `0` external `abc` invocations, and `PASS_PROVED` equivalence (`T35`).

---

### Wave Y3 (`M11`): Vectorized `K=6..10` Priority-Cut, NPN Boolean Matching & Dual-Output Supergate Mapper
**Deliverable Files:** `passes/phoenix/phoenix_supergate_lib.h`, `passes/phoenix/phoenix_supergate_lib.cc`, upgraded `passes/phoenix/phoenix_cut_mapper.cc` (v2), upgraded `passes/phoenix/phoenix_csa_share.cc` (`T36–T37`).

#### Workstream `CUT` — Vectorized `K=6..9` `__m512i` Priority-Cut Enumeration Over Choice DAGs
- [ ] `CUT-01`: Implement `8`-cuts-per-`__m512i` 64-bit bloom-signature union (`_mm512_or_si512`) and parallel cardinality pruning (`_mm512_popcnt_epi64(sig) <= K`) supporting `K=4..9` (`P=8..16` priority cuts/node).
- [ ] `CUT-02`: Implement vectorized cut truth-table evaluator (`8 × uint64_t` parallel truth tables for `K=6`; single `__m512i` 512-bit truth table for `K=9`) using `vpternlogq` and `vpermb`.
- [ ] `CUT-03`: Upgrade forward cut enumeration to traverse `FlatGraphArena` structural choice lists (`equiv_or_choice`), eliminating structural bias between algebraic, ripple, and balanced cones.
- [ ] `CUT-04`: Implement 3-round slack-budgeted `area_flow` + `exact_local_mffc_area` + `input_pin_cap` recovery rounds with fanout-load-aware drive-strength pre-selection.
- [ ] `CUT-05`: Implement multi-threaded MFFC-partitioned technology mapping across independent cones with `>= 1.0M` gates/s throughput on 16-core AVX-512.
- [ ] `CUT-06`: Verify `-8%` to `-14%` delay/area QoR gain over scalar `K=4` `phoenix_cut_map` across `mock55..mock3` with `0` unmapped `$` internal cells (`T36`).

#### Workstream `NPN` — `AVX-512VBMI`/`GFNI` Semi-Canonical NPN & Dual-Output Arithmetic Supergates
- [ ] `NPN-01`: Implement hardware-accelerated Boolean cofactor weight signature `(popcnt(f), popcnt(f_{x_i}), popcnt(f_{\bar{x}_i}))` and variable swap/phase canonicalizer using `AVX-512VBMI` (`_mm512_permutexvar_epi8`) and `GFNI` (`_mm512_gf2p8affine_epi64_epi8`).
- [ ] `NPN-02`: Implement `phoenix_supergate_gen` (`phoenix_supergate_lib.{h,cc}`) compiling `mock55..mock3` Liberty libraries (`SVT`/`LVT`/`ULVT`/`HVT`) into depth-3 composite supergates (`INV`, `NAND/NOR`, `AOI/OAI`, `MUX`, `XOR/XNOR`, `MAJ`).
- [ ] `NPN-03`: Implement **dual-output cell extraction & joint `(Cout, Sum)` cut-pair matching** for Liberty half-adders (`HA`), full-adders (`FA`), and `3:2`/`4:2` carry-save compressors (`CSA`), wired directly to `phoenix_csa_share.cc`.
- [ ] `NPN-04`: Implement pin-to-pin Liberty intrinsic delay + slewed drive-resistance lookup per supergate input pin (distinguishing fast outer vs. slow inner CMOS stack pins).
- [ ] `NPN-05`: Cache compiled `.phx_sglib` supergate tables in `SharedLibertyRegistry` + content-addressed `phoenix_map_cache.cc` (`0 ms` warm reload).
- [ ] `NPN-06`: Verify 100% formal equivalence (`equiv_simple` + `equiv_induct`) across `mock55`, `mock28`, `mock16`, `mock12`, `mock7`, and `mock3` stdcell libraries including dual-output `FA`/`HA` instantiation (`T37`).

---

### Wave Y4 (`M12`): Embedded `HeteroTimer` — CPU-AVX512 & GPU Flattened-CSR 10-Corner Incremental STA
**Deliverable Files:** `passes/phoenix/phoenix_hetero_sta.h`, `passes/phoenix/phoenix_hetero_sta.cc`, upgraded `passes/phoenix/phoenix_tim_phy.cc` (`T38–T39`).

#### Workstream `STA` — Flattened-CSR `AVX-512` & GPU NLDM + CCS Multi-Corner Delay Engine
- [ ] `STA-01`: Design flattened-CSR pin/arc timing graph (`Phoenix::HeteroTimer` in `phoenix_hetero_sta.{h,cc}`) packing 10-corner `(early/late × rise/fall)` slew, arrival time (`AT`), required time (`RAT`), and slack into contiguous 64B-aligned `float` SoA arrays.
- [ ] `STA-02`: Implement `16`-arc/instruction `AVX-512` (`_mm512_fmadd_ps`) 2D bilinear/bicubic **NLDM** `(input_slew, C_load)` table interpolator for cell delay and output transition.
- [ ] `STA-03`: Implement **CCS (Composite Current Source)** 2-capacitance $(C_1, C_2, R_{\pi})$ Pi-model receiver solver with 2-iteration fixed-point effective capacitance ($C_{\text{eff}}$) convergence.
- [ ] `STA-04`: Implement OpenCL/CUDA level-synchronized full-chip STA forward-`AT` and backward-`RAT` wavefront kernels (`HeteroSTA` / `IncreGPUSTA` architecture) evaluating `1M` gates × 10 corners in `<= 0.4 s`.
- [ ] `STA-05`: Support SDC clock groups, IO delays, false-path / multicycle-path exception bitmasks, and sequential setup/hold/recovery/removal arc checks.
- [ ] `STA-06`: Cross-calibrate `HeteroTimer` against standalone OpenSTA `2.6.0` across `mock55..mock3` 10-corner MCMM views, verifying `<= 1.5%` stage-delay correlation delta (`T38`).

#### Workstream `RCX` — Analytical Steiner/Arnoldi RC, Statistical POCV/CPPR & `< 0.2 ms` COI Updates
- [ ] `RCX-01`: Couple `HeteroTimer` directly to live analytical placement `(x, y)` coordinates (`FlatGraphArena::phys_xy_um_q4` / OpenDB `.odb`), building fast Flute/HV rectilinear Steiner trees per net.
- [ ] `RCX-02`: Implement layer-aware `mock55..mock3` $(r_w, c_w)$ parasitic extraction with Elmore + **2nd-order Arnoldi moment-matching** wire delay and receiver slew degradation (plus direct `.spef` ingestion when post-route parasitics exist).
- [ ] `RCX-03`: Implement **POCV / LVF** statistical timing propagation ($\mu_v$, $\sigma_v^2 = \sigma_{u^*}^2 + \sigma_{\text{arc}}^2$) evaluating $3\sigma$ early/late quantile slacks.
- [ ] `RCX-04`: Implement Common Path Pessimism Removal (**CPPR**) credit calculation across shared launch/capture clock tree ancestors.
- [ ] `RCX-05`: Implement dirty-bit levelized Cone-of-Influence (**COI**) incremental `AT`/`RAT` propagation (`INSTA`-style) achieving `<= 0.15 ms` slack updates on `500`-gate local synthesis mutations.
- [ ] `RCX-06`: Verify microsecond incremental COI exactness (`0.000 ps` drift vs. full `HeteroTimer` recompute) and electrical max-slew/max-cap violation guards (`T39`).

---

### Wave Y5 (`M13`): Physical-Aware Timing Closure — Delay-Aware E-Graphs, Lagrangian Sizing & Skew/Hold Retiming
**Deliverable Files:** `passes/phoenix/phoenix_esyn_qor.cc`, `passes/phoenix/phoenix_lagrangian_sizer.cc`, upgraded `phoenix_egraph_opt.cc`, `phoenix_datapath_retime.cc`, `phoenix_ispatial_mbff.cc` (`T40–T41`).

#### Workstream `ESN` — `E-Syn` / `E-Layout` Delay- & Congestion-Aware E-Graph Datapath Extraction
- [ ] `ESN-01`: Annotate e-classes in `phoenix_esyn_qor.cc` with live `HeteroTimer` arrival-time, area, and RUDY routing-congestion Pareto tuples $(AT(c), \text{Area}(c), \text{RUDY}(c))$.
- [ ] `ESN-02`: Add timing-driven algebraic & datapath rewrite rules (`Mux-Before-Add`, late-operand Ling/Kogge-Stone prefix bypassing, Wallace-to-Balanced tree rotation, Booth-mux hoisting).
- [ ] `ESN-03`: Implement slack-regime primal-dual DAG e-graph extractor (selecting minimum-`AT` architectures on negative-slack cones and maximum-CSE/CSA-shared minimum-area DAGs on positive-slack cones).
- [ ] `ESN-04`: Couple incremental analytical quadratic/force-directed placement updates (`phoenix_ispatial_mbff.cc` v2) with RUDY congestion penalty feedback into cut mapping and E-graph extraction.
- [ ] `ESN-05`: Implement critical-path logic restructuring (`PCR` local physical-context remapping + late-pin transistor-stack permutation on commutative `NAND`/`NOR`/`AOI`/`OAI` gates).
- [ ] `ESN-06`: Verify `>= 10%` datapath critical-path delay reduction on 64-bit MAC/ALU/NoC cones with `PASS_PROVED` word-level equivalence (`T40`).

#### Workstream `LRS` — Continuous Lagrangian `\lambda`-Sizing, Multi-Vt, Cloning & Skew/Hold Retiming
- [ ] `LRS-01`: Implement global **Lagrangian Relaxation (`\lambda`) Gate Sizer** (`phoenix_lagrangian_sizer.cc`) with KKT flow-conservation multiplier projection $\sum_{v \in FO(u)} \lambda_{uv} = \sum_{w \in FI(u)} \lambda_{wu}$.
- [ ] `LRS-02`: Vectorize discrete Liberty cell footprint & **Multi-Vt (`ULVT`/`LVT`/`SVT`/`HVT`)** evaluation via `AVX-512` (`16` candidate drive/Vt variants scored per instruction against Lagrangian arc sensitivity + leakage cost).
- [ ] `LRS-03`: Implement placement-aware **van Ginneken dynamic-programming buffer tree insertion** and physical-cluster **gate cloning** for high-fanout critical nets.
- [ ] `LRS-04`: Upgrade `phoenix_datapath_retime.cc` (v2 `phoenix_skew_retime`) to jointly solve min-period / min-area register movement with **bounded useful clock skew** and **short-path hold-time constraints**.
- [ ] `LRS-05`: Enforce strict UPF multi-voltage domain fences (`phoenix_upf_dft.cc` `ISOLO`/`LVLHL`/`LVLLH`/`SRDFF` boundaries) and emit incremental SAT/IC3 sequential retiming proof certificates.
- [ ] `LRS-06`: Verify `>= 12%` post-PnR `WNS`/`TNS` improvement and `>= 20%` leakage reduction across `mock55`, `mock16`, `mock7`, and `mock3` LibreLane flows with `0` hold and `0` UPF violations (`T41`).

---

### Wave Y6 (`M14`): `Phoenix::VcsEngine` Core — SV-2023 Lowering, 2/4-State Dual-Rail IR & Sub-Second JIT
**Deliverable Files:** `backends/phoenix_sim/CMakeLists.txt`, `backends/phoenix_sim/vcs_ir.{h,cc}`, `backends/phoenix_sim/vcs_jit_compiler.{h,cc}`, `backends/phoenix_sim/vcs_armor_essent.cc` (`T42–T43`).

#### Workstream `VIR` — `read_slang` IEEE 1800-2023 Lowering, Dual-Rail 4-State & 2-State Island Prover
- [ ] `VIR-01`: Design cache-aligned SoA simulation IR (`Phoenix::VcsSimIR` in `backends/phoenix_sim/vcs_ir.{h,cc}`) lowered directly from `read_slang` IEEE 1800-2023 elaborated AST and `FlatGraphArena` (supporting interfaces, packed/unpacked structs, packages, multi-port memories, tri-states, and multiple clock/async-reset domains).
- [ ] `VIR-02`: Implement branchless **Dual-Rail 4-State `(val, xz)`** word & `vpternlogq` SIMD algebra (`0=(0,0)`, `1=(1,0)`, `X=(0,1)`, `Z=(1,1)`) covering bitwise, arithmetic, shift, part-select, `casez`/`casex`, and multi-driver `wand`/`wor`/`tri` resolution.
- [ ] `VIR-03`: Implement VCS-compatible **`+xprop=tmerge|xmerge`** X-optimism vs. silicon-accurate X-pessimism conditional mux and clock-edge X-corruption modes (catching UPF power-shutoff and uninitialized-register X-leaks).
- [ ] `VIR-04`: Implement static **2-State Island Dataflow Prover** automatically stripping the `xz` rail on post-reset synchronous partitions proven free of `X/Z` sources (`2x` register/cache density).
- [ ] `VIR-05`: Implement deterministic feedback-arc-set SCC solver (`Eades-Lin-Smyth` + fixed-point delta loop) handling benign combinational interface/latch loops without race nondeterminism.
- [ ] `VIR-06`: Verify 100% bit-exact 2-state and 4-state (`X`/`Z` + `+xprop`) cycle parity against reference `sim.cc` and `iverilog`/golden testbenches (`T42`).

#### Workstream `JIT` — Sub-Second Zero-Dependency W^X JIT, 256-Shard Native Cache & `ARMOR`/`ESSENT`
- [ ] `JIT-01`: Implement **Gear-1 Instant Compiler** (`vcs_jit_compiler.{h,cc}`): register-allocated compact bytecode + zero-dependency W^X x86-64 machine-code thunk emitter (`< 0.5 s` compile with zero `g++`/`clang++` spawn).
- [ ] `JIT-02`: Implement **Gear-2 Optimizing Native Shard Compiler**: partitions `VcsSimIR` into `64–256` balanced C++20 shards hashed by Merkle structural digests (`< 1.8 s` incremental rebuild on `10M`-gate SoC edits).
- [ ] `JIT-03`: Implement **Module Instance Template Deduplication** emitting a single shared machine-code subroutine per unique module type parameterized by 64B-aligned instance state pointers (`10x–50x` L1I-cache footprint reduction on multi-core SoCs).
- [ ] `JIT-04`: Implement **`ARMOR` (2026) Word-Level Macro-Op Coarsening** fusing multi-operator datapath chains to eliminate CPU frontend instruction-decoder stalls.
- [ ] `JIT-05`: Implement **`ESSENT` Hierarchical Activity-Mask Skipping** guarding quiescent clock-gated and UPF power-gated sub-trees behind O(1) 64-bit dirty bitmasks (`1` branch per inactive domain).
- [ ] `JIT-06`: Verify `< 0.5 s` Gear-1 JIT compile, `< 1.8 s` Gear-2 incremental rebuild, and `>= 4x` single-core simulation speedup over stock `cxxrtl` (`T43`).

---

### Wave Y7 (`M15`): `Phoenix::VcsEngine` Multicore & GPU Turbo — `AVX-512` SLP, `RepCut` Fibers & `GEM` GPU
**Deliverable Files:** `backends/phoenix_sim/vcs_slp_avx512.cc`, `backends/phoenix_sim/vcs_partitioner.cc`, `backends/phoenix_sim/vcs_gpu_gem.{h,cc}` (`T44–T45`).

#### Workstream `SLP` — Intra-Cycle `AVX-512` SLP Vectorizer & `RepCut` 0-Barrier Multicore Partitioner
- [ ] `SLP-01`: Implement **Cross-Instance Isomorphic Tile Vectorizer** (`vcs_slp_avx512.cc`) automatically interleaving `4x–16x` identical module instances (e.g., `4x` RV32IMC cores, DDR5/PCIe lanes, NoC routers) into single `__m512i` SIMD instruction streams.
- [ ] `SLP-02`: Implement **Intra-Cone Bit-Sliced Gate Vectorizer** packing equal-level independent Boolean cones into `512`-bit `vpternlogq` + `vpermb` superwords.
- [ ] `SLP-03`: Implement **`RepCut` (ASPLOS '23) / `SimPart` (Euro-Par '25) Replication-Aided Hypergraph Partitioner** (`vcs_partitioner.cc`) duplicating bounded overlap fanin cones (`<= 15%` replication cap) across $T$ worker cores to eliminate mid-cycle thread barriers.
- [ ] `SLP-04`: Implement cache-line-padded (`alignas(128)` false-sharing-free) double-buffered state commit fibers synchronizing via a **single atomic phase flip per clock edge** across `8–128` CPU threads.
- [ ] `SLP-05`: Implement hardware performance-counter auto-tuner selecting optimal `{1-core ARMOR, AVX-512 SLP, RepCut T-core}` execution tier based on cone size and toggle activity.
- [ ] `SLP-06`: Verify `>= 15x` multicore simulation speedup over stock `cxxrtl` and bit-exact determinism across `1..32` worker threads on `phoenix_quad_rv32imc_soc` (`T44`).

#### Workstream `GEM` — `GEM` (DAC 2025) `8,192`-Bit GPU Boomerang Emulator & `65,536`-Stream Fault Engine
- [ ] `GEM-01`: Implement **`GEM` Boomerang-Layer Compiler** (`vcs_gpu_gem.{h,cc}`) partitioning `10M–100M` gate-level netlists into `8,192`-bit wide virtual Boolean processor blocks mapped to GPU Shared / OpenCL Local Memory (`128 KB`).
- [ ] `GEM-02`: Implement **12-to-14-Level Boomerang Logic Folding** executing deep multi-level gate waves entirely inside on-chip shared memory per global-VRAM synchronization pass.
- [ ] `GEM-03`: Implement GPU-resident SRAM/register-file array evaluation and pinned-DMA PCIe delta I/O streaming for host testbench / DPI co-simulation.
- [ ] `GEM-04`: Implement **`65,536`-Stream Lockstep Batch Regression & ISO-26262 Fault Simulator** (`1` GPU thread = `64` or `512` parallel stimulus/fault universes for stuck-at, transition-delay, and transient SEU fault campaigns).
- [ ] `GEM-05`: Integrate `phoenix_vcs_gpu_emul` with `Phoenix::AccelContext` supporting both CUDA GPUs and OpenCL 3.0 devices (`pocl` `cpu-skylake-avx512` + discrete AMD/NVIDIA GPUs).
- [ ] `GEM-06`: Verify `> 5 × 10^{10}` gate-evaluations/sec batch/fault throughput and 100% cycle-exact match against CPU `VcsEngine` (`T45`).

---

### Wave Y8 (`M16`): Full VCS Verification Signoff Parity & `10M–100M+` Gate Production Qualification
**Deliverable Files:** `backends/phoenix_sim/vcs_sdf_timing.cc`, `backends/phoenix_sim/vcs_sva_cov.cc`, `backends/phoenix_sim/vcs_dpi_vpi.cc`, `backends/phoenix_sim/vcs_fst_stream.cc`, `tools/run_sota_v2_8wave_benchmarks.py` (`T46–T47`).

#### Workstream `VRF` — IEEE 1497 SDF Timing, Bit-Parallel SVA, SIMD Coverage, DPI-C/VPI & Checkpoints
- [ ] `VRF-01`: Implement zero-copy **IEEE 1497 SDF Back-Annotation Engine** (`vcs_sdf_timing.cc`) parsing `MINIMUM:TYPICAL:MAXIMUM` `IOPATH`, `INTERCONNECT`, and conditional delays across 10-corner post-PnR netlists.
- [ ] `VRF-02`: Implement `O(1)` bucketed **Calendar Timing Wheel** (`0.1 ps` precision) with inertial pulse-rejection / transport glitch filtering and `$setup`, `$hold`, `$setuphold`, `$recovery`, `$removal`, and `$width` violation detectors + X-injection.
- [ ] `VRF-03`: Implement **IEEE 1800 SVA Concurrent Assertion Compiler** (`vcs_sva_cov.cc`) lowering `assert/assume/cover property` (`|->`, `|=>`, `##[a:b]`, `[*a:b]`, `$rose`, `$fell`, `$stable`, `$past`, `disable iff`) from `slang` AST into zero-allocation bit-parallel NFA state words.
- [ ] `VRF-04`: Implement **`AVX-512` (`_mm512_popcnt_epi64`) Hardware-Accelerated Coverage Engine** tracking Line, Toggle (`0->1`, `1->0`, `X->Known`), Branch/Case, FSM State/Arc, and Functional Cross-Coverage with JSON/UCIS export (`phoenix_vcs_cov_report`).
- [ ] `VRF-05`: Implement standard **IEEE 1800 `svdpi.h` DPI-C & `vpi_user.h` VPI C ABI** (`vcs_dpi_vpi.cc`) supporting C/C++ testbenches, `cocotb`, and RISC-V Spike co-simulation, plus `< 10 ms` Copy-on-Write (`mmap` state-slab) **`save_checkpoint` / `restore_checkpoint`**.
- [ ] `VRF-06`: Verify post-PnR gate-level + 10-corner SDF timing checks, SVA assertion firing/pass proofs, SIMD coverage accuracy, DPI-C roundtrips, and `< 10 ms` checkpoint restore (`T46`).

#### Workstream `VRL` — Parallel LZ4/Zstd FST+`.pidx` Waveform Streamer & `10M–100M+` Gate Signoff
- [ ] `VRL-01`: Implement lock-free cache-aligned SPSC delta-ring waveform producer + background multi-threaded `AVX-512` bitplane-transposed **LZ4/Zstd FST Streamer** (`vcs_fst_stream.cc` upgrading `libs/fst/fstapi.cc`) achieving `< 5%` full-wave dump overhead.
- [ ] `VRL-02`: Implement memory-mapped hierarchical time-cone random-access index (`.pidx`, Verdi-FSDB-class instant signal/time-window slicing without decompressing whole traces).
- [ ] `VRL-03`: Build `tools/run_sota_v2_8wave_benchmarks.py` exercising end-to-end synthesis + `HeteroTimer` STA + `VcsEngine` RTL & post-PnR SDF gate-level verification across read-only production IPs (`ate`, `memory` DDR5/GDDR7, `pcie`), `phoenix_upf_soc`, and `phoenix_quad_rv32imc_soc`.
- [ ] `VRL-04`: Execute **`10M–50M+`-Gate Tiled SoC Ultra-Scale Benchmark**, verifying `< 4.5 GB` peak synthesis RSS (`<= 16 B/node` arena), `>= 1.0M` gates/s mapping, sub-second `HeteroTimer` STA, and linear `RepCut`/`GEM` simulation scaling.
- [ ] `VRL-05`: Execute LibreLane `v3.1.1` / OpenROAD / OpenSTA `2.6.0` end-to-end `mock55..mock3` QoR signoff comparing `Waves Y1–Y8` (`zero_abc` + `HeteroTimer` + `LRS`) against Stock Yosys `435977e97` (`0` TrDRC, `0` KlDRC, `100%` LVS, `PASS_PROVED` LEC).
- [ ] `VRL-06`: Finalize all 96 `docs/sota-v2-roadmap/evidence/<TASK-ID>.md` receipts, pass `python3 -B tools/audit_sota_v2_deliverables.py --selftest-negative` + `python3 -B tools/audit_asic_progress.py --selftest-negative` + `T0–T47` (`48/48` tests), and publish release signoff report (`T47`).
