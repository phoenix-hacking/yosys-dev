# Phoenix `yosys-dev` SOTA v3 Execution Plan (8 Waves: `Y9–Y16` / Milestones `M17–M24`)

Version: 3.0 · Created: 2027-01-02 · Repository: `phoenix-hacking/yosys-dev`.

**Start here:** [SOTA v3 progress dashboard](SOTA_V3_PROGRESS.md) · [Completed Y1–Y8 SOTA v2 dashboard](SOTA_V2_PROGRESS.md) · [Completed M0–M8 & R01–R08 dashboard](ASIC_PROGRESS.md) · [Math & Formal Lock v3](docs/sota-v3-roadmap/locks/sota_v3_math_lock.json) · [8-Wave Deliverables Manifest v3](docs/sota-v3-roadmap/DELIVERABLES_MANIFEST.json).

---

## 1. Mission & Non-Negotiable Invariants

1. **Zero Regression on `M0–M16` (`T0–T47`):** All `48/48` prior tests and both frozen audits (`audit_asic_progress.py` and `audit_sota_v2_deliverables.py`) must continue passing with `0` errors.
2. **Pure C++20 & 0 Warnings:** Clean compilation in `kernel/`, `passes/phoenix/`, `backends/phoenix_sim/` with runtime `AccelContext` SIMD/GPU dispatch and bit-exact scalar fallback.
3. **Zero GUI Frontend Files:** `0` frontend files anywhere in `yosys-dev`.
4. **Honest Evidence Discipline:** Checkboxes `[x]` represent **ACCEPTED** deliverables backed by real `docs/sota-v3-roadmap/evidence/<TASK-ID>.md` receipts referencing `sota_v3_math_lock.json` (`sha256:b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`), `>= 2` 64-hex digests, and exact measured QoR/runtime metrics audited by `python3 -B tools/audit_sota_v3_deliverables.py --selftest-negative`.

---

## 2. Wave-by-Wave Deliverables Checklist (`96` Tasks Across `Waves Y9–Y16`)

### Wave Y9 (`M17`): Zero-Copy `FlatGraphArena` Pass Substrate & L1-Blocked Sparse SIMD/GPU FRAIG
**Deliverable Files:** `passes/phoenix/phoenix_arena_opt.cc`, `passes/phoenix/phoenix_simd_fraig.cc` (`T48–T49`).

#### Workstream `KRN` — Native Zero-Copy `FlatGraphArena` Combinational Optimizer
- [x] `KRN-01`: Implement `phoenix_arena_opt` operating directly on `Phoenix::FlatGraphArena` (`OP_AIG_AND`, `OP_XAG_XOR`, `OP_MUX2`, `OP_BUF`) without per-cell `RTLIL::dict<>` heap churn.
- [x] `KRN-02`: Implement O(V) open-addressed structural hashing (`strash`) and constant/identity/complement/idempotence algebraic folding.
- [x] `KRN-03`: Implement absorptive & 2-level associative tree balancing directly inside CSR node/edge slabs (`-balance`).
- [x] `KRN-04`: Implement dead-node bitset mark-and-sweep compaction preserving topological order and complemented-LSB literals.
- [x] `KRN-05`: Ensure lossless `extract_arena_from_module` / `commit_arena_to_module` roundtrip preserving `keep`, `dont_touch`, and UPF attributes.
- [x] `KRN-06`: Verify `1M`-node pure-CSR benchmark throughput/RSS and `equiv_induct PASS_PROVED` on real RTL (`T48`).

