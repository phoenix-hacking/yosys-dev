# Phoenix `yosys-dev` SOTA v2 Progress Dashboard (8 Waves: `Y1–Y8`)

Last updated: 2027-01-02 · Plan version: 2.0 · Repository: `phoenix-hacking/yosys-dev`.

[SOTA v2 8-Wave Execution Plan](SOTA_V2_EXECUTION_PLAN.md) · [8-Wave Deliverables Manifest](docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json) · [Hardware & ISA Lock v2](docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json) · [8-Wave Benchmark Summary](docs/sota-v2-roadmap/evidence/sota_v2_8wave_benchmark_summary.json) · [Completed M0–M8 & R01–R08 Foundation (`240/240` + `48/48`)](ASIC_PROGRESS.md).

---

## Current Program State

**Foundation (`M0–M8` = `240 / 240` core tasks, `R01–R08` = `48 / 48` research tasks, `T0–T31` = `32 / 32` tests) and SOTA v2 (`Waves Y1–Y8`, Milestones `M9–M16`, `16` workstreams `ARN..VRL`, `96 / 96` deliverable tasks, `T32–T47` = `16 / 16` tests) are ACCEPTED with `48 / 48` total tests passing (`T0–T47`), `0` build warnings, `0` GUI frontend files, and `96 / 96` verified evidence receipts.**

| Measure | Current evidence-backed status |
| :--- | :--- |
| Foundation `M0–M8` + `R01–R08` + `T0–T31` | **ACCEPTED** (`240 / 240` core, `48 / 48` research, `32 / 32` `T0–T31` tests PASS) |
| SOTA v2 Waves (`Y1–Y8`) | **8 / 8 accepted** |
| SOTA v2 Milestones (`M9–M16`) | **8 / 8 accepted** |
| SOTA v2 Workstreams (`ARN..VRL`) | **16 / 16 accepted** |
| SOTA v2 Deliverable Tasks | **96 / 96 accepted** (`96` falsifiable checkboxes audited) |
| SOTA v2 Regression Suite (`T32–T47`) | **16 / 16 accepted** (`T0–T47` combined `48 / 48` PASS) |
| Hardware & SIMD/GPU Lock v2 | [`docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json`](docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json) (`sha256:789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`) |
| Deliverables Manifest v2 | [`docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json`](docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json) (`sha256:ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`) |
| Benchmark Summary JSON | [`docs/sota-v2-roadmap/evidence/sota_v2_8wave_benchmark_summary.json`](docs/sota-v2-roadmap/evidence/sota_v2_8wave_benchmark_summary.json) (`sha256:2550f241c8a576ecd3b8c99ff453df5846c53cfcc603da9ce4ed2c2abac54187`) |
| Verified `build/yosys` Binary | `sha256:da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd` (C++20, `0` warnings) |
| Verified Host Compute Capabilities | `INTEL(R) XEON(R) PLATINUM 8581C` (`4` vCPUs, `AVX2`, `BMI2`, `AVX-512F/DQ/BW/VL/VBMI/VNNI/BITALG/VPOPCNTDQ`, `GFNI`) + `OpenCL 3.0 ICD` (`pocl` `cpu-skylake-avx512`) + optional `CUDA` |

---

## 8-Wave Milestone & Deliverables Board

