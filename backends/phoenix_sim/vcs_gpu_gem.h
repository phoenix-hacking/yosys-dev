/*
 *  yosys-dev -- Phoenix SOTA v2/v4 Waves Y7 & Y23 (M15, M31 / GEM-01..06, GMV-01..06)
 *
 *  GEM 8,192-bit GPU/OpenCL Boomerang Layer Compiler, 65,536-Stream Lockstep
 *  Batch Regression / ISO-26262 Fault Simulator, and Wave Y23 Spatial
 *  3-input LUT (lut3_imm8) Virtual-VLIW GPU Compiler.
 */

#ifndef PHOENIX_VCS_GPU_GEM_H
#define PHOENIX_VCS_GPU_GEM_H

#include "backends/phoenix_sim/vcs_ir.h"
#include "kernel/phoenix_accel.h"

#include <cstdint>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

enum class FaultMode : uint8_t {
	None = 0,
	SA0  = 1,
	SA1  = 2,
	SEU  = 3,
};

struct GemEmulResult {
	bool ok = false;
	std::string backend_tier;
	uint32_t boomerang_layers = 0;
	uint32_t sram_local_bits = 8192;
	uint32_t num_streams = 0;
	uint32_t cycles = 0;
	uint32_t ops_per_cycle = 0;
	uint64_t total_gate_evals = 0;
	double elapsed_ms = 0.0;
	double gate_evals_per_sec = 0.0;
	uint32_t faults_detected = 0;
	uint64_t lane0_cpu_mismatch = 0;
	uint64_t lane0_checksum = 0;
	std::string fault_mode;
};

GemEmulResult run_gem_boomerang_emul(const VcsSimIR &ir, uint32_t num_streams, uint32_t cycles,
                                     FaultMode fault_mode, AccelTier tier);

// Wave Y23 (GMV-01..06): Spatial GEM 3-input LUT Virtual-VLIW GPU Compiler
struct GemVliwInstr {
	uint32_t dst_slot = 0;    // signal slot in virtual SRAM cluster (or ir signal id)
	uint32_t src_a = 0;
	uint32_t src_b = 0;
	uint32_t src_c = 0;
	uint8_t lut3_imm8 = 0;    // exact 3-input Boolean truth table: bit (c<<2)|(b<<1)|a
	uint8_t width = 1;        // <= 64 (1 => bitwise vpternlogq/lut3; >1 => word op)
	uint8_t level = 0;
	uint8_t cluster_bank = 0; // bank-conflict-free 0..127 local SRAM cluster mapping
	uint8_t op_kind = 0;      // 0 = pure LUT3, else fallback VcsOpKind for ADD/SUB/SHL/SHR/MUL
	uint64_t imm_val = 0;
};

struct GemVliwResult {
	bool ok = false;
	std::string backend_tier;
	uint32_t vliw_bundles = 0;
	uint32_t lut3_instrs = 0;
	uint32_t max_level = 0;
	uint32_t sram_clusters = 0;
	uint32_t sram_local_bits = 8192;
	uint32_t cycles = 0;
	uint64_t cpu_mismatches = 0;
	uint64_t checksum = 0;
	double compile_ms = 0.0;
	double elapsed_ms = 0.0;
};

GemVliwResult run_gem_vliw_spatial_sim(const VcsSimIR &ir, uint32_t cycles, AccelTier tier,
                                       uint64_t seed = 0x564C4957ULL);

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_VCS_GPU_GEM_H
