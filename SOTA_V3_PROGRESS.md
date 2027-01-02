# Phoenix `yosys-dev` SOTA v3 Progress Dashboard (8 Waves: `Y9–Y16`)

Last updated: 2027-01-02 · Plan version: 3.0 · Repository: `phoenix-hacking/yosys-dev`.

[SOTA v3 8-Wave Execution Plan](SOTA_V3_EXECUTION_PLAN.md) · [8-Wave Deliverables Manifest v3](docs/sota-v3-roadmap/DELIVERABLES_MANIFEST.json) · [Math & Formal Lock v3](docs/sota-v3-roadmap/locks/sota_v3_math_lock.json) · [Benchmark Summary JSON](docs/sota-v3-roadmap/evidence/sota_v3_8wave_benchmark_summary.json) · [Completed Y1–Y8 SOTA v2](SOTA_V2_PROGRESS.md) · [Completed M0–M8 Foundation](ASIC_PROGRESS.md).

---

## Current Program State

**Foundation (`M0–M8` = `240 / 240`, `R01–R08` = `48 / 48`), SOTA v2 (`Y1–Y8` / `M9–M16` = `96 / 96`), and SOTA v3 (`Waves Y9–Y16`, Milestones `M17–M24`, `16` workstreams `KRN..SGN`, `96 / 96` deliverable tasks, `T0–T63` = `64 / 64` tests PASS) are ACCEPTED and verified.**

| Measure | Current evidence-backed status |
| :--- | :--- |
| Foundation `M0–M8` + `R01–R08` + `Y1–Y8` (`T0–T47`) | **ACCEPTED** (`240 / 240` core, `48 / 48` research, `96 / 96` SOTA v2, `48 / 48` tests PASS) |
| SOTA v3 Waves (`Y9–Y16`) | **8 / 8 accepted** (`8 / 8` waves `ACCEPTED`) |
| SOTA v3 Milestones (`M17–M24`) | **8 / 8 accepted** |
| SOTA v3 Workstreams (`KRN..SGN`) | **16 / 16 accepted** |
| SOTA v3 Deliverable Tasks | **96 / 96 accepted** (`96` falsifiable checkboxes audited, `96` receipts) |
| SOTA v3 Regression Suite (`T48–T63`) | **16 / 16 accepted** (`64 / 64` total `T0–T63` PASS) |
| Stock Yosys `435977e97` (`abc`) vs SOTA v3 (`zero_abc`) on `mock28` `dp_top` | **497.80 ps vs 711.10 ps (−213.30 ps = 30.0% faster)** · `PASS_PROVED` (`30/30` wrappers) |
| Math & Formal Lock v3 | [`docs/sota-v3-roadmap/locks/sota_v3_math_lock.json`](docs/sota-v3-roadmap/locks/sota_v3_math_lock.json) (`sha256:b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`) |
| Deliverables Manifest v3 | [`docs/sota-v3-roadmap/DELIVERABLES_MANIFEST.json`](docs/sota-v3-roadmap/DELIVERABLES_MANIFEST.json) (`sha256:cb839af85f623bb3ff44517e6f06049930bcc05b84fbd9b6a23c68821dd28dae`) |
| Benchmark Summary JSON | [`docs/sota-v3-roadmap/evidence/sota_v3_8wave_benchmark_summary.json`](docs/sota-v3-roadmap/evidence/sota_v3_8wave_benchmark_summary.json) (`sha256:28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`) |

---

## Measured SOTA v3 Telemetry Summary (`sota_v3_8wave_benchmark_summary.json`)

