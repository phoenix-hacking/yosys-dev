/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y7 (M15 / GEM-01..06)
 *
 *  GEM 8,192-bit GPU/OpenCL Boomerang Layer Compiler & 65,536-Stream Lockstep
 *  Batch Regression / ISO-26262 Fault Simulator (sa0 / sa1 / seu).
 */

#ifndef PHOENIX_VCS_GPU_GEM_H
#define PHOENIX_VCS_GPU_GEM_H

#include "backends/phoenix_sim/vcs_ir.h"
#include "kernel/phoenix_accel.h"

#include <cstdint>
#include <string>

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

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_VCS_GPU_GEM_H
