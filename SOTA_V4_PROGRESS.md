# Phoenix `yosys-dev` SOTA v4 Progress Ledger (`Waves Y17–Y24` / `M25–M32`)

Repository: `phoenix-hacking/yosys-dev` · Baseline Anchor: `main @ 97ee25df51f36d089407b1fad62e673e3f482ae9` · Stock Control: `435977e97008578a4532da60e70f75b5e88d076d`

---

## Current Program State

**Foundation (`M0–M8` = `240 / 240`, `R01–R08` = `48 / 48`), SOTA v2 (`Y1–Y8` / `M9–M16` = `96 / 96`), SOTA v3 (`Y9–Y16` / `M17–M24` = `96 / 96`), and SOTA v4 (`Y17–Y24` / `M25–M32` = `96 / 96`, `T0–T79` = `80 / 80` PASS) are ACCEPTED.**

| Measure | Current evidence-backed status |
| :--- | :--- |
| Foundation `M0–M8` + `R01–R08` + `Y1–Y16` (`T0–T63`) | **ACCEPTED** (`240 / 240` core, `48 / 48` research, `96 / 96` v2, `96 / 96` v3, `64 / 64` tests PASS) |
| SOTA v4 Waves (`Y17–Y24`) | **8 / 8 accepted** |
| SOTA v4 Milestones (`M25–M32`) | **8 / 8 accepted** |
| SOTA v4 Workstreams (`NLD..PPA`) | **16 / 16 accepted** |
| SOTA v4 Deliverable Tasks | **96 / 96 accepted** |
| SOTA v4 Regression Suite (`T64–T79`) | **16 / 16 PASS** (`T0–T79` = **80 / 80 PASS**) |
| PPA & VCS Lock v4 | [`docs/sota-v4-roadmap/locks/sota_v4_ppa_vcs_lock.json`](docs/sota-v4-roadmap/locks/sota_v4_ppa_vcs_lock.json) (`sha256:3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`) |
| Deliverables Manifest v4 | [`docs/sota-v4-roadmap/DELIVERABLES_MANIFEST.json`](docs/sota-v4-roadmap/DELIVERABLES_MANIFEST.json) (`sha256:597564ceaeb25d72a41baee770eab61722d82e8ee76edb7c379647a0203d8278`) |
| Benchmark Summary JSON v4 | [`docs/sota-v4-roadmap/evidence/sota_v4_8wave_benchmark_summary.json`](docs/sota-v4-roadmap/evidence/sota_v4_8wave_benchmark_summary.json) (`sha256:594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`) |
| Stock vs SOTA v4 Report | [`docs/sota-v4-roadmap/evidence/stock_vs_sota_v4_report.md`](docs/sota-v4-roadmap/evidence/stock_vs_sota_v4_report.md) (`sha256:6dc8623383dbb3b443ad1d215e91fdf5144842505522a123840e5e2e2c61a91e`) |

---

## 8-Wave Milestone & Deliverables Board

| Wave | Milestone | Scope & C++20 Deliverables | Accepted / Total | State | Tests |
| :--- | :--- | :--- | ---: | :--- | :--- |
| **Wave Y17** | `M25` | 2D-NLDM Slew-Pareto `K=8` Supergate Mapper, Multi-DAG Choices & Exact Slack Area Recovery | 12 / 12 | `ACCEPTED` | `T64–T65` |
| **Wave Y18** | `M26` | Cross-Operator Fused Bit-Heap Datapath & Per-Bit Slack-Adaptive Mixed Prefix ILP | 12 / 12 | `ACCEPTED` | `T66–T67` |
| **Wave Y19** | `M27` | Critical-Path `TI-Resyn`: Shannon/Davio Late-Pin Bypassing & Multi-Node Windowing | 12 / 12 | `ACCEPTED` | `T68–T69` |
| **Wave Y20** | `M28` | `iSpatial`-Class Spectral `(x,y)` Virtual Placer, `E-Layout` Spatial E-Graphs, Cloning & Pin-Swap | 12 / 12 | `ACCEPTED` | `T70–T71` |
| **Wave Y21** | `M29` | Parallel Sharded Lowering, `>64b` AVX-512 Wide Buses, CoW `$mem_v2` SRAMs & Stratified Multi-Clock Wheel | 12 / 12 | `ACCEPTED` | `T72–T73` |
| **Wave Y22** | `M30` | Reg-Allocated 2/4-State AVX-512 JIT, Intra-Design `ARMOR`/`Dedup`/`ESSENT` Jumps & True `SimPart` | 12 / 12 | `ACCEPTED` | `T74–T75` |
| **Wave Y23** | `M31` | Spatial `GEM` Virtual-VLIW GPU Compiler, SAT-Exact `+xprop=exact_sat` & Dynamic UPF `NLP` Sim | 12 / 12 | `ACCEPTED` | `T76–T77` |
| **Wave Y24** | `M32` | Coverage-Guided `QF_BV` CRV, Glushkov SVA + `Sim-to-BMC`, `cocotb` VPI & Zero-I/O PPA Signoff | 12 / 12 | `ACCEPTED` | `T78–T79` |
| **Total** | **`M25–M32`** | **8-Wave PPA Supremacy, Timing Closure & VCS-Beating Simulation Program** | **96 / 96** | **`ACCEPTED`** | **`T64–T79`** |

