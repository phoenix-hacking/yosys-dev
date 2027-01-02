/*
 *  yosys-dev -- Phoenix SOTA v2/v4 Waves Y6 & Y22 (M14, M30 / JIT-01..05, RJT-01..06, SMP-01..06)
 *
 *  Gear-1 Instant Zero-Dependency W^X x86-64 JIT (10-GPR linear-scan reg alloc,
 *    native dual-rail 4-state W^X thunk, native ESSENT test/jz block jumps)
 *  Gear-2 256-Shard Merkle-Cached Native C++20 Compiler
 *  ARMOR macro-op coarsening, intra-design 8-tile AVX-512 SIMD packing &
 *  SimPart full-cone 0/1-barrier multicore persistent thread pool.
 */

#ifndef PHOENIX_VCS_JIT_COMPILER_H
#define PHOENIX_VCS_JIT_COMPILER_H

#include "backends/phoenix_sim/vcs_ir.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

enum class VcsBcOpcode : uint8_t {
	NOP = 0,
	CONST_2S,
	COPY_2S,
	NOT_2S,
	AND_2S,
	NAND_2S,
	OR_2S,
	NOR_2S,
	XOR_2S,
	XNOR_2S,
	ADD_2S,
	SUB_2S,
	MUL_2S,
	SHL_2S,
	SHR_2S,
	MUX_2S,
	AND_XOR_2S, // dst = (a & b) ^ c
	ADD_ADD_2S, // dst = a + b + c
	EVAL_4S_IDX,
	HALT
};

struct VcsBytecodeOp {
	VcsBcOpcode opc = VcsBcOpcode::NOP;
	uint8_t width = 1;
	uint16_t flags = 0;
	uint32_t dst = 0;
	uint32_t a = 0;
	uint32_t b = 0;
	uint32_t c = 0;
	uint64_t imm = 0;
	uint32_t group_id = 0;
	uint32_t orig_op_idx = 0;
};

struct VcsArmorStats {
	uint32_t ops_before = 0;
	uint32_t ops_after = 0;
	uint32_t macro_ops_fused = 0;
	uint32_t unique_templates = 0;
	uint32_t total_template_instances = 0;
	double l1i_reduction_ratio = 1.0;
};

// Gear-1: Instant bytecode + register-allocated 2-state & dual-rail 4-state W^X x86-64 JIT
class VcsGear1Jit {
public:
	VcsGear1Jit() = default;
	~VcsGear1Jit();

	VcsGear1Jit(const VcsGear1Jit &) = delete;
	VcsGear1Jit &operator=(const VcsGear1Jit &) = delete;

	bool compile(const VcsSimIR &ir, bool enable_native_wx = true);
	bool compile_subset(const VcsSimIR &ir, const std::vector<uint32_t> &op_indices, bool enable_native_wx = true);
	void release();

	void eval_comb(const VcsSimIR &ir, VcsState &st) const;
	void eval_subset_2s(uint64_t *val) const;

	double run_cycles(const VcsSimIR &ir, VcsState &st, uint64_t cycles, uint64_t toggle_mask = 0ULL) const;

	bool using_wx_jit() const { return wx_fn_ != nullptr || wx4s_fn_ != nullptr; }
	bool using_wx4s_jit() const { return wx4s_fn_ != nullptr; }
	int wx_errno() const { return wx_errno_; }
	size_t jit_code_bytes() const { return code_size_; }
	double compile_ms() const { return compile_ms_; }
	uint32_t reg_alloc_hits() const { return reg_alloc_hits_; }
	uint32_t jit_4state_ops() const { return jit_4state_ops_; }
	uint32_t essent_native_jumps() const { return essent_native_jumps_; }
	const VcsArmorStats &armor_stats() const { return armor_; }
	const std::vector<VcsBytecodeOp> &bytecode() const { return bc_; }

private:
	using JitFn = void (*)(uint64_t *val);
	using Jit4sFn = void (*)(uint64_t *val, uint64_t *xz, uint64_t *dirty);

	bool emit_x86_64_wx_thunk(const std::vector<VcsBytecodeOp> &ops, uint32_t num_sigs);
	bool emit_x86_64_wx4s_thunk(const VcsSimIR &ir, const std::vector<uint32_t> &op_indices);

	std::vector<VcsBytecodeOp> bc_;
	bool all_ops_2s_ = false;
	bool has_wide_ = false;
	void *code_mem_ = nullptr;
	size_t code_size_ = 0;
	JitFn wx_fn_ = nullptr;
	Jit4sFn wx4s_fn_ = nullptr;
	int wx_errno_ = 0;
	double compile_ms_ = 0.0;
	uint32_t reg_alloc_hits_ = 0;
	uint32_t jit_4state_ops_ = 0;
	uint32_t essent_native_jumps_ = 0;
	VcsArmorStats armor_;
};

// Gear-2: Up to 256 Merkle-hashed native C++20 shared-library shards compiled via g++ -O3 -shared -fPIC
struct VcsShardInfo {
	uint32_t shard_id = 0;
	uint32_t op_begin = 0;
	uint32_t op_end = 0;
	std::string merkle_sha256;
	std::string so_path;
	bool cache_hit = false;
};