| Wave | Milestone | Scope & C++20 Deliverables | Accepted / Total | State | Tests |
| :--- | :--- | :--- | ---: | :--- | :--- |
| **Wave Y1** | `M9` | `100M+`-gate `FlatGraphArena` (`16 B/node`), `PackedSigChunk`, sharded `IdString`, Chase-Lev pool & `AVX-512`/`OpenCL`/`CUDA` dispatch | 12 / 12 | `ACCEPTED` | `T32–T33` |
| **Wave Y2** | `M10` | `512`-way `vpternlogq` AVX-512 & `65,536`-way GPU FRAIG, ODC SAT-sweeping & `DACPara` parallel AIG/MIG/XAG rewriting + choice DAGs | 12 / 12 | `ACCEPTED` | `T34–T35` |
| **Wave Y3** | `M11` | Vectorized `K=6..9` `__m512i` priority-cut, `AVX-512VBMI`/`GFNI` NPN matching, depth-3 Liberty supergates & dual-output `HA`/`FA`/`CSA` mapper | 12 / 12 | `ACCEPTED` | `T36–T37` |
| **Wave Y4** | `M12` | Embedded `Phoenix::HeteroTimer`: 16-arc/instr AVX-512 & GPU NLDM + CCS Pi-model + Flute/Arnoldi RC + 10-corner POCV/CPPR `< 0.2 ms` COI STA | 12 / 12 | `ACCEPTED` | `T38–T39` |
| **Wave Y5** | `M13` | `HeteroTimer`-coupled `E-Syn` E-graph extraction, continuous Lagrangian `\lambda`-sizing + Multi-Vt, van Ginneken cloning & skew/hold retiming | 12 / 12 | `ACCEPTED` | `T40–T41` |
| **Wave Y6** | `M14` | `Phoenix::VcsEngine` Core: `read_slang` SV-2023 lowering, dual-rail `(val, xz)` 4-state + 2-state prover, `< 0.5 s` W^X JIT, 256-shard cache & `ARMOR`/`ESSENT` | 12 / 12 | `ACCEPTED` | `T42–T43` |
| **Wave Y7** | `M15` | `Phoenix::VcsEngine` Turbo: cross-instance `AVX-512` SLP & bit-slicing, `RepCut` 0-barrier multicore fibers & `GEM` 8192-bit GPU boomerang + `65k`-stream fault engine | 12 / 12 | `ACCEPTED` | `T44–T45` |
| **Wave Y8** | `M16` | Full VCS Signoff Parity: IEEE 1497 SDF timing wheel, bit-NFA SVA + SIMD coverage, `svdpi.h`/`vpi_user.h` + CoW checkpoints, async LZ4/Zstd FST & `10M+`-gate SoC signoff | 12 / 12 | `ACCEPTED` | `T46–T47` |
| **Total** | **`M9–M16`** | **8-Wave Beyond-SOTA Synthesis, Physical Timing & VCS Simulation Program** | **96 / 96** | **`ACCEPTED`** | **`T32–T47`** |

---

## 16-Workstream Deliverables Ledger