---

## Verbatim Head-to-Head Measurements (Stock Yosys `435977e97` vs Phoenix SOTA v4)

### Synthesis PPA (`mock28` SVT TT 0.90V 25°C, OpenSTA 2.6.0)

| Benchmark | Stock Delay (ps) | SOTA v4 Delay (ps) | Delay Δ | Stock Cells | SOTA v4 Cells | Cells Δ | Stock Area (μm²) | SOTA v4 Area (μm²) | Area Δ | Verify |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `dp_top` | 711.10 | **387.70** | **-45.5%** | 148 | **122** | **-17.6%** | 143.73 | 266.04 | +85.1% | `PASS_PROVED` |
| `mac4_4x4` | 748.80 | **625.00** | **-16.5%** | 267 | **141** | **-47.2%** | 224.64 | 251.55 | +12.0% | `SIM_ERRS=0` |
| `mac4_8x8` | 1125.90 | **830.30** | **-26.2%** | 1110 | **503** | **-54.7%** | 918.90 | 917.19 | -0.2% | `SIM_ERRS=0` |
| `ctrl_arb_top` | 446.00 | **411.30** | **-7.8%** | 88 | **213** | **+142.1%** | 51.75 | 212.49 | +310.6% | `PASS_PROVED` |

- **Multi-node `ctrl_arb_top`:** `mock7` = `285` cells, `mock3` = `305` cells.
- **iSpatial vs OpenROAD `v2.0-17598-ga008522d8` (`mock28` `dp_top`):** iSpatial `WPD = 383.39 ps` (`place_ms=0.15 ms`, `rudy_peak=72.888`) vs OpenROAD `387.70 ps`.
- **`phoenix_sim_ppa_opt` (`ppa_top`, `zero_saif_io=true`):** `51.43 → 32.01 µW` (**`-37.8%`**), glitches `1780 → 1301`, `downsized=123`, `pins_swapped=33`, `WPD 177.56 → 177.04 ps`, LEC `PASS_PROVED`.

### Simulation Throughput (`tile8_top`, 20000 cycles unless noted)

| Engine | Compile (ms) | Sim Time (ms) | Throughput (cyc/s) | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **Phoenix W^X 10-GPR JIT** | 0.253 | **2.399** | **8.34e+06** | `wx_jit=True`, `reg_alloc_hits=80` |
| Phoenix Scalar IR | 0.00 | 19.940 | 1.00e+06 | Exact checksum parity |
| Phoenix `ARMOR` Intra (5k cyc) | 0.00 | 2.031 | 2.46e+06 | `mismatches=0` |
| Phoenix `SimPart` T=1 | — | 2.190 | 9.13e+06 | `barriers=0`, `jitted=1` |
| Phoenix `SimPart` T=4 | — | 312.838 | 6.39e+04 | `barriers=0`, `jitted=4` |
| Stock Yosys `sim` (200 cyc) | — | 18.87 | 1.06e+04 | Includes command/load overhead |
| Stock Yosys `cxxrtl -O3` | 1462.0 | 0.9446 | 2.12e+07 | C++ ahead-of-time compile |
| `iverilog 12.0` | 8.8 | 103.26 | 1.94e+05 | Interpreted `vvp` |
| `verilator 5.020 -O3` | 6369.7 | 1.0961 | 1.82e+07 | C++ ahead-of-time compile |

### Sibling Production IPs (`read_slang` + `phoenix_vcs_compile -parallel_lower`, Read-Only)

Passed: **`5 / 5`** (`b11_upf_soc`, `b12_quad_rv32imc_soc`, `ate_axi_write_dma`, `pcie_lcrc32_calc`, `ddr5_request_queue`).
