# Phoenix `yosys-dev` SOTA v2 Progress Dashboard (8 Waves: `Y1–Y8`)

Last updated: 2027-01-02 · Plan version: 2.0 · Repository: `phoenix-hacking/yosys-dev`.

[SOTA v2 8-Wave Execution Plan](SOTA_V2_EXECUTION_PLAN.md) · [8-Wave Deliverables Manifest](docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json) · [Hardware & ISA Lock v2](docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json) · [Completed M0–M8 & R01–R08 Foundation (`240/240` + `48/48`)](ASIC_PROGRESS.md).

---

## Current Program State

**Foundation (`M0–M8` = `240 / 240` core tasks, `R01–R08` = `48 / 48` research tasks, `T0–T31` = `32 / 32` tests) is ACCEPTED and locked. SOTA v2 (`Waves Y1–Y8`, Milestones `M9–M16`, `16` workstreams `ARN..VRL`, `96` deliverable tasks) is specified, hardware-locked, and READY for Wave Y1 execution.**

| Measure | Current evidence-backed status |
| :--- | :--- |
| Foundation `M0–M8` + `R01–R08` + `T0–T31` | **ACCEPTED** (`240 / 240` core, `48 / 48` research, `32 / 32` `T0–T31` tests PASS) |
| SOTA v2 Waves (`Y1–Y8`) | **0 / 8 accepted** (`8 / 8` waves specified & `READY`) |
| SOTA v2 Milestones (`M9–M16`) | **0 / 8 accepted** |
| SOTA v2 Workstreams (`ARN..VRL`) | **0 / 16 accepted** |
| SOTA v2 Deliverable Tasks | **0 / 96 accepted** (`96` falsifiable checkboxes audited) |
| SOTA v2 Regression Suite (`T32–T47`) | **0 / 16 accepted** (`T0–T31` active baseline green) |
| Hardware & SIMD/GPU Lock v2 | [`docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json`](docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json) (`sha256:789b8982c323e621401ab8739e2ee25cef46083b52a08ee4231a629b228b32f1`) |
| Deliverables Manifest v2 | [`docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json`](docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json) (`sha256:ab6cce8c00d9321ee5e2ed70687fed4403eebce43610acd7ab67a2c42dac44ef`) |
| Verified Host Compute Capabilities | `INTEL(R) XEON(R) PLATINUM 8581C` (`AVX2`, `BMI2`, `AVX-512F/DQ/BW/VL/VBMI/VNNI/BITALG/VPOPCNTDQ`, `GFNI`) + `OpenCL 3.0 ICD` (`pocl` `cpu-skylake-avx512`) + optional `CUDA` |

---

## 8-Wave Milestone & Deliverables Board

| Wave | Milestone | Scope & C++20 Deliverables | Accepted / Total | State | Tests |
| :--- | :--- | :--- | ---: | :--- | :--- |
| **Wave Y1** | `M9` | `100M+`-gate `FlatGraphArena` (`16 B/node`), `PackedSigChunk`, sharded `IdString`, Chase-Lev pool & `AVX-512`/`OpenCL`/`CUDA` dispatch | 0 / 12 | `READY` | `T32–T33` |
| **Wave Y2** | `M10` | `512`-way `vpternlogq` AVX-512 & `65,536`-way GPU FRAIG, ODC SAT-sweeping & `DACPara` parallel AIG/MIG/XAG rewriting + choice DAGs | 0 / 12 | `READY` | `T34–T35` |
| **Wave Y3** | `M11` | Vectorized `K=6..9` `__m512i` priority-cut, `AVX-512VBMI`/`GFNI` NPN matching, depth-3 Liberty supergates & dual-output `HA`/`FA`/`CSA` mapper | 0 / 12 | `READY` | `T36–T37` |
| **Wave Y4** | `M12` | Embedded `Phoenix::HeteroTimer`: 16-arc/instr AVX-512 & GPU NLDM + CCS Pi-model + Flute/Arnoldi RC + 10-corner POCV/CPPR `< 0.2 ms` COI STA | 0 / 12 | `READY` | `T38–T39` |
| **Wave Y5** | `M13` | `HeteroTimer`-coupled `E-Syn` E-graph extraction, continuous Lagrangian `\lambda`-sizing + Multi-Vt, van Ginneken cloning & skew/hold retiming | 0 / 12 | `READY` | `T40–T41` |
| **Wave Y6** | `M14` | `Phoenix::VcsEngine` Core: `read_slang` SV-2023 lowering, dual-rail `(val, xz)` 4-state + 2-state prover, `< 0.5 s` W^X JIT, 256-shard cache & `ARMOR`/`ESSENT` | 0 / 12 | `READY` | `T42–T43` |
| **Wave Y7** | `M15` | `Phoenix::VcsEngine` Turbo: cross-instance `AVX-512` SLP & bit-slicing, `RepCut` 0-barrier multicore fibers & `GEM` 8192-bit GPU boomerang + `65k`-stream fault engine | 0 / 12 | `READY` | `T44–T45` |
| **Wave Y8** | `M16` | Full VCS Signoff Parity: IEEE 1497 SDF timing wheel, bit-NFA SVA + SIMD coverage, `svdpi.h`/`vpi_user.h` + CoW checkpoints, async LZ4/Zstd FST & `10M+`-gate SoC signoff | 0 / 12 | `READY` | `T46–T47` |
| **Total** | **`M9–M16`** | **8-Wave Beyond-SOTA Synthesis, Physical Timing & VCS Simulation Program** | **0 / 96** | **`READY`** | **`T32–T47`** |