| Wave | Headline Measured Result | Key Verification Gate |
| :--- | :--- | :--- |
| **Y9** | `arena_opt` 1M nodes `55.79 ms` (`16 B/node`, `15.26 MB`); `simd_fraig -l1_blocked -sparse_dirty` **`247.35 Geval/s`** (`1.92×` vs default `128.69 Geval/s`, `198×` vs 1-bit ref `1.25 Geval/s`, `15.74%` sparse skip) | Identical `4482` SAT merges, RTL `equiv_induct PASS` (`T48–T49`) |
| **Y10** | `mock28` `dp_top`: SOTA v3 (`zero_abc`) **`497.80 ps`** (`332` cells, `32` dual-output `ADDF`, `85` ACD decomps) vs Stock `435977e97` `abc` **`711.10 ps`** (`148` cells) — **`30.0%` faster**; `mock7` (`15` cells) & `mock3` (`15` cells) | Formal LEC `PASS_PROVED` (`30/30` wrappers) + `sat -verify` `SUCCESS` (`T50–T51`) |
| **Y11** | `phoenix_postmap_resyn`: cells `358 -> 300`, area `720.72 -> 605.25 um²`, `6` Craig deps proved, `57` transduction pruned, `1` SPFD improved (`47.91 ms`) | `LRAT` proof emitted (`T52–T53`) |
| **Y12** | `eboost_datapath`: `28` rules, `19` merges, `84` GOMIL FAs / `55` HAs (`0.38 ms`); `sca_groebner` 64-bit multiplier **`2.23 ms`** (`6114` gate polys, `0` final terms); `gf2_xor: 8 -> 6` | `proved_zero: true`, `PAC` emitted, `equiv_induct PASS` (`T54–T55`) |
| **Y13** | `diff_phy_opt`: LSE adjoint rel error **`4.73e-07`**, `120` Halpern PDHG iters (`3` restarts), WPD `4285.42 -> 3863.43 ps`, `38` Steiner HF nets | Adjoint `<= 1e-3`, `wns_hold_ps = +33.28 ps` (`T56–T57`) |
| **Y14** | `tropical_ccd`: Howard `120.0 ps` vs Karp `120.0 ps` (`delta = 1e-7 ps`), DiffCCD `250 -> 120 ps` (`0.015 ms`) | `0` UPF violations, `0` hold violations, SDC sidecar (`T58–T59`) |
| **Y15** | `seq_sodc_icg`: `1` invariant proved, `8` ICG sites, `43` glitch-skewed nodes; `ot_mbff_cvar`: `2` `4b` banks (`60` Sinkhorn iters), CVaR affine `308.924 ps` vs 10k MC `309.648 ps` (**`0.234%` error**) | CVaR `< 1.0%` vs 10,000-draw MC (`T60–T61`) |
| **Y16** | `proof_cert`: `LRAT` (`2` steps) + `PAC` (`64` ring IDs) verified, negative mutants rejected (`chain_sha256: 5aa94865...60379`); LibreLane `sota_v3_zero_abc` added; **`5 / 5` sibling prod IPs** passed | Independent checker + `0` GUI files (`T62–T63`) |

---

## 8-Wave Milestone & Deliverables Board

| Wave | Milestone | Scope & C++20 Deliverables | Accepted / Total | State | Tests |
| :--- | :--- | :--- | ---: | :--- | :--- |
| **Wave Y9** | `M17` | Zero-copy `FlatGraphArena` optimizer & L1-blocked sparse dirty-cone `AVX-512` FRAIG | 12 / 12 | `ACCEPTED` | `T48–T49` |
| **Wave Y10** | `M18` | True `K=6..10` `MCH` choice-DAG supergate mapper & Ashenhurst-Curtis (`ACD`) decomposition | 12 / 12 | `ACCEPTED` | `T50–T51` |
| **Wave Y11** | `M19` | Post-mapping Craig interpolation, `LRAT`, 512b `CODC` transduction & `SPFD` MaxSAT resynthesis | 12 / 12 | `ACCEPTED` | `T52–T53` |
| **Wave Y12** | `M20` | `e-boost` 0-1 ILP e-graphs, `GOMIL`/Catalan/Ling datapaths & $\mathbb{Z}_{2^W}$ Groebner `SCA` | 12 / 12 | `ACCEPTED` | `T54–T55` |
| **Wave Y13** | `M21` | Moreau LSE tropical adjoint sensitivity & GP / restarted Halpern `PDHG` + Steiner buffering | 12 / 12 | `ACCEPTED` | `T56–T57` |
| **Wave Y14** | `M22` | Howard tropical cycle-mean, Min-Cost-Flow retiming & `DiffCCD` | 12 / 12 | `ACCEPTED` | `T58–T59` |
| **Wave Y15** | `M23` | `IC3` inductive `SODCs`, Craig-`ICG`, Sinkhorn OT `MBFF` & affine `CVaR` / crosstalk SSTA | 12 / 12 | `ACCEPTED` | `T60–T61` |
| **Wave Y16** | `M24` | Independent `LRAT` + `PAC` proof checkers, LibreLane `sota_v3_zero_abc` & `mock55..mock3` signoff | 12 / 12 | `ACCEPTED` | `T62–T63` |
| **Total** | **`M17–M24`** | **8-Wave Mathematical, Optimization & Formal Synthesis Program** | **96 / 96** | **`ACCEPTED`** | **`T48–T63`** |