#### Workstream `BLK` — L1D Wave-Tile Blocking & AVX-512 Sparse Dirty-Cone FRAIG
- [x] `BLK-01`: Add `-l1_blocked` topological wave-tile blocking (`TILE_NODES = 512..1024`) with 64B-aligned `posix_memalign` pattern slabs fitting inside per-core L1D.
- [x] `BLK-02`: Track explicit 1-bit scalar reference evaluation rate alongside 64-bit word-parallel scalar baseline in JSON telemetry.
- [x] `BLK-03`: Add `-sparse_dirty` incremental dirty-cone flag propagation for targeted CEX/mutation re-simulation.
- [x] `BLK-04`: Implement AVX-512 `_mm512_mask_compressstoreu_epi32` dirty-node compaction with bit-exact scalar fallback.
- [x] `BLK-05`: Preserve bit-identical equivalence classes and `PASS_PROVED` inductive proof parity between default, L1-blocked, and sparse-dirty modes.
- [x] `BLK-06`: Verify speedup, Geval/s, `sparse_skip_pct > 0%`, and `equiv_induct PASS_PROVED` (`T49`).

---

### Wave Y10 (`M18`): True `K=6..10` Choice-DAG Supergate Mapper & Ashenhurst-Curtis Delay Decomposition
**Deliverable Files:** `passes/phoenix/phoenix_mch_acd_map.cc`, `passes/phoenix/phoenix_cut_mapper.cc` (`T50–T51`).

#### Workstream `MCH` — Mixed Structural Choices (`MCH`) & True `K=6` Priority-Cut Mapper
- [x] `MCH-01`: Load full 1..6-input combinational stdcells (`INV`, `BUF`, `NAND/NOR/AND/OR 2..4`, `XOR/XNOR`, `MUX`, `AOI/OAI`, `MAJ3`) and dual-output `FA`/`HA` with per-pin NLDM `(d0_ps, r_drive, cap_ff)`.
- [x] `MCH-02`: Construct 3-view `MCH` subject graph (algebraic/CSA-aware, delay-balanced tree, area-minimized NPN4/XOR-factored AIG) merged via 512-bit simulation + exact verification.
- [x] `MCH-03`: Remove `K<=4` clamp in `phoenix_mch_map`, enumerating up to `P=12` priority cuts per node up to `K=6` (`uint64_t` exact truth tables + AVX-512 bloom pruning) over all choice representatives.
- [x] `MCH-04`: Perform exact pin-assignment matching placing the latest-arriving cut leaf on the fastest outer CMOS pin across 1..6-input cells and depth-2 supergates.
- [x] `MCH-05`: Run 4-phase covering (delay-optimal DP, slack-budgeted area-flow, exact local MFFC area recovery, inverter cancellation + live `HeteroTimer` multi-drive sizing).
- [x] `MCH-06`: Strictly beat Stock Yosys `435977e97` (`abc`) in OpenSTA `2.6.0` delay on `mock28` `dp_top` with `zero_abc=True` and `PASS_PROVED` formal LEC (`T50`).

#### Workstream `ACD` — On-the-Fly Ashenhurst-Curtis Boolean Decomposition & Multi-Node Signoff
- [x] `ACD-01`: Implement arrival-sorted support partitioning into early bound set `X_bound` (`<= 4`) and late free set `X_free` (`<= 3`) for wide `K=5..8` critical cuts.
- [x] `ACD-02`: Implement bit-parallel cofactor multiplicity check ($\mu(f; X_{\text{bound}}) \le 2$) detecting disjoint/single-bound functional decompositions.
- [x] `ACD-03`: Synthesize early bound function `g(X_bound)` and 1-stage late gate `H(g, X_free)` directly into PDK library cells with exact delay/area evaluation.
- [x] `ACD-04`: Integrate dual-output `$fa`/`$ha` extraction with `!c->known() || c->input(...)` sink protection so zero fanin cones are dropped.
- [x] `ACD-05`: Wire `-v3_mch_acd` opt-in delegation flag into `phoenix_cut_mapper.cc` without disturbing `M0–M16` default regressions.
- [x] `ACD-06`: Verify `0` unmapped internal cells and `PASS_PROVED` formal LEC across `mock28`, `mock7`, and `mock3` (`T51`).

---

### Wave Y11 (`M19`): Post-Mapping Formal Resynthesis — Craig Interpolation, CODC Transduction & SPFD MaxSAT
**Deliverable Files:** `passes/phoenix/phoenix_postmap_resyn.cc` (`T52–T53`).

