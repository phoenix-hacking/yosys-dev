/*
 *  yosys-dev -- Phoenix SOTA v2/v4 Waves Y6 & Y21 (M14, M29 / VIR-01..06, SHD-01..06, MEM-01..06)
 *
 *  Phoenix::VcsSimIR — Cache-aligned SoA simulation IR supporting:
 *    - Exact dual-rail 4-state (val, xz) semantics: 0=(0,0), 1=(1,0), X=(0,1), Z=(1,1)
 *    - VCS-compatible +xprop=off|tmerge|xmerge conditional & clock-edge X-propagation
 *    - Static 2-state island prover stripping the xz rail on proven X-free sub-cones
 *    - Feedback-arc-set SCC ordering for deterministic combinational convergence
 *    - Both RTL word-level cells ($add/$mul/$mux/...) and mapped gate-level netlists
 *    - Wave Y21: >64b wide-bus AVX-512/scalar multi-word ops, 4KB-page Copy-on-Write
 *      $mem_v2/$memrd_v2/$memwr_v2/$meminit_v2, $dlatch lowering, IEEE 1800 stratified
 *      multi-clock scheduler, and parallel sharded lowering via WorkStealingPool.
 */

#ifndef PHOENIX_VCS_IR_H
#define PHOENIX_VCS_IR_H

#include "kernel/yosys.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

enum class XPropMode : uint8_t {
	Off    = 0,
	TMerge = 1, // VCS tmerge: X select -> merge differing bits to X
	XMerge = 2, // VCS xmerge: X select -> corrupt whole target to X
};

enum class VcsOpKind : uint8_t {
	NOP = 0,
	CONST,
	BUF,
	NOT,
	AND,
	NAND,
	OR,
	NOR,
	XOR,
	XNOR,
	ADD,
	SUB,
	MUL,
	SHL,
	SHR,
	SSHR,
	EQ,
	NE,
	EQX,
	LT,
	LE,
	GT,
	GE,
	MUX,      // op = sel ? b : a  (a=in[0], b=in[1], sel=in[2])
	REDUCE_OR,
	REDUCE_AND,
	REDUCE_XOR,
	TRI_RESOLVE,
	SLICE_WIDE, // op.in[0] wide/narrow src, op.imm_val = bit offset
	CONCAT_WIDE // op.in[0] low, op.in[1] high, op.imm_val = low bit width
};

struct VcsSigDesc {
	std::string name;
	uint32_t id = 0;
	uint16_t width = 1;       // clamped to 64b word slot per lane for <=64b fast path
	uint32_t full_width = 1;  // exact arbitrary RTL width (may exceed 64b!)
	uint32_t wide_offset = UINT32_MAX; // offset into VcsState::wide_val/wide_xz when full_width > 64
	uint16_t num_words = 1;   // ceil(full_width / 64)
	uint8_t is_pi = 0;
	uint8_t is_po = 0;
	uint8_t is_ff_q = 0;
	uint8_t is_clk = 0;
	uint8_t is_rst = 0;
	uint8_t is_two_state = 0; // proved X/Z-free by static island prover!
	uint32_t mod_template_id = 0;
	uint64_t init_val = 0;
	uint64_t init_xz  = 0;
	std::vector<uint64_t> wide_init_val;
	std::vector<uint64_t> wide_init_xz;
};

struct VcsOp {
	VcsOpKind kind = VcsOpKind::NOP;
	uint32_t dst = 0;
	uint32_t in[3] = {0, 0, 0};
	uint8_t num_in = 0;
	uint8_t width = 1;       // clamped <= 64 for fast path
	uint16_t full_width = 1; // exact width (may exceed 64)
	uint8_t is_wide = 0;     // 1 when dst or any operand has full_width > 64
	uint8_t is_two_state = 0;
	uint8_t is_signed = 0;
	uint64_t imm_val = 0;
	uint64_t imm_xz  = 0;
	uint32_t group_id = 0; // module/activity domain for ESSENT & ARMOR
};

struct VcsFf {
	uint32_t q_sig = 0;
	uint32_t d_sig = 0;
	uint32_t clk_sig = UINT32_MAX;
	uint32_t rst_sig = UINT32_MAX;
	uint32_t en_sig  = UINT32_MAX;
	uint8_t clk_neg = 0;
	uint8_t rst_neg = 0;
	uint8_t rst_async = 0;
	uint8_t en_neg = 0;
	uint64_t rst_val = 0;
	uint64_t rst_xz  = 0;
	std::vector<uint64_t> wide_rst_val;
	std::vector<uint64_t> wide_rst_xz;
};