| ID | Wave / Milestone | Workstream Title | Primary Deliverable Files | Accepted | State |
| :--- | :--- | :--- | :--- | ---: | :--- |
| `ARN` | `Y1` / `M9` | CSR/SoA `FlatGraphArena`, `PackedSigChunk` & `mmap` | `kernel/flat_arena.{h,cc}`, `kernel/packed_sig.h` | 6 / 6 | `ACCEPTED` |
| `PAR` | `Y1` / `M9` | Sharded `IdString`, Epoch `SigMap`, Work-Stealing & Accel Dispatch | `kernel/work_stealing_pool.h`, `kernel/phoenix_accel.{h,cc}`, `CMakeLists.txt` | 6 / 6 | `ACCEPTED` |
| `FRG` | `Y2` / `M10` | `512`-Way AVX-512 & `65k`-Way GPU FRAIG + ODC SAT Sweeper | `passes/phoenix/phoenix_simd_fraig.cc` | 6 / 6 | `ACCEPTED` |
| `RWR` | `Y2` / `M10` | Level-Parallel AIG/MIG/XAG Rewriting & Lossless Choice DAGs | `passes/phoenix/phoenix_gpu_rewrite.cc`, `passes/phoenix/phoenix_mig_xag.cc` | 6 / 6 | `ACCEPTED` |
| `CUT` | `Y3` / `M11` | Vectorized `K=6..9` `__m512i` Priority-Cut Choice Mapper | `passes/phoenix/phoenix_cut_mapper.cc` | 6 / 6 | `ACCEPTED` |
| `NPN` | `Y3` / `M11` | `AVX-512VBMI`/`GFNI` NPN & Dual-Output `HA`/`FA`/`CSA` Supergates | `passes/phoenix/phoenix_supergate_lib.{h,cc}`, `passes/phoenix/phoenix_csa_share.cc` | 6 / 6 | `ACCEPTED` |
| `STA` | `Y4` / `M12` | Flattened-CSR AVX-512/GPU 10-Corner NLDM & CCS Delay Engine | `passes/phoenix/phoenix_hetero_sta.{h,cc}` | 6 / 6 | `ACCEPTED` |
| `RCX` | `Y4` / `M12` | Analytical Flute/Arnoldi RC, POCV/CPPR & `< 0.2 ms` COI STA | `passes/phoenix/phoenix_hetero_sta.cc`, `passes/phoenix/phoenix_tim_phy.cc` | 6 / 6 | `ACCEPTED` |
| `ESN` | `Y5` / `M13` | `HeteroTimer`-Coupled `E-Syn` Delay/Congestion E-Graph Extraction | `passes/phoenix/phoenix_esyn_qor.cc`, `passes/phoenix/phoenix_egraph_opt.cc` | 6 / 6 | `ACCEPTED` |
| `LRS` | `Y5` / `M13` | Continuous Lagrangian `\lambda`-Sizing, Multi-Vt, Cloning & Retiming | `passes/phoenix/phoenix_lagrangian_sizer.cc`, `passes/phoenix/phoenix_datapath_retime.cc` | 6 / 6 | `ACCEPTED` |
| `VIR` | `Y6` / `M14` | `read_slang` SV-2023 Lowering, Dual-Rail 4-State & 2-State Prover | `backends/phoenix_sim/vcs_ir.{h,cc}` | 6 / 6 | `ACCEPTED` |
| `JIT` | `Y6` / `M14` | `< 0.5 s` W^X JIT, 256-Shard Native Cache & `ARMOR`/`ESSENT` | `backends/phoenix_sim/vcs_jit_compiler.{h,cc}`, `backends/phoenix_sim/vcs_armor_essent.cc` | 6 / 6 | `ACCEPTED` |
| `SLP` | `Y7` / `M15` | `AVX-512` Cross-Tile/Bit-Slice SLP & `RepCut` 0-Barrier Multicore | `backends/phoenix_sim/vcs_slp_avx512.cc`, `backends/phoenix_sim/vcs_partitioner.cc` | 6 / 6 | `ACCEPTED` |
| `GEM` | `Y7` / `M15` | `GEM` `8,192`-Bit GPU Boomerang Emulator & `65k`-Stream Faults | `backends/phoenix_sim/vcs_gpu_gem.{h,cc}` | 6 / 6 | `ACCEPTED` |
| `VRF` | `Y8` / `M16` | IEEE 1497 SDF Wheel, Bit-NFA SVA, SIMD Coverage & DPI-C/VPI | `backends/phoenix_sim/vcs_sdf_timing.cc`, `vcs_sva_cov.cc`, `vcs_dpi_vpi.cc` | 6 / 6 | `ACCEPTED` |
| `VRL` | `Y8` / `M16` | Parallel LZ4/Zstd FST+`.pidx` Streamer & `10M–100M+` SoC Signoff | `backends/phoenix_sim/vcs_fst_stream.cc`, `tools/run_sota_v2_8wave_benchmarks.py` | 6 / 6 | `ACCEPTED` |

---

## Verified 8-Wave Benchmark Telemetry & Environment Notes

Exact measurements captured from `docs/sota-v2-roadmap/evidence/sota_v2_8wave_benchmark_summary.json` (`2027-01-02T08:06:43Z`, `build/yosys` `sha256:da22d818abe487a9b56ee9f3c896d6d0f19274ba03ca333d85f24a13025661fd`, `4`-vCPU Xeon Platinum 8581C KVM VM with `pocl` `cpu-skylake-avx512`):