---

## 16-Workstream Deliverables Ledger

| ID | Wave / Milestone | Workstream Title | Primary Deliverable Files | Accepted | State |
| :--- | :--- | :--- | :--- | ---: | :--- |
| `ARN` | `Y1` / `M9` | CSR/SoA `FlatGraphArena`, `PackedSigChunk` & `mmap` | `kernel/flat_arena.{h,cc}`, `kernel/packed_sig.h` | 0 / 6 | `READY` |
| `PAR` | `Y1` / `M9` | Sharded `IdString`, Epoch `SigMap`, Work-Stealing & Accel Dispatch | `kernel/work_stealing_pool.h`, `kernel/phoenix_accel.{h,cc}`, `CMakeLists.txt` | 0 / 6 | `READY` |
| `FRG` | `Y2` / `M10` | `512`-Way AVX-512 & `65k`-Way GPU FRAIG + ODC SAT Sweeper | `passes/phoenix/phoenix_simd_fraig.cc` | 0 / 6 | `READY` |
| `RWR` | `Y2` / `M10` | Level-Parallel AIG/MIG/XAG Rewriting & Lossless Choice DAGs | `passes/phoenix/phoenix_gpu_rewrite.cc`, `passes/phoenix/phoenix_mig_xag.cc` | 0 / 6 | `READY` |
| `CUT` | `Y3` / `M11` | Vectorized `K=6..9` `__m512i` Priority-Cut Choice Mapper | `passes/phoenix/phoenix_cut_mapper.cc` | 0 / 6 | `READY` |
| `NPN` | `Y3` / `M11` | `AVX-512VBMI`/`GFNI` NPN & Dual-Output `HA`/`FA`/`CSA` Supergates | `passes/phoenix/phoenix_supergate_lib.{h,cc}`, `passes/phoenix/phoenix_csa_share.cc` | 0 / 6 | `READY` |
| `STA` | `Y4` / `M12` | Flattened-CSR AVX-512/GPU 10-Corner NLDM & CCS Delay Engine | `passes/phoenix/phoenix_hetero_sta.{h,cc}` | 0 / 6 | `READY` |
| `RCX` | `Y4` / `M12` | Analytical Flute/Arnoldi RC, POCV/CPPR & `< 0.2 ms` COI STA | `passes/phoenix/phoenix_hetero_sta.cc`, `passes/phoenix/phoenix_tim_phy.cc` | 0 / 6 | `READY` |
| `ESN` | `Y5` / `M13` | `HeteroTimer`-Coupled `E-Syn` Delay/Congestion E-Graph Extraction | `passes/phoenix/phoenix_esyn_qor.cc`, `passes/phoenix/phoenix_egraph_opt.cc` | 0 / 6 | `READY` |
| `LRS` | `Y5` / `M13` | Continuous Lagrangian `\lambda`-Sizing, Multi-Vt, Cloning & Retiming | `passes/phoenix/phoenix_lagrangian_sizer.cc`, `passes/phoenix/phoenix_datapath_retime.cc` | 0 / 6 | `READY` |
| `VIR` | `Y6` / `M14` | `read_slang` SV-2023 Lowering, Dual-Rail 4-State & 2-State Prover | `backends/phoenix_sim/vcs_ir.{h,cc}` | 0 / 6 | `READY` |
| `JIT` | `Y6` / `M14` | `< 0.5 s` W^X JIT, 256-Shard Native Cache & `ARMOR`/`ESSENT` | `backends/phoenix_sim/vcs_jit_compiler.{h,cc}`, `backends/phoenix_sim/vcs_armor_essent.cc` | 0 / 6 | `READY` |
| `SLP` | `Y7` / `M15` | `AVX-512` Cross-Tile/Bit-Slice SLP & `RepCut` 0-Barrier Multicore | `backends/phoenix_sim/vcs_slp_avx512.cc`, `backends/phoenix_sim/vcs_partitioner.cc` | 0 / 6 | `READY` |
| `GEM` | `Y7` / `M15` | `GEM` `8,192`-Bit GPU Boomerang Emulator & `65k`-Stream Faults | `backends/phoenix_sim/vcs_gpu_gem.{h,cc}` | 0 / 6 | `READY` |
| `VRF` | `Y8` / `M16` | IEEE 1497 SDF Wheel, Bit-NFA SVA, SIMD Coverage & DPI-C/VPI | `backends/phoenix_sim/vcs_sdf_timing.cc`, `vcs_sva_cov.cc`, `vcs_dpi_vpi.cc` | 0 / 6 | `READY` |
| `VRL` | `Y8` / `M16` | Parallel LZ4/Zstd FST+`.pidx` Streamer & `10M–100M+` SoC Signoff | `backends/phoenix_sim/vcs_fst_stream.cc`, `tools/run_sota_v2_8wave_benchmarks.py` | 0 / 6 | `READY` |