struct VcsLatchDesc {
	uint32_t q_sig = 0;
	uint32_t d_sig = 0;
	uint32_t en_sig = UINT32_MAX;
	uint8_t en_neg = 0;
};

struct VcsMemRdPort {
	uint32_t addr_sig = 0;
	uint32_t data_sig = 0;
	uint32_t clk_sig = UINT32_MAX;
	uint32_t en_sig = UINT32_MAX;
	uint8_t clk_en = 0;
	uint8_t clk_neg = 0;
	uint8_t transparent = 0;
};

struct VcsMemWrPort {
	uint32_t addr_sig = 0;
	uint32_t data_sig = 0;
	uint32_t en_sig = UINT32_MAX;
	uint32_t clk_sig = UINT32_MAX;
	uint8_t clk_en = 0;
	uint8_t clk_neg = 0;
	uint8_t wide_en = 0; // bit-enable mask width matches data width
};

struct VcsMemDesc {
	std::string name;
	uint32_t size = 0;       // depth in words (relative to start_offset)
	uint32_t start_offset = 0;
	uint32_t width = 8;
	uint32_t abits = 1;
	std::vector<VcsMemRdPort> rd_ports;
	std::vector<VcsMemWrPort> wr_ports;
	std::vector<std::pair<uint32_t, uint64_t>> init_val;
	std::vector<std::pair<uint32_t, uint64_t>> init_xz;
};

// 4KB-page Copy-on-Write SRAM state (512 x uint64_t = 4,096 bytes per page)
struct VcsCowMemState {
	static constexpr uint32_t WORDS_PER_PAGE = 512u;
	struct CowPage {
		std::array<uint64_t, WORDS_PER_PAGE> words{};
	};
	uint32_t depth = 0;
	uint32_t width = 8;
	uint32_t num_pages = 0;
	std::vector<std::shared_ptr<CowPage>> val_pages;
	std::vector<std::shared_ptr<CowPage>> xz_pages;
	std::vector<uint8_t> dirty_pages;

	void init(const VcsMemDesc &desc);
	void clone_from(const VcsCowMemState &other);
	void read_u64(uint32_t addr, uint64_t &v_out, uint64_t &x_out) const;
	void write_u64(uint32_t addr, uint64_t v, uint64_t x, uint64_t mask);
	uint32_t count_dirty_pages() const;
	uint32_t count_allocated_pages() const;
};

struct VcsClockSpec {
	std::string name;
	uint32_t sig_id = UINT32_MAX;
	uint64_t period_ps = 1000;
	uint64_t next_edge_ps = 500;
	bool next_rising = true;
};

struct VcsModTemplate {
	std::string signature;
	uint32_t op_count = 0;
	uint32_t instance_count = 1;
};

struct VcsAssertion {
	std::string name;
	uint32_t en_sig = 0;
	uint32_t prop_sig = 0;
	uint8_t is_cover = 0;
};

struct alignas(64) VcsState {
	std::vector<uint64_t> val;
	std::vector<uint64_t> xz;
	std::vector<uint64_t> prev_val;
	std::vector<uint64_t> prev_xz;
	std::vector<uint64_t> wide_val;
	std::vector<uint64_t> wide_xz;
	std::vector<uint64_t> prev_wide_val;
	std::vector<uint64_t> prev_wide_xz;
	std::vector<VcsCowMemState> mems;
	std::vector<uint64_t> group_dirty; // ESSENT hierarchical 64-bit activity masks
	uint64_t cycle = 0;
	uint64_t time_ps = 0;

	void init_from_ir(const struct VcsSimIR &ir, bool start_x_uninit = false);
	VcsState clone_cow() const;
};

struct VcsSimIR {
	std::string top_name;
	XPropMode xprop_mode = XPropMode::Off;
	std::vector<VcsSigDesc> sigs;
	std::unordered_map<std::string, uint32_t> sig_map;
	std::vector<VcsOp> ops;           // topologically ordered combinational ops
	std::vector<VcsFf> ffs;
	std::vector<VcsLatchDesc> latches;
	std::vector<VcsMemDesc> mems;
	std::vector<uint32_t> pi_sigs;
	std::vector<uint32_t> po_sigs;
	std::vector<uint32_t> clk_sigs;
	std::vector<VcsModTemplate> templates;
	std::vector<VcsAssertion> asserts;

	// Wide storage pool size
	uint32_t wide_words_total = 0;