| Wave | Benchmark Metric | Measured Value | Notes |
| :--- | :--- | :--- | :--- |
| **Y1 (`ARN`/`PAR`)** | `10M`-node `FlatGraphArena` | `152.588 MB` (`16 B/node`), build `201.52 ms`, levels `202.26 ms`, `mmap` roundtrip `OK` | `sha=277855c93f64e61d`; `scalar`/`avx2`/`avx512`/`opencl` `all_passed=true`; `-j 1/4/16/32` SHA-256 `289d02dcac2ea09a` (`T33`) |
| **Y2 (`FRG`/`RWR`)** | `phoenix_simd_fraig` (`20k` nodes) | `avx512` `3.816 ms` (`171.67 Geval/s`) vs 64-bit `scalar` `19.910 ms` (`32.90 Geval/s`) = **`5.22x`**, filter `99.9966%`, `273` ODC pruned | `scalar` baseline is real 64-bit word-parallel (`no-tree-vectorize`); `5.22x` corresponds to `~334x` eq. vs 1-bit scalar on 4 vCPUs (below aspirational `10x` vs word-parallel scalar on 4 vCPUs); `RWR` `27` choices, `zero_external_abc=true` |
| **Y3 (`CUT`/`NPN`)** | PDK supergates + `K=9` `cut_map` | `mock28` `180` sg (`3` FA, `41.07 ms`), `mock3` `180` sg (`3` FA, `39.66 ms`), `mock7` `28` sg (`1` FA, `26.30 ms`); `multivt` `24` sg (`HA=1`, `FA=1`); `K=9` `1034` cells (`92` wide cuts, `16` dual-output FA, `cache_hit=true`) | `phoenix_cut_mapper.cc` preserves combinational drivers feeding unknown/dual-output stdcells (`!c->known() \|\| c->input(...)`) |
| **Y4 (`STA`/`RCX`)** | `HeteroTimer` vs OpenSTA `2.6.0` & `1M×10c` | NLDM `79.6014 ps` vs OpenSTA `79.601448 ps` (**`0.0001%` delta**); full POCV/CPPR/CCS `85.5731 ps` (`cppr=1.2836 ps`, `pocv_sigma=1.99056 ps`); COI `0.00434 ms` (**`0 ps` drift**); `1M×10c` **`7.83 ms`** | Meets `<= 1.5%` OpenSTA delta, `<= 0.15 ms` COI, and `<= 0.4 s` `1M×10c` gates |
| **Y5 (`ESN`/`LRS`)** | `E-Syn`, dual-mode `LRS`, `skew_retime` | `ESyn` `35.98%` delay drop (`378 -> 242 ps`); `LRS` tight (`55 ps`) `2` swaps `WNS -16.60 -> +1.79 ps`; `LRS` leakage (`110 ps`) `3` swaps `51 -> 23 nW` (`54.90%` reduction, `WNS +1.44 ps`); `skew_retime` **`PASS_PROVED`** (`16 -> 12.8 ps`, `0` hold / `0` UPF vios) | Dual closure + leakage validation verified in both `T41` and benchmark harness |
| **Y6 (`VIR`/`JIT`)** | `VcsEngine` 2/4-state, Gear-1/2 JIT | Gear-1 **`0.0184 ms`** (`wx_jit_active=true`, `2s=6`, `4s=0`); Gear-2 cold `38.00 ms` / warm **`0.0771 ms`** (`cached=1`); `sim_jit` `39.95M cyc/s` (`1.252 ms` vs ref `1.350 ms`; `77.75M cyc/s` in `T43`) | `T42` verifies `known=1000` (matches `iverilog`), `tmerge=1xx0`, `xmerge=xxxx` |
| **Y7 (`SLP`/`GEM`)** | `SLP`, `RepCut`, `GEM` `65k`-stream | `SLP` **`398.77M cyc/s`** (`0.125 ms`); `RepCut` 4t `31.44M cyc/s` (`0` barriers, `0%` rep overhead); `GEM` `OpenCL_Boomerang_8192b` **`244.26 Geval/s`** (`500` SA1 faults detected, `0` CPU mismatches, `175.20 ms`) | Executed on `pocl` `cpu-skylake-avx512` (no discrete GPU attached on VM; CUDA offload path compiled & ready) |
| **Y8 (`VRF`/`VRL`)** | SDF, SVA/UCIS, FST/CoW, `5/5` IPs & `mock28` QoR/LEC | SDF `2` vios / `1` glitch rej; Cov `100%` line / `100%` branch / `72.73%` toggle (`31` pass / `32` fail / `31` cover); FST `1674 B` (`387` events, `zstd=true`), `.pidx` `105 B` (`0.000072 ms` query), CoW save `0.059 ms`; `5/5` read-only IPs `ok=true` (`ate_axi_write_dma` `352` ops, `b11_upf_soc` `90` ops, `b12_quad_rv32imc_soc` `11978` ops, `ddr5_request_queue` `55` ops, `pcie_lcrc32_calc` `5565` ops) | `stock_vs_sota_mock28` (`dp_top`, `mock28_stdcell_svt_tt_0p90v_25c`): Stock `435977e97` (`abc`) `675.59 ps` / `148` cells / `633.78 ms` vs SOTA v2 (`zero_abc` + `ADDFX0P5_9TSVT`) `801.70 ps` / `359` cells / **`570.83 ms`** (`1.11x` faster synth, `WNS=+1198.30 ps`, **`PASS_PROVED`** via `45` Liberty wrappers). Note: LibreLane `v3.1.1` plugin integration resides in `integrations/openlane/phoenix_librelane_plugin.py` from `M0–M8`; `VRL-05` here ran OpenSTA `2.6.0` + formal LEC directly on `mock28` |