---

## 16-Workstream Deliverables Ledger

| ID | Wave / Milestone | Workstream Title | Primary Deliverable Files | Accepted | State |
| :--- | :--- | :--- | :--- | ---: | :--- |
| `KRN` | `Y9` / `M17` | Zero-Copy `FlatGraphArena` Optimizer | `passes/phoenix/phoenix_arena_opt.cc` | 6 / 6 | `ACCEPTED` |
| `BLK` | `Y9` / `M17` | L1D Wave-Blocked & Sparse Dirty-Cone FRAIG | `passes/phoenix/phoenix_simd_fraig.cc` | 6 / 6 | `ACCEPTED` |
| `MCH` | `Y10` / `M18` | True `K=6` Mixed Structural Choice Mapper | `passes/phoenix/phoenix_mch_acd_map.cc` | 6 / 6 | `ACCEPTED` |
| `ACD` | `Y10` / `M18` | Ashenhurst-Curtis Decomposition & Multi-Node | `passes/phoenix/phoenix_mch_acd_map.cc`, `phoenix_cut_mapper.cc` | 6 / 6 | `ACCEPTED` |
| `ITP` | `Y11` / `M19` | Proof-Logging CDCL, Craig Interpolation & `CODC` | `passes/phoenix/phoenix_postmap_resyn.cc` | 6 / 6 | `ACCEPTED` |
| `SPF` | `Y11` / `M19` | `SPFD` Graphs & Core-Guided MaxSAT Resynthesis | `passes/phoenix/phoenix_postmap_resyn.cc` | 6 / 6 | `ACCEPTED` |
| `EBS` | `Y12` / `M20` | `e-boost` ILP E-Graphs & `GOMIL`/Catalan/Ling | `passes/phoenix/phoenix_eboost_datapath.cc` | 6 / 6 | `ACCEPTED` |
| `SCA` | `Y12` / `M20` | $\mathbb{Z}_{2^W}$ Groebner `SCA` & $GF(2)$ Factoring | `passes/phoenix/phoenix_sca_groebner.cc` | 6 / 6 | `ACCEPTED` |
| `ADJ` | `Y13` / `M21` | Moreau LSE Tropical Adjoint Sensitivities | `passes/phoenix/phoenix_hetero_sta.{h,cc}` | 6 / 6 | `ACCEPTED` |
| `PDH` | `Y13` / `M21` | GP / Halpern `PDHG` Sizing & Steiner Buffering | `passes/phoenix/phoenix_diff_phy_opt.cc` | 6 / 6 | `ACCEPTED` |
| `HWD` | `Y14` / `M22` | Howard Cycle-Mean & Min-Cost-Flow Retiming | `passes/phoenix/phoenix_tropical_ccd.cc` | 6 / 6 | `ACCEPTED` |
| `CCD` | `Y14` / `M22` | Differentiable Concurrent Clock & Data | `passes/phoenix/phoenix_tropical_ccd.cc` | 6 / 6 | `ACCEPTED` |
| `SDC` | `Y15` / `M23` | `IC3` `SODCs`, Craig-`ICG` & Glitch Balancing | `passes/phoenix/phoenix_seq_sodc_icg.cc` | 6 / 6 | `ACCEPTED` |
| `OTP` | `Y15` / `M23` | Sinkhorn OT `MBFF` & Affine `CVaR` SSTA | `passes/phoenix/phoenix_ot_mbff_cvar.cc` | 6 / 6 | `ACCEPTED` |
| `PCF` | `Y16` / `M24` | Independent `LRAT` + `PAC` Proof Checkers | `passes/phoenix/phoenix_proof_cert.cc` | 6 / 6 | `ACCEPTED` |
| `SGN` | `Y16` / `M24` | LibreLane `sota_v3_zero_abc` & Signoff Suite | `phoenix_librelane_plugin.py`, `run_sota_v3_8wave_benchmarks.py` | 6 / 6 | `ACCEPTED` |