	// Statistics
	uint32_t two_state_ops = 0;
	uint32_t four_state_ops = 0;
	uint32_t wide_ops = 0;
	uint32_t num_groups = 1;
	uint32_t feedback_arcs_broken = 0;
	uint64_t merkle_digest = 0;
	double parallel_lower_ms = 0.0;

	uint32_t add_sig(const std::string &name, uint32_t width = 1);
	uint32_t find_sig(const std::string &name) const;
	void ensure_wide_storage(uint32_t sid, uint32_t full_w);

	// Lower RTLIL::Module (after proc/flatten/opt or gate-level) into VcsSimIR
	bool lower_from_module(RTLIL::Module *mod, XPropMode xprop = XPropMode::Off);

	// Wave Y21 (SHD-04): Parallel sharded lowering via WorkStealingPool with identical merkle_digest
	bool lower_parallel_sharded(RTLIL::Module *mod, XPropMode xprop = XPropMode::Off,
	                            int threads = 4, double *out_parallel_lower_ms = nullptr);

	// Static dataflow prover marking post-reset X/Z-free 2-state islands
	void prove_two_state_islands();

	// Compute module/structure deduplication stats + Merkle shard digest
	void finalize_merkle_and_templates();

	// Branchless dual-rail 4-state combinational op evaluator (single step)
	void eval_op_dual_rail(const VcsOp &op, std::vector<uint64_t> &val, std::vector<uint64_t> &xz) const;

	// Wide (>64b) multi-word AVX-512 / scalar evaluator
	void eval_op_wide(const VcsOp &op, VcsState &st) const;

	// Evaluate one full combinational cycle (handles benign SCC convergence, async mem reads, latches)
	void eval_comb(VcsState &st) const;

	// Clock edge sequential update (rising/falling + async reset + xprop clock corruption + sync mem ports)
	void step_clock_edge(VcsState &st, bool clk_rising = true, uint32_t clk_sig = UINT32_MAX, bool reuse_prev = false) const;

	// Wave Y21 (MEM-05): IEEE 1800 stratified Active/NBA/Observed/Postponed multi-clock scheduler
	void step_multi_clock_sim(VcsState &st, std::vector<VcsClockSpec> &clocks, uint64_t duration_ps) const;

	// Format 4-state signal as hex/binary string matching Verilog semantics
	static std::string format_4state(uint64_t v, uint64_t x, uint16_t width);
	static std::string format_4state_wide(const VcsSimIR &ir, const VcsState &st, uint32_t sig_id);
};

// Branchless dual-rail 4-state primitives (0=(0,0), 1=(1,0), X=(0,1), Z=(1,1))
inline uint64_t vcs_mask_w(uint8_t width) {
	return (width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL);
}
inline void vcs_and_4s(uint64_t va, uint64_t xa, uint64_t vb, uint64_t xb, uint64_t &vo, uint64_t &xo) {
	uint64_t a0 = (~va) & (~xa);
	uint64_t b0 = (~vb) & (~xb);
	vo = (va & (~xa)) & (vb & (~xb));
	xo = (xa | xb) & (~(a0 | b0));
}
inline void vcs_or_4s(uint64_t va, uint64_t xa, uint64_t vb, uint64_t xb, uint64_t &vo, uint64_t &xo) {
	uint64_t a1 = va & (~xa);
	uint64_t b1 = vb & (~xb);
	vo = a1 | b1;
	xo = (xa | xb) & (~(a1 | b1));
}
inline void vcs_xor_4s(uint64_t va, uint64_t xa, uint64_t vb, uint64_t xb, uint64_t &vo, uint64_t &xo) {
	xo = xa | xb;
	vo = (va ^ vb) & (~xo);
}
inline void vcs_not_4s(uint64_t va, uint64_t xa, uint64_t &vo, uint64_t &xo) {
	xo = xa;
	vo = (~va) & (~xa);
}
inline void vcs_tri_resolve(uint64_t va, uint64_t xa, uint64_t vb, uint64_t xb, uint64_t &vo, uint64_t &xo) {
	uint64_t az = va & xa;
	uint64_t bz = vb & xb;
	uint64_t ax = xa & (~va);
	uint64_t bx = xb & (~vb);
	uint64_t a_drv = ~az;
	uint64_t b_drv = ~bz;
	uint64_t both_drv = a_drv & b_drv;
	uint64_t conflict = both_drv & (va ^ vb);
	uint64_t x_out = (ax | bx | conflict) | (az & bz);
	uint64_t v_out = ((a_drv & va) | (b_drv & vb)) & (~x_out);
	uint64_t both_z = az & bz;
	vo = v_out | both_z;
	xo = x_out;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_VCS_IR_H
