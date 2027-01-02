# Stock Yosys `435977e97` vs Phoenix `yosys-dev` SOTA v4 Comparison Report

- **Stock Control Binary:** `/tmp/yosys_stock_435977e97/build/yosys` (`sha256:c36409de8845ccee7ce631eafe165745b4766265c83c43d7d8ecb8664dfd4aff`)
- **Phoenix SOTA v4 Binary:** `build/yosys` (`sha256:eca11acf30205f21d7de1a134da93d7b525f0e2202fb269e41e46fb331f1f1b5`)
- **Lock SHA-256:** `sha256:3e1dd83a8c5394a55f3297316ad5b0dad28772df49e160734c6213a190d70049`
- **Manifest SHA-256:** `sha256:597564ceaeb25d72a41baee770eab61722d82e8ee76edb7c379647a0203d8278`
- **Summary JSON SHA-256:** `sha256:594a7e6b17eb59820c3125046c9b00c3a8bea8e99696ce3cdba64d5845dd71cd`

## 1. Synthesis PPA (`mock28` SVT TT 0.90V 25°C, OpenSTA 2.6.0)

| Benchmark | Stock Delay (ps) | SOTA v4 Delay (ps) | Delay Δ | Stock Cells | SOTA v4 Cells | Cells Δ | Stock Area (μm²) | SOTA v4 Area (μm²) | Area Δ | Verify |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `dp_top` | 711.10 | **387.70** | **-45.5%** | 148 | **122** | **-17.6%** | 143.73 | 266.04 | +85.1% | `PASS_PROVED` |
| `mac4_4x4` | 748.80 | **625.00** | **-16.5%** | 267 | **141** | **-47.2%** | 224.64 | 251.55 | +12.0% | `SIM_ERRS=0` |
| `mac4_8x8` | 1125.90 | **830.30** | **-26.2%** | 1110 | **503** | **-54.7%** | 918.90 | 917.19 | -0.2% | `SIM_ERRS=0` |
| `ctrl_arb_top` | 446.00 | **411.30** | **-7.8%** | 88 | **213** | **+142.1%** | 51.75 | 212.49 | +310.6% | `PASS_PROVED` |

## 2. Physical Correlation, TI-Resyn & Zero-I/O Power Closure

- **Multi-node `ctrl_arb_top`:** `mock7` = `285` cells, `mock3` = `305` cells
- **`dp_top` Pure `phoenix_mch_map -sota_v4 -lut_k 8`:** `choices_added=272`, `supergate_matches=91`, `mffc_area_recovered_cells=16`, `phase_invs_eliminated=49`
- **iSpatial vs OpenROAD `v2.0-17598-ga008522d8` (`mock28` `dp_top`):** iSpatial `WPD = 383.39 ps` (`place_ms=0.15 ms`, `rudy_peak=72.888`) vs OpenROAD `387.70 ps`
- **`phoenix_sim_ppa_opt` (`ppa_top`, `zero_saif_io=true`):** `51.43 → 32.01 µW` (**`-37.8%`**), glitches `1780 → 1301`, `downsized=123`, `pins_swapped=33`, `WPD 177.56 → 177.04 ps`, LEC `PASS_PROVED`

## 3. Simulation Throughput (`tile8_top`, 20000 cycles unless noted)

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

## 4. Sibling Production IPs (`read_slang` + `phoenix_vcs_compile -parallel_lower`, Read-Only)

Passed: **`5 / 5`**

| IP | OK | Ops | FFs | Wide Ops | Merkle Digest |
| :--- | :--- | ---: | ---: | ---: | :--- |
| `b11_upf_soc` | `true` | 90 | 0 | 0 | `c45236902e713459` |
| `b12_quad_rv32imc_soc` | `true` | 14283 | 12 | 449 | `865b36c9d2879a62` |
| `ate_axi_write_dma` | `true` | 434 | 12 | 14 | `d3e415bf20503929` |
| `pcie_lcrc32_calc` | `true` | 5895 | 0 | 0 | `f03439b9a4b7a5e5` |
| `ddr5_request_queue` | `true` | 81 | 3 | 13 | `ea3c3b715ee49193` |
