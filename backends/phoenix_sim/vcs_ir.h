/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y6 (M14 / VIR-01..06)
 *
 *  Phoenix::VcsSimIR — Cache-aligned SoA simulation IR supporting:
 *    - Exact dual-rail 4-state (val, xz) semantics: 0=(0,0), 1=(1,0), X=(0,1), Z=(1,1)
 *    - VCS-compatible +xprop=off|tmerge|xmerge conditional & clock-edge X-propagation
 *    - Static 2-state island prover stripping the xz rail on proven X-free sub-cones
 *    - Feedback-arc-set SCC ordering for deterministic combinational convergence
 *    - Both RTL word-level cells ($add/$mul/$mux/...) and mapped gate-level netlists
 */

#ifndef PHOENIX_VCS_IR_H
#define PHOENIX_VCS_IR_H

#include "kernel/yosys.h"

#include <cstdint>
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
};

struct VcsSigDesc {
	std::string name;
	uint32_t id = 0;
	uint16_t width = 1;       // clamped to 64b word slot per lane (wider buses split or wide_idx)
	uint8_t is_pi = 0;
	uint8_t is_po = 0;
	uint8_t is_ff_q = 0;
	uint8_t is_clk = 0;
	uint8_t is_rst = 0;
	uint8_t is_two_state = 0; // proved X/Z-free by static island prover!
	uint32_t mod_template_id = 0;
	uint64_t init_val = 0;
	uint64_t init_xz  = 0;
};

struct VcsOp {
	VcsOpKind kind = VcsOpKind::NOP;
	uint32_t dst = 0;
	uint32_t in[3] = {0, 0, 0};
	uint8_t num_in = 0;
	uint8_t width = 1;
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
	std::vector<uint64_t> group_dirty; // ESSENT hierarchical 64-bit activity masks
	uint64_t cycle = 0;

	void init_from_ir(const struct VcsSimIR &ir, bool start_x_uninit = false);
};

struct VcsSimIR {
	std::string top_name;
	XPropMode xprop_mode = XPropMode::Off;
	std::vector<VcsSigDesc> sigs;
	std::unordered_map<std::string, uint32_t> sig_map;
	std::vector<VcsOp> ops;           // topologically ordered combinational ops
	std::vector<VcsFf> ffs;
	std::vector<uint32_t> pi_sigs;
	std::vector<uint32_t> po_sigs;
	std::vector<uint32_t> clk_sigs;
	std::vector<VcsModTemplate> templates;
	std::vector<VcsAssertion> asserts;

	// Statistics
	uint32_t two_state_ops = 0;
	uint32_t four_state_ops = 0;
	uint32_t num_groups = 1;
	uint32_t feedback_arcs_broken = 0;
	uint64_t merkle_digest = 0;

	uint32_t add_sig(const std::string &name, uint16_t width = 1);
	uint32_t find_sig(const std::string &name) const;

	// Lower RTLIL::Module (after proc/flatten/opt or gate-level) into VcsSimIR
	bool lower_from_module(RTLIL::Module *mod, XPropMode xprop = XPropMode::Off);

	// Static dataflow prover marking post-reset X/Z-free 2-state islands
	void prove_two_state_islands();

	// Compute module/structure deduplication stats + Merkle shard digest
	void finalize_merkle_and_templates();

	// Branchless dual-rail 4-state combinational op evaluator (single step)
	void eval_op_dual_rail(const VcsOp &op, std::vector<uint64_t> &val, std::vector<uint64_t> &xz) const;

	// Evaluate one full combinational cycle (handles benign SCC convergence)
	void eval_comb(VcsState &st) const;

	// Clock edge sequential update (rising/falling + async reset + xprop clock corruption)
	void step_clock_edge(VcsState &st, bool clk_rising = true, uint32_t clk_sig = UINT32_MAX) const;

	// Format 4-state signal as hex/binary string matching Verilog semantics
	static std::string format_4state(uint64_t v, uint64_t x, uint16_t width);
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
	// Z = (1,1); driven = ~xa | ~va -> actually is_z = (va & xa)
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
	// Both Z -> Z = (1,1)
	uint64_t both_z = az & bz;
	vo = v_out | both_z;
	xo = x_out;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_VCS_IR_H