#### Workstream `ITP` — Proof-Logging CDCL SAT, Craig Interpolation & CODC Transduction
- [x] `ITP-01`: Implement in-process proof-logging CDCL SAT solver (2-watched literals, 1-UIP conflict analysis, VSIDS, `PART_A`/`PART_B` clause tagging, resolution antecedent DAG).
- [x] `ITP-02`: Emit linear-time checkable `LRAT` proof traces (`-lrat_out`) for every UNSAT miter/dependency proof.
- [x] `ITP-03`: Implement McMillan and Pudlak Craig interpolant circuit extraction from UNSAT functional-dependency proofs $A(\mathbf{x},\mathbf{y}) \land B(\mathbf{x}',\mathbf{y})$.
- [x] `ITP-04`: Map interpolant sub-networks onto PDK stdcells using `SgLibrary`, committing only strict area/delay wins with `HeteroTimer` WNS guard.
- [x] `ITP-05`: Implement 512-bit AVX-512 backward Muroga `CODC` Transduction pruning redundant wires/constants verified by SAT before commit.
- [x] `ITP-06`: Verify `phoenix_postmap_resyn -craig -transduction -lrat_out` reduces mapped cells/area at `0` WNS loss with `PASS_PROVED` LEC (`T52`).

#### Workstream `SPF` — SPFD Information Graphs & Core-Guided Partial MaxSAT Window Resynthesis
- [x] `SPF-01`: Precompute optimal 1-cell and 2-cell standard-cell sub-networks for 4-input `P`-classes from the loaded Liberty library.
- [x] `SPF-02`: Extract exact SPFD distinguishing-pair bitvectors $\Upsilon_v$ on mapped stdcell windows under local don't cares.
- [x] `SPF-03`: Formulate divisor/sub-network covering as weighted Partial MaxSAT solved via iterative UNSAT-core relaxation.
- [x] `SPF-04`: Filter non-critical divisor candidates via 512-bit simulation care masks to keep window resynthesis sub-second.
- [x] `SPF-05`: Commit atomic window replacements preserving sequential boundaries, `keep`/`dont_touch`, and `HeteroTimer` slack.
- [x] `SPF-06`: Verify `-spfd_maxsat` reduces mapped area with `PASS_PROVED` formal equivalence (`T53`).

---

### Wave Y12 (`M20`): `e-boost` Exact ILP E-Graphs, `GOMIL`/Catalan/Ling Datapaths & $\mathbb{Z}_{2^W}$ Groebner SCA
**Deliverable Files:** `passes/phoenix/phoenix_eboost_datapath.cc`, `passes/phoenix/phoenix_sca_groebner.cc` (`T54–T55`).

#### Workstream `EBS` — Congruence-Closed E-Graphs, `e-boost` ILP & `GOMIL`/Catalan/Ling Datapaths
- [x] `EBS-01`: Implement union-find congruence-closed e-graph (`EClass`, `ENode`, canonical hashcons, rebuild) over word-level RTLIL datapaths.
- [x] `EBS-02`: Populate 25+ verified algebraic/arithmetic rewrite rules (CSD/low-popcount const-mul, factoring, mux hoisting, associativity rotation, add/sub normalization).
- [x] `EBS-03`: Implement 3-phase `e-boost` DAG extractor: parallel bottom-up heuristic upper bound, adaptive pruning, and warm-started exact 0-1 ILP branch-and-bound.
- [x] `EBS-04`: Implement Radix-4 Booth partial-product bit-heap generator + `GOMIL` ILP compressor-tree allocation (`$fa` 3:2, `$ha` 2:2, 4:2).
- [x] `EBS-05`: Implement non-uniform-arrival Catalan-backbone parallel-prefix adder DP with optional Ling pseudo-carry front stage.
- [x] `EBS-06`: Verify `phoenix_eboost_datapath -gomil -catalan_prefix -ling` emits strictly valid datapaths with `PASS_PROVED` SAT/LEC (`T54`).

#### Workstream `SCA` — Galois-Ring $\mathbb{Z}_{2^W}[X]$ Groebner Basis Multiplier Verification & $GF(2)$ Factoring
- [x] `SCA-01`: Implement sparse multivariate polynomial engine over $\mathbb{Z}_{2^W}[X]/\langle x_i^2 - x_i \rangle$ (up to `W=128` via `__uint128_t`) with sorted monomial hashing.
- [x] `SCA-02`: Lower gate-level `AND`/`OR`/`XOR`/`INV`/`MUX`/`$fa`/`$ha` multiplier cones into lexicographic Groebner basis gate polynomials.
- [x] `SCA-03`: Implement dynamic minimum-monomial-growth substitution ordering and signal phase optimization (`x <-> 1 - ~x`).
- [x] `SCA-04`: Emit checkable Polynomial Algebraic Certificate (`PAC`) traces to `-pac_out` when reducing $P_{\text{spec}}$ to `0`.
- [x] `SCA-05`: Implement `-factor_gf2` $GF(2)[x]$ linear XOR-tree factoring reporting XOR reductions on CRC/crypto cones (`pcie_lcrc32_calc`).
- [x] `SCA-06`: Verify 64-bit Booth-Wallace + Kogge-Stone multiplier in `< 1.0 s` with valid `-pac_out` certificate (`T55`).

---

### Wave Y13 (`M21`): Tropical LSE Adjoint Sensitivity & GP / Restarted Halpern `PDHG` Physical Optimization
**Deliverable Files:** `passes/phoenix/phoenix_hetero_sta.h`, `passes/phoenix/phoenix_hetero_sta.cc`, `passes/phoenix/phoenix_diff_phy_opt.cc` (`T56–T57`).

#### Workstream `ADJ` — Moreau Log-Sum-Exp Smooth Tropical Timing & $O(|E|)$ Adjoint Gradients
- [x] `ADJ-01`: Implement numerically stabilized forward Moreau `LSE_tau` arrival-time propagation in `HeteroTimer`.
- [x] `ADJ-02`: Implement $O(|E|)$ reverse-mode softmax adjoint sweep computing exact $\nabla_{d_{uv}} \mathcal{L}_{\text{TNS}}$, $\nabla_{C_u} \mathcal{L}_{\text{TNS}}$, and KKT flow multipliers $\lambda_u$.
- [x] `ADJ-03`: Expose `HeteroTimer::compute_lse_adjoint(tau_ps, corner)` API returning pin/arc/instance gradient vectors cleanly.
- [x] `ADJ-04`: Implement `HeteroTimer::verify_adjoint_finite_diff()` cross-checking analytical adjoint vs central finite differences.
- [x] `ADJ-05`: Preserve bit-exact deterministic behavior and zero regressions across existing `HeteroTimer` NLDM/CCS/POCV/CPPR tests (`T38–T39`).
- [x] `ADJ-06`: Verify analytical adjoint relative error `<= 1e-3` against central finite differences (`T56`).

#### Workstream `PDH` — Posynomial GP, Restarted Halpern `PDHG` & Steiner Re-Branching Buffering
- [x] `PDH-01`: Fit convex posynomial drive/cap/leakage surrogates directly from loaded 2D NLDM Liberty tables per cell family.
- [x] `PDH-02`: Implement matrix-free restarted Halpern `PDHG` (`cuPDLPx`) with Ruiz diagonal preconditioning and adaptive primal-dual step ratio (`AVX-512` + scalar).
- [x] `PDH-03`: Optimize continuous gate scale $u_i = \log x_i$, Multi-Vt bias, and Steiner branch buffer variables jointly.
- [x] `PDH-04`: Project continuous optima to discrete Liberty cells using live `HeteroTimer` $C_{\text{eff}}$/slew (zero hardcoded `(12ps, 8fF)` scoring!).
- [x] `PDH-05`: Implement timing-aware Steiner re-branching & polarity-aware buffering separating critical vs non-critical sinks on high-fanout nets.
- [x] `PDH-06`: Verify closure + leakage recovery with `0` hold violations and `PASS_PROVED` equivalence (`T57`).

---

### Wave Y14 (`M22`): Howard Tropical Cycle-Mean, Min-Cost-Flow Retiming & `DiffCCD`
**Deliverable Files:** `passes/phoenix/phoenix_tropical_ccd.cc` (`T58–T59`).

#### Workstream `HWD` — Howard's Tropical Policy Iteration & Min-Cost Circulation Retiming
- [x] `HWD-01`: Construct register-weighted sequential timing graph $G=(V,E,d,w)$ preserving clock-domain and UPF power-domain tags.
- [x] `HWD-02`: Implement Howard's Tropical $(\max, +)$ Policy Iteration computing exact Maximum Cycle Mean $T_{\min}(G)$, witness cycle, and dual potentials.
- [x] `HWD-03`: Cross-check Howard $T_{\min}(G)$ against Karp / parametric Bellman-Ford (`0.000 ps` delta).
- [x] `HWD-04`: Implement successive-shortest-augmenting-path Minimum-Cost Network Circulation solver for optimal integer min-area retiming.
- [x] `HWD-05`: Enforce strict UPF domain fences (`ISOLO`/`LVLHL`/`SRDFF`) and emit sequential proof certificates (`-cert_out`).
- [x] `HWD-06`: Verify `0.000 ps` Howard vs Karp delta, optimal min-area retiming, `0` UPF violations, and `PASS_PROVED` LEC (`T58`).

#### Workstream `CCD` — Differentiable Concurrent Clock and Data (`DiffCCD`)
- [x] `CCD-01`: Jointly optimize FF useful clock skews $\delta_f \in [-\delta_{\max}, +\delta_{\max}]$ and combinational gate sizes via coupled LSE Adjoint + projected primal-dual updates.
- [x] `CCD-02`: Enforce strict multi-corner setup AND short-path hold barrier inequalities ($\delta_i + d_{\min} - \delta_j \ge t_{\text{hold}} + m_{\text{hold}}$).
- [x] `CCD-03`: Guard clock-domain crossings and `keep`/`dont_touch` sequential cells from skew borrowing.
- [x] `CCD-04`: Emit OpenROAD/LibreLane-ready `set_clock_latency` SDC sidecar (`-skew_sdc_out`).
- [x] `CCD-05`: Verify post-CCD timing monotonicity (effective period strictly improves or matches input without introducing violations).
- [x] `CCD-06`: Verify sequential $F_{\max}$ gain with `0` multi-corner hold violations and valid SDC sidecar (`T59`).

---

### Wave Y15 (`M23`): `IC3` Inductive `SODCs`, Craig-`ICG` Power Gating, Sinkhorn OT `MBFF` & Affine `CVaR` SSTA
**Deliverable Files:** `passes/phoenix/phoenix_seq_sodc_icg.cc`, `passes/phoenix/phoenix_ot_mbff_cvar.cc` (`T60–T61`).

#### Workstream `SDC` — Inductive Sequential `SODC` Resynthesis, Craig-`ICG` & Glitch Balancing
- [x] `SDC-01`: Implement `k`-step inductive invariant discovery over `ezMiniSAT` (one-hot, mutual-exclusion, pipeline-valid invariants $F_k(\mathbf{s})$).
- [x] `SDC-02`: Apply proven reachable-state invariants as Sequential ODCs to simplify downstream combinational cones safely.
- [x] `SDC-03`: Formally guard all `SODC` simplifications via `equiv_induct` / `k`-step induction.
- [x] `SDC-04`: Extract exact register hold conditions ($D_r = Q_r$) and synthesize fine-grained enable logic driving `ICG` clock-gating cells.
- [x] `SDC-05`: Implement glitch-aware path-delay equalization across imbalanced high-toggle reconvergent paths.
- [x] `SDC-06`: Verify `SODC` simplification, `ICG` insertion, glitch reduction, and `PASS_PROVED` equivalence (`T60`).

#### Workstream `OTP` — Entropic Optimal-Transport `MBFF` & Canonical Affine `CVaR` / Crosstalk SSTA
- [x] `OTP-01`: Group compatible single-bit FFs (matching clock, reset, enable, UPF domain) for `2/4`-bit `MBFF` banking.
- [x] `OTP-02`: Implement log-domain stabilized `AVX-512`/scalar Sinkhorn-Knopp optimal transport solver over placement + slack penalty cost matrix.
- [x] `OTP-03`: Apply capacity-constrained deterministic rounding preserving `0` setup regressions and formal equivalence.
- [x] `OTP-04`: Implement Canonical Spatial-Correlated Affine SSTA ($A_v = \mu_v + \sum_{p=1}^4 g_{v,p} \xi_p + r_v \epsilon_v$) with Clark/skew-normal `max` and `2Cc` Miller crosstalk coupling.
- [x] `OTP-05`: Compute convex coherent tail-risk $\text{CVaR}_{1-\alpha}(D_{\max})$ and validate against an in-process `10,000`-draw correlated Monte Carlo engine.
- [x] `OTP-06`: Verify `MBFF` banking + `< 1.0%` `CVaR` quantile error vs `10,000`-draw Monte Carlo (`T61`).

---

### Wave Y16 (`M24`): Proof-Carrying Compilation (`LRAT` + `PAC`) & LibreLane `mock55..mock3` Signoff
**Deliverable Files:** `passes/phoenix/phoenix_proof_cert.cc`, `integrations/openlane/phoenix_librelane_plugin.py`, `tools/run_sota_v3_8wave_benchmarks.py` (`T62–T63`).

#### Workstream `PCF` — Independent `LRAT` & `PAC` Proof Checkers & SHA-256 Proof Bundle
- [x] `PCF-01`: Implement independent linear-time `LRAT` RUP clause checker verifying resolution hint chains from `phoenix_postmap_resyn`.
- [x] `PCF-02`: Implement independent `PAC` Groebner polynomial certificate checker verifying $\mathbb{Z}_{2^W}$ multiplier proofs from `phoenix_sca_groebner`.
- [x] `PCF-03`: Implement `-selftest_negative` confirming tampered `LRAT` and `PAC` certificates are strictly rejected with non-zero status.
- [x] `PCF-04`: Emit SHA-256-chained `phoenix.proof_bundle.v1` JSON combining synthesis step digests, `LRAT`, `PAC`, and `IC3` certificates.
- [x] `PCF-05`: Integrate proof-bundle checks directly into SOTA v3 regression and benchmark harnesses.
- [x] `PCF-06`: Verify valid `LRAT` + `PAC` acceptance and negative-mutant rejection (`T62`).

#### Workstream `SGN` — End-to-End SOTA v3 Signoff, LibreLane Integration & `T0–T63` Qualification
- [x] `SGN-01`: Add opt-in `sota_v3_zero_abc` synthesis route to `integrations/openlane/phoenix_librelane_plugin.py` preserving all `M0–M8` routes untouched.
- [x] `SGN-02`: Run full SOTA v3 pipeline across `mock28`, `mock7`, and `mock3` stdcell libraries (`0` unmapped cells, `PASS_PROVED`).
- [x] `SGN-03`: Build `tools/run_sota_v3_8wave_benchmarks.py` comparing Stock Yosys `435977e97` (`abc`) vs SOTA v3 (`zero_abc`) on OpenSTA `2.6.0` delay, cell count/area, and runtime.
- [x] `SGN-04`: Qualify all 5 read-only sibling production IPs (`ate_axi_write_dma`, `b11_upf_soc`, `b12_quad_rv32imc_soc`, `ddr5_request_queue`, `pcie_lcrc32_calc`).
- [x] `SGN-05`: Pass all `64/64` tests (`T0–T31`, `T32–T47`, `T48–T63`) and all 3 strict audits (`audit_asic_progress.py`, `audit_sota_v2_deliverables.py`, `audit_sota_v3_deliverables.py`).
- [x] `SGN-06`: Emit all 96 `docs/sota-v3-roadmap/evidence/<TASK-ID>.md` receipts, update `SOTA_V3_PROGRESS.md`, commit on `main`, and push to GitHub (`T63`).