class VcsGear2ShardCompiler {
public:
	VcsGear2ShardCompiler() = default;
	~VcsGear2ShardCompiler();

	VcsGear2ShardCompiler(const VcsGear2ShardCompiler &) = delete;
	VcsGear2ShardCompiler &operator=(const VcsGear2ShardCompiler &) = delete;

	bool compile_sharded(const VcsSimIR &ir, const std::string &cache_dir, int max_shards = 256,
	                     const std::string &cxx = "g++");
	void release();

	void eval_comb(const VcsSimIR &ir, VcsState &st) const;

	uint32_t shards_total() const { return static_cast<uint32_t>(shards_.size()); }
	uint32_t shards_cached() const { return cached_count_; }
	uint32_t shards_rebuilt() const { return rebuilt_count_; }
	double compile_ms() const { return compile_ms_; }
	const std::vector<VcsShardInfo> &shards() const { return shards_; }

private:
	using ShardEvalFn = void (*)(uint64_t *val, uint64_t *xz, uint64_t *dirty);
	std::vector<VcsShardInfo> shards_;
	std::vector<void*> dl_handles_;
	std::vector<ShardEvalFn> shard_fns_;
	uint32_t cached_count_ = 0;
	uint32_t rebuilt_count_ = 0;
	double compile_ms_ = 0.0;
};

void apply_armor_coarsening(const VcsSimIR &ir, std::vector<VcsBytecodeOp> &bc_out, VcsArmorStats &stats_out);

struct EssentActivityTracker {
	uint64_t groups_checked = 0;
	uint64_t groups_skipped = 0;
	uint64_t ops_evaluated  = 0;

	void reset() { groups_checked = groups_skipped = ops_evaluated = 0; }
	double skip_rate() const {
		return groups_checked > 0 ? static_cast<double>(groups_skipped) / static_cast<double>(groups_checked) : 0.0;
	}
};

struct VcsPartitionResult {
	int threads = 1;
	uint32_t total_ops = 0;
	uint32_t replicated_ops = 0;
	double replication_overhead_pct = 0.0;
	int mid_cycle_barriers = 0;
	uint32_t partitions_jitted = 0;
	uint64_t cycles_run = 0;
	double elapsed_ms = 0.0;
	double cycles_per_sec = 0.0;
	uint64_t output_checksum = 0;
};

VcsPartitionResult run_repcut_partition_sim(const VcsSimIR &ir, int threads, double max_rep_pct,
                                            uint64_t cycles, uint64_t seed = 0x50485832ULL);

struct VcsSlpResult {
	uint32_t lanes = 8;
	uint32_t iso_groups_vectorized = 0;
	uint32_t bitsliced_ops = 0;
	std::string selected_tier;
	uint64_t cycles_run = 0;
	double elapsed_ms = 0.0;
	double cycles_per_sec = 0.0;
	uint64_t checksum = 0;
};

VcsSlpResult run_slp_avx512_sim(const VcsSimIR &ir, uint64_t cycles, bool allow_avx512 = true);

// Wave Y22 (RJT-05): Intra-design 8-tile AVX-512 ARMOR + Dedup packing for a single testbench
struct VcsArmorIntraResult {
	uint32_t tiles_packed = 8;
	uint32_t unique_templates = 0;
	uint32_t dedup_ops_saved = 0;
	uint32_t cpu_mismatches = 0;
	std::string backend;
	uint64_t cycles_run = 0;
	double elapsed_ms = 0.0;
	double cycles_per_sec = 0.0;
	uint64_t checksum = 0;
};

VcsArmorIntraResult run_armor_intra_design_sim(const VcsSimIR &ir, uint64_t cycles,
                                               uint32_t num_tiles = 8, bool allow_avx512 = true);

// Wave Y8/Y21 checkpointing (vcs_dpi_vpi.cc)
bool vcs_save_checkpoint(const std::string &path, const VcsState &st, double *elapsed_ms = nullptr);
bool vcs_load_checkpoint(const std::string &path, VcsState &st, double *elapsed_ms = nullptr);
bool vcs_run_dpi_library(const std::string &so_path, const VcsSimIR &ir, VcsState &st,
                         int steps, std::string &err_out, int *dpi_calls_out = nullptr);

// Wave Y8 async FST + .pidx streamer (vcs_fst_stream.cc)
struct VcsFstStats {
	bool ok = false;
	uint64_t events_emitted = 0;
	uint64_t bytes_fst = 0;
	uint64_t bytes_pidx = 0;
	bool zstd_used = false;
	double dump_ms = 0.0;
	double pidx_query_ms = 0.0;
	uint32_t pidx_hits = 0;
};

VcsFstStats vcs_stream_fst_with_pidx(const VcsSimIR &ir, const VcsState &base_st,
                                     const std::string &fst_path, const std::string &pidx_path,
                                     uint64_t cycles, bool use_zstd = true);

void vcs_bind_active_context(const VcsSimIR *ir, VcsState *st);

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_VCS_JIT_COMPILER_H
