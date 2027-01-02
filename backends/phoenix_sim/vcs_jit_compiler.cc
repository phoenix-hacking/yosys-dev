/*
 *  yosys-dev -- Phoenix SOTA v2/v4 Waves Y6 & Y22 (M14, M30 / JIT-01..05, RJT-01..06)
 *
 *  Gear-1 Instant W^X x86-64 JIT:
 *    - Symmetric callee-saved prologue/epilogue (rbx, r12..r15)
 *    - 10-GPR linear-scan live-interval register allocator (reg_alloc_hits)
 *    - Native dual-rail 4-state W^X thunk Jit4sFn(val, xz, dirty) (jit_4state_ops)
 *    - Native compiled ESSENT test/jz rel32 basic-block jumps (essent_native_jumps)
 *  Gear-2 256-Shard Merkle-cached C++20 native .so compiler
 */

#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "kernel/flat_arena.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

#ifndef _WIN32
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline double ms_since(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// x86-64 GPR encoding numbers
constexpr int REG_RAX = 0;
constexpr int REG_RCX = 1;
constexpr int REG_RDX = 2;
constexpr int REG_RBX = 3;
constexpr int REG_RSI = 6;
constexpr int REG_RDI = 7;
constexpr int REG_R8  = 8;
constexpr int REG_R9  = 9;
constexpr int REG_R10 = 10;
constexpr int REG_R11 = 11;
constexpr int REG_R12 = 12;
constexpr int REG_R13 = 13;
constexpr int REG_R14 = 14;
constexpr int REG_R15 = 15;

// System V AMD64 x86-64 machine-code emitter supporting all 16 GPRs cleanly
struct X64Emitter {
	std::vector<uint8_t> buf;

	void emit8(uint8_t b) { buf.push_back(b); }
	void emit32(uint32_t v) {
		for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
	}
	void emit64(uint64_t v) {
		for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
	}
	void patch_i32(size_t pos, int32_t rel) {
		uint32_t u = static_cast<uint32_t>(rel);
		for (int i = 0; i < 4; ++i) buf[pos + i] = static_cast<uint8_t>((u >> (i * 8)) & 0xFFu);
	}

	// Symmetric callee-saved prologue/epilogue (5 pushes -> preserves 16B stack alignment!)
	void emit_prologue() {
		emit8(0x53);               // push rbx
		emit8(0x41); emit8(0x54);  // push r12
		emit8(0x41); emit8(0x55);  // push r13
		emit8(0x41); emit8(0x56);  // push r14
		emit8(0x41); emit8(0x57);  // push r15
	}
	void emit_epilogue() {
		emit8(0x41); emit8(0x5F);  // pop r15
		emit8(0x41); emit8(0x5E);  // pop r14
		emit8(0x41); emit8(0x5D);  // pop r13
		emit8(0x41); emit8(0x5C);  // pop r12
		emit8(0x5B);               // pop rbx
		emit8(0xC3);               // ret
	}

	// REX prefix: 0x48 | (R<<2) | B
	void emit_rex_w(int reg, int rm) {
		uint8_t rex = 0x48u;
		if (reg >= 8) rex |= 0x04u;
		if (rm >= 8)  rex |= 0x01u;
		emit8(rex);
	}
	void emit_modrm(uint8_t mod, int reg, int rm) {
		emit8(static_cast<uint8_t>(((mod & 3u) << 6) | ((reg & 7u) << 3) | (rm & 7u)));
	}

	// mov dst, src
	void mov_rr(int dst, int src) {
		if (dst == src) return;
		emit_rex_w(src, dst);
		emit8(0x89);
		emit_modrm(3, src, dst);
	}
	// mov dst, imm64
	void mov_ri(int dst, uint64_t imm) {
		emit_rex_w(0, dst);
		emit8(static_cast<uint8_t>(0xB8 + (dst & 7)));
		emit64(imm);
	}
	// mov reg, [base + disp32] (base must NOT be rsp/r12/rbp/r13; rdi/rsi/rdx/r15 are all safe!)
	void load_mem(int reg, int base, uint32_t disp32) {
		emit_rex_w(reg, base);
		emit8(0x8B);
		emit_modrm(2, reg, base);
		emit32(disp32);
	}
	// mov [base + disp32], reg
	void store_mem(int base, uint32_t disp32, int reg) {
		emit_rex_w(reg, base);
		emit8(0x89);
		emit_modrm(2, reg, base);
		emit32(disp32);
	}

	void not_r(int r)             { emit_rex_w(0, r); emit8(0xF7); emit_modrm(3, 2, r); }
	void and_rr(int dst, int src) { emit_rex_w(src, dst); emit8(0x21); emit_modrm(3, src, dst); }
	void or_rr(int dst, int src)  { emit_rex_w(src, dst); emit8(0x09); emit_modrm(3, src, dst); }
	void xor_rr(int dst, int src) { emit_rex_w(src, dst); emit8(0x31); emit_modrm(3, src, dst); }
	void add_rr(int dst, int src) { emit_rex_w(src, dst); emit8(0x01); emit_modrm(3, src, dst); }
	void sub_rr(int dst, int src) { emit_rex_w(src, dst); emit8(0x29); emit_modrm(3, src, dst); }
	void imul_rr(int dst, int src){ emit_rex_w(dst, src); emit8(0x0F); emit8(0xAF); emit_modrm(3, dst, src); }
	void shl_rax_cl()             { emit8(0x48); emit8(0xD3); emit8(0xE0); }
	void shr_rax_cl()             { emit8(0x48); emit8(0xD3); emit8(0xE8); }
	void test_rr(int a, int b)    { emit_rex_w(b, a); emit8(0x85); emit_modrm(3, b, a); }
	void cmovnz_rr(int dst, int src) { emit_rex_w(dst, src); emit8(0x0F); emit8(0x45); emit_modrm(3, dst, src); }

	// jz rel32 returning patch position
	size_t emit_jz_rel32() {
		emit8(0x0F); emit8(0x84);
		size_t p = buf.size();
		emit32(0);
		return p;
	}
	// jmp rel32 returning patch position
	size_t emit_jmp_rel32() {
		emit8(0xE9);
		size_t p = buf.size();
		emit32(0);
		return p;
	}

	void mask_rax(uint8_t width) {
		if (width >= 64) return;
		mov_ri(REG_RCX, vcs_mask_w(width));
		and_rr(REG_RAX, REG_RCX);
	}
	void mask_r(int r, int scratch, uint8_t width) {
		if (width >= 64) return;
		mov_ri(scratch, vcs_mask_w(width));
		and_rr(r, scratch);
	}
	void mux_rax_rcx_by_rdx() {
		test_rr(REG_RDX, REG_RDX);
		cmovnz_rr(REG_RAX, REG_RCX);
	}
};

VcsBcOpcode map_ir_op_to_2s_bc(VcsOpKind k) {
	switch (k) {
	case VcsOpKind::CONST: return VcsBcOpcode::CONST_2S;
	case VcsOpKind::BUF:   return VcsBcOpcode::COPY_2S;
	case VcsOpKind::NOT:   return VcsBcOpcode::NOT_2S;
	case VcsOpKind::AND:   return VcsBcOpcode::AND_2S;
	case VcsOpKind::NAND:  return VcsBcOpcode::NAND_2S;
	case VcsOpKind::OR:    return VcsBcOpcode::OR_2S;
	case VcsOpKind::NOR:   return VcsBcOpcode::NOR_2S;
	case VcsOpKind::XOR:   return VcsBcOpcode::XOR_2S;
	case VcsOpKind::XNOR:  return VcsBcOpcode::XNOR_2S;
	case VcsOpKind::ADD:   return VcsBcOpcode::ADD_2S;
	case VcsOpKind::SUB:   return VcsBcOpcode::SUB_2S;
	case VcsOpKind::MUL:   return VcsBcOpcode::MUL_2S;
	case VcsOpKind::SHL:   return VcsBcOpcode::SHL_2S;
	case VcsOpKind::SHR:   return VcsBcOpcode::SHR_2S;
	case VcsOpKind::MUX:   return VcsBcOpcode::MUX_2S;
	default:               return VcsBcOpcode::EVAL_4S_IDX;
	}
}

bool is_2s_wx_emit_supported(VcsBcOpcode opc) {
	switch (opc) {
	case VcsBcOpcode::CONST_2S:
	case VcsBcOpcode::COPY_2S:
	case VcsBcOpcode::NOT_2S:
	case VcsBcOpcode::AND_2S:
	case VcsBcOpcode::NAND_2S:
	case VcsBcOpcode::OR_2S:
	case VcsBcOpcode::NOR_2S:
	case VcsBcOpcode::XOR_2S:
	case VcsBcOpcode::XNOR_2S:
	case VcsBcOpcode::ADD_2S:
	case VcsBcOpcode::SUB_2S:
	case VcsBcOpcode::MUL_2S:
	case VcsBcOpcode::SHL_2S:
	case VcsBcOpcode::SHR_2S:
	case VcsBcOpcode::MUX_2S:
	case VcsBcOpcode::AND_XOR_2S:
	case VcsBcOpcode::ADD_ADD_2S:
		return true;
	default:
		return false;
	}
}

bool is_4s_wx_op_supported(VcsOpKind k) {
	switch (k) {
	case VcsOpKind::CONST:
	case VcsOpKind::BUF:
	case VcsOpKind::NOT:
	case VcsOpKind::AND:
	case VcsOpKind::NAND:
	case VcsOpKind::OR:
	case VcsOpKind::NOR:
	case VcsOpKind::XOR:
	case VcsOpKind::XNOR:
	case VcsOpKind::MUX:
		return true;
	default:
		return false;
	}
}

} // namespace

// ===========================================================================
// ARMOR Word-Level Macro-Op Coarsening
// ===========================================================================
void apply_armor_coarsening(const VcsSimIR &ir, std::vector<VcsBytecodeOp> &bc_out, VcsArmorStats &stats_out) {
	bc_out.clear();
	bc_out.reserve(ir.ops.size() + 1);
	stats_out = VcsArmorStats{};
	stats_out.ops_before = static_cast<uint32_t>(ir.ops.size());
	stats_out.unique_templates = std::max<uint32_t>(1, static_cast<uint32_t>(ir.templates.size()));
	uint32_t tot_inst = 0;
	for (const auto &t : ir.templates) tot_inst += t.instance_count;
	stats_out.total_template_instances = std::max<uint32_t>(1, tot_inst);
	stats_out.l1i_reduction_ratio = static_cast<double>(stats_out.total_template_instances) /
	                                static_cast<double>(stats_out.unique_templates);

	std::vector<uint32_t> use_cnt(ir.sigs.size(), 0);
	for (const auto &op : ir.ops) {
		for (uint8_t j = 0; j < op.num_in; ++j)
			if (op.in[j] < use_cnt.size()) ++use_cnt[op.in[j]];
	}
	for (uint32_t po : ir.po_sigs) if (po < use_cnt.size()) ++use_cnt[po];
	for (const auto &ff : ir.ffs) if (ff.d_sig < use_cnt.size()) ++use_cnt[ff.d_sig];

	size_t n = ir.ops.size();
	for (size_t i = 0; i < n; ++i) {
		const VcsOp &op = ir.ops[i];
		if (!op.is_wide && op.is_two_state && i + 1 < n) {
			const VcsOp &nx = ir.ops[i + 1];
			if (!nx.is_wide && nx.is_two_state && op.group_id == nx.group_id && op.width == nx.width &&
			    op.dst < use_cnt.size() && use_cnt[op.dst] == 1) {
				if (op.kind == VcsOpKind::AND && nx.kind == VcsOpKind::XOR &&
				    (nx.in[0] == op.dst || nx.in[1] == op.dst)) {
					VcsBytecodeOp b;
					b.opc = VcsBcOpcode::AND_XOR_2S;
					b.width = op.width; b.dst = nx.dst;
					b.a = op.in[0]; b.b = op.in[1];
					b.c = (nx.in[0] == op.dst) ? nx.in[1] : nx.in[0];
					b.group_id = op.group_id; b.orig_op_idx = static_cast<uint32_t>(i);
					bc_out.push_back(b);
					++stats_out.macro_ops_fused;
					++i;
					continue;
				}
				if (op.kind == VcsOpKind::ADD && nx.kind == VcsOpKind::ADD &&
				    (nx.in[0] == op.dst || nx.in[1] == op.dst)) {
					VcsBytecodeOp b;
					b.opc = VcsBcOpcode::ADD_ADD_2S;
					b.width = op.width; b.dst = nx.dst;
					b.a = op.in[0]; b.b = op.in[1];
					b.c = (nx.in[0] == op.dst) ? nx.in[1] : nx.in[0];
					b.group_id = op.group_id; b.orig_op_idx = static_cast<uint32_t>(i);
					bc_out.push_back(b);
					++stats_out.macro_ops_fused;
					++i;
					continue;
				}
			}
		}

		VcsBytecodeOp b;
		b.opc = (!op.is_wide && op.is_two_state) ? map_ir_op_to_2s_bc(op.kind) : VcsBcOpcode::EVAL_4S_IDX;
		b.width = op.width; b.dst = op.dst;
		b.a = op.in[0]; b.b = op.in[1]; b.c = op.in[2];
		b.imm = op.imm_val; b.group_id = op.group_id; b.orig_op_idx = static_cast<uint32_t>(i);
		bc_out.push_back(b);
	}
	stats_out.ops_after = static_cast<uint32_t>(bc_out.size());
}

// ===========================================================================
// Gear-1 Instant Compiler (10-GPR Reg-Alloc 2-State + Native Dual-Rail 4-State W^X JIT)
// ===========================================================================
VcsGear1Jit::~VcsGear1Jit() { release(); }

void VcsGear1Jit::release() {
#ifndef _WIN32
	if (code_mem_ && code_size_ > 0) ::munmap(code_mem_, code_size_);
#endif
	code_mem_ = nullptr;
	code_size_ = 0;
	wx_fn_ = nullptr;
	wx4s_fn_ = nullptr;
	wx_errno_ = 0;
	all_ops_2s_ = false;
	has_wide_ = false;
	reg_alloc_hits_ = 0;
	jit_4state_ops_ = 0;
	essent_native_jumps_ = 0;
	bc_.clear();
}

bool VcsGear1Jit::emit_x86_64_wx_thunk(const std::vector<VcsBytecodeOp> &ops, uint32_t num_sigs) {
#if defined(__x86_64__) && !defined(_WIN32)
	if (ops.empty() || ops.size() > 200000 || num_sigs > 10000000u) return false;
	for (const auto &op : ops) if (!is_2s_wx_emit_supported(op.opc)) return false;

	// 10-GPR linear-scan live-interval register allocator (RJT-01)
	// Caller-saved scratch: rax, rcx, rdx. Base ptr: rdi.
	// 10 cache GPRs: rsi, r8, r9, r10, r11, rbx, r12, r13, r14, r15.
	static constexpr std::array<int, 10> kPool = {
		REG_RSI, REG_R8, REG_R9, REG_R10, REG_R11, REG_RBX, REG_R12, REG_R13, REG_R14, REG_R15
	};
	std::unordered_map<uint32_t, int> last_use;
	for (size_t i = 0; i < ops.size(); ++i) {
		const auto &op = ops[i];
		if (op.opc != VcsBcOpcode::CONST_2S) last_use[op.a] = static_cast<int>(i);
		if (op.opc != VcsBcOpcode::CONST_2S && op.opc != VcsBcOpcode::COPY_2S && op.opc != VcsBcOpcode::NOT_2S)
			last_use[op.b] = static_cast<int>(i);
		if (op.opc == VcsBcOpcode::MUX_2S || op.opc == VcsBcOpcode::AND_XOR_2S || op.opc == VcsBcOpcode::ADD_ADD_2S)
			last_use[op.c] = static_cast<int>(i);
	}
	std::unordered_map<uint32_t, int> sig_to_reg;
	std::array<int64_t, 10> reg_sig; reg_sig.fill(-1);
	std::array<int, 10> reg_expire; reg_expire.fill(-1);

	auto find_cached = [&](uint32_t sid) -> int {
		auto it = sig_to_reg.find(sid);
		return (it != sig_to_reg.end()) ? it->second : -1;
	};
	auto alloc_reg = [&](uint32_t sid, int cur_idx) -> int {
		int existing = find_cached(sid);
		if (existing >= 0) {
			if (last_use.count(sid)) {
				for (size_t r = 0; r < kPool.size(); ++r) {
					if (kPool[r] == existing) { reg_expire[r] = last_use[sid]; break; }
				}
			}
			return existing;
		}
		auto li = last_use.find(sid);
		if (li == last_use.end() || li->second <= cur_idx) return -1;
		for (size_t r = 0; r < kPool.size(); ++r) {
			if (reg_sig[r] < 0 || reg_expire[r] < cur_idx) {
				if (reg_sig[r] >= 0) sig_to_reg.erase(static_cast<uint32_t>(reg_sig[r]));
				reg_sig[r] = static_cast<int64_t>(sid);
				reg_expire[r] = li->second;
				sig_to_reg[sid] = kPool[r];
				return kPool[r];
			}
		}
		return -1;
	};

	X64Emitter em;
	em.buf.reserve(ops.size() * 20 + 64);
	em.emit_prologue();

	auto load_into = [&](int dst_r, uint32_t sid) {
		int cr = find_cached(sid);
		if (cr >= 0) { em.mov_rr(dst_r, cr); ++reg_alloc_hits_; }
		else         { em.load_mem(dst_r, REG_RDI, sid * 8u); }
	};
	auto store_from = [&](uint32_t sid, int src_r, int cur_idx) {
		em.store_mem(REG_RDI, sid * 8u, src_r);
		int cr = alloc_reg(sid, cur_idx);
		if (cr >= 0) em.mov_rr(cr, src_r);
	};

	for (size_t i = 0; i < ops.size(); ++i) {
		const auto &op = ops[i];
		int ci = static_cast<int>(i);
		switch (op.opc) {
		case VcsBcOpcode::CONST_2S:
			em.mov_ri(REG_RAX, op.imm & vcs_mask_w(op.width));
			store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::COPY_2S:
			load_into(REG_RAX, op.a);
			em.mask_rax(op.width);
			store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::NOT_2S:
			load_into(REG_RAX, op.a);
			em.not_r(REG_RAX);
			em.mask_rax(op.width);
			store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::AND_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.and_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::NAND_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.and_rr(REG_RAX, REG_RCX); em.not_r(REG_RAX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::OR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.or_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::NOR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.or_rr(REG_RAX, REG_RCX); em.not_r(REG_RAX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::XOR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.xor_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::XNOR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.xor_rr(REG_RAX, REG_RCX); em.not_r(REG_RAX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::ADD_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.add_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::SUB_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.sub_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::MUL_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.imul_rr(REG_RAX, REG_RCX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::SHL_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.shl_rax_cl();
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::SHR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.shr_rax_cl();
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::MUX_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); load_into(REG_RDX, op.c);
			em.mux_rax_rcx_by_rdx();
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::AND_XOR_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.and_rr(REG_RAX, REG_RCX);
			load_into(REG_RDX, op.c); em.xor_rr(REG_RAX, REG_RDX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		case VcsBcOpcode::ADD_ADD_2S:
			load_into(REG_RAX, op.a); load_into(REG_RCX, op.b); em.add_rr(REG_RAX, REG_RCX);
			load_into(REG_RDX, op.c); em.add_rr(REG_RAX, REG_RDX);
			em.mask_rax(op.width); store_from(op.dst, REG_RAX, ci);
			break;
		default:
			return false;
		}
	}
	em.emit_epilogue();

	size_t page_sz = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
	size_t alloc_sz = ((em.buf.size() + page_sz - 1u) / page_sz) * page_sz;
	void *mem = ::mmap(nullptr, alloc_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) { wx_errno_ = errno; return false; }
	std::memcpy(mem, em.buf.data(), em.buf.size());
	if (::mprotect(mem, alloc_sz, PROT_READ | PROT_EXEC) != 0) {
		wx_errno_ = errno; ::munmap(mem, alloc_sz); return false;
	}
	__builtin___clear_cache(static_cast<char*>(mem), static_cast<char*>(mem) + em.buf.size());
	code_mem_ = mem; code_size_ = alloc_sz;
	wx_fn_ = reinterpret_cast<JitFn>(mem);
	return true;
#else
	(void)ops; (void)num_sigs;
	return false;
#endif
}

// RJT-02 & RJT-03: Native dual-rail 4-state W^X x86-64 JIT + ESSENT test/jz basic-block jumps!
// Signature: void fn(uint64_t *val [rdi], uint64_t *xz [rsi], uint64_t *dirty [rdx -> r15])
bool VcsGear1Jit::emit_x86_64_wx4s_thunk(const VcsSimIR &ir, const std::vector<uint32_t> &op_indices) {
#if defined(__x86_64__) && !defined(_WIN32)
	if (op_indices.empty() || op_indices.size() > 100000) return false;
	for (uint32_t oi : op_indices) {
		if (ir.ops[oi].is_wide || !is_4s_wx_op_supported(ir.ops[oi].kind)) return false;
	}

	X64Emitter em;
	em.buf.reserve(op_indices.size() * 64 + 64);
	em.emit_prologue();
	em.mov_rr(REG_R15, REG_RDX); // r15 = dirty (may be nullptr)

	// Emit grouped ESSENT basic-block test/jz guards for contiguous group_id spans!
	size_t idx = 0;
	while (idx < op_indices.size()) {
		uint32_t gid = ir.ops[op_indices[idx]].group_id;
		size_t gend = idx + 1;
		while (gend < op_indices.size() && ir.ops[op_indices[gend]].group_id == gid) ++gend;

		// If r15 (dirty) != nullptr && ((dirty[gid>>6] & (1ULL<<(gid&63))) == 0) jump past group!
		em.test_rr(REG_R15, REG_R15);
		size_t jz_no_dirty = em.emit_jz_rel32(); // skip check if dirty==null
		em.load_mem(REG_RAX, REG_R15, (gid >> 6) * 8u);
		em.mov_ri(REG_RCX, 1ULL << (gid & 63u));
		em.test_rr(REG_RAX, REG_RCX);
		size_t jz_skip_grp = em.emit_jz_rel32();
		em.patch_i32(jz_no_dirty, static_cast<int32_t>(em.buf.size() - (jz_no_dirty + 4)));
		++essent_native_jumps_;

		for (size_t k = idx; k < gend; ++k) {
			const VcsOp &op = ir.ops[op_indices[k]];
			uint64_t mask = vcs_mask_w(op.width);
			// Use rax=va, rcx=xa, rdx=vb, r8=xb, r9=vo, r10=xo, r11=tmp1, r12=tmp2, r13=tmp3
			switch (op.kind) {
			case VcsOpKind::CONST:
				em.mov_ri(REG_R9, op.imm_val & mask);
				em.mov_ri(REG_R10, op.imm_xz & mask);
				break;
			case VcsOpKind::BUF:
				em.load_mem(REG_R9, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_R10, REG_RSI, op.in[0] * 8u);
				break;
			case VcsOpKind::NOT:
				em.load_mem(REG_RAX, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_RCX, REG_RSI, op.in[0] * 8u);
				em.mov_rr(REG_R10, REG_RCX);
				em.not_r(REG_RAX); em.not_r(REG_RCX);
				em.mov_rr(REG_R9, REG_RAX); em.and_rr(REG_R9, REG_RCX);
				break;
			case VcsOpKind::AND:
			case VcsOpKind::NAND:
				em.load_mem(REG_RAX, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_RCX, REG_RSI, op.in[0] * 8u);
				em.load_mem(REG_RDX, REG_RDI, op.in[1] * 8u);
				em.load_mem(REG_R8,  REG_RSI, op.in[1] * 8u);
				// a0 = (~va) & (~xa) -> r11
				em.mov_rr(REG_R11, REG_RAX); em.not_r(REG_R11);
				em.mov_rr(REG_R12, REG_RCX); em.not_r(REG_R12);
				em.and_rr(REG_R11, REG_R12);
				// vo = (va & ~xa) & (vb & ~xb) -> r9
				em.mov_rr(REG_R9, REG_RAX); em.and_rr(REG_R9, REG_R12);
				em.mov_rr(REG_R13, REG_R8); em.not_r(REG_R13);
				em.mov_rr(REG_R14, REG_RDX); em.and_rr(REG_R14, REG_R13);
				em.and_rr(REG_R9, REG_R14);
				// b0 = (~vb) & (~xb) -> r13
				em.mov_rr(REG_R12, REG_RDX); em.not_r(REG_R12);
				em.and_rr(REG_R13, REG_R12);
				// xo = (xa | xb) & ~(a0 | b0) -> r10
				em.or_rr(REG_R11, REG_R13); em.not_r(REG_R11);
				em.mov_rr(REG_R10, REG_RCX); em.or_rr(REG_R10, REG_R8);
				em.and_rr(REG_R10, REG_R11);
				if (op.kind == VcsOpKind::NAND) {
					em.not_r(REG_R9); em.mov_rr(REG_R11, REG_R10); em.not_r(REG_R11); em.and_rr(REG_R9, REG_R11);
				}
				break;
			case VcsOpKind::OR:
			case VcsOpKind::NOR:
				em.load_mem(REG_RAX, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_RCX, REG_RSI, op.in[0] * 8u);
				em.load_mem(REG_RDX, REG_RDI, op.in[1] * 8u);
				em.load_mem(REG_R8,  REG_RSI, op.in[1] * 8u);
				// a1 = va & ~xa -> r9
				em.mov_rr(REG_R11, REG_RCX); em.not_r(REG_R11);
				em.mov_rr(REG_R9, REG_RAX); em.and_rr(REG_R9, REG_R11);
				// b1 = vb & ~xb -> r12
				em.mov_rr(REG_R11, REG_R8); em.not_r(REG_R11);
				em.mov_rr(REG_R12, REG_RDX); em.and_rr(REG_R12, REG_R11);
				em.or_rr(REG_R9, REG_R12);
				// xo = (xa | xb) & ~vo
				em.mov_rr(REG_R11, REG_R9); em.not_r(REG_R11);
				em.mov_rr(REG_R10, REG_RCX); em.or_rr(REG_R10, REG_R8);
				em.and_rr(REG_R10, REG_R11);
				if (op.kind == VcsOpKind::NOR) {
					em.not_r(REG_R9); em.mov_rr(REG_R11, REG_R10); em.not_r(REG_R11); em.and_rr(REG_R9, REG_R11);
				}
				break;
			case VcsOpKind::XOR:
			case VcsOpKind::XNOR:
				em.load_mem(REG_RAX, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_RCX, REG_RSI, op.in[0] * 8u);
				em.load_mem(REG_RDX, REG_RDI, op.in[1] * 8u);
				em.load_mem(REG_R8,  REG_RSI, op.in[1] * 8u);
				em.mov_rr(REG_R10, REG_RCX); em.or_rr(REG_R10, REG_R8);
				em.mov_rr(REG_R11, REG_R10); em.not_r(REG_R11);
				em.mov_rr(REG_R9, REG_RAX); em.xor_rr(REG_R9, REG_RDX);
				em.and_rr(REG_R9, REG_R11);
				if (op.kind == VcsOpKind::XNOR) {
					em.not_r(REG_R9); em.and_rr(REG_R9, REG_R11);
				}
				break;
			case VcsOpKind::MUX: {
				em.load_mem(REG_RAX, REG_RDI, op.in[0] * 8u);
				em.load_mem(REG_RCX, REG_RSI, op.in[0] * 8u);
				em.load_mem(REG_RDX, REG_RDI, op.in[1] * 8u);
				em.load_mem(REG_R8,  REG_RSI, op.in[1] * 8u);
				em.load_mem(REG_R11, REG_RSI, op.in[2] * 8u); // xs
				em.mov_ri(REG_R12, 1ULL);
				em.test_rr(REG_R11, REG_R12);
				size_t jz_known = em.emit_jz_rel32();
				// sel is X:
				if (ir.xprop_mode == XPropMode::XMerge) {
					em.mov_ri(REG_R9, 0ULL);
					em.mov_ri(REG_R10, mask);
				} else {
					// tmerge: diff = (va^vb)|xa|xb; xo = diff; vo = va & ~diff
					em.mov_rr(REG_R10, REG_RAX); em.xor_rr(REG_R10, REG_RDX);
					em.or_rr(REG_R10, REG_RCX); em.or_rr(REG_R10, REG_R8);
					em.mov_rr(REG_R13, REG_R10); em.not_r(REG_R13);
					em.mov_rr(REG_R9, REG_RAX); em.and_rr(REG_R9, REG_R13);
				}
				size_t jmp_done = em.emit_jmp_rel32();
				em.patch_i32(jz_known, static_cast<int32_t>(em.buf.size() - (jz_known + 4)));
				// sel is known:
				em.load_mem(REG_R11, REG_RDI, op.in[2] * 8u); // vs
				em.mov_rr(REG_R9, REG_RAX); em.mov_rr(REG_R10, REG_RCX);
				em.test_rr(REG_R11, REG_R12);
				em.cmovnz_rr(REG_R9, REG_RDX);
				em.cmovnz_rr(REG_R10, REG_R8);
				em.patch_i32(jmp_done, static_cast<int32_t>(em.buf.size() - (jmp_done + 4)));
				break;
			}
			default:
				return false;
			}
			if (op.width < 64) {
				em.mask_r(REG_R9, REG_R11, op.width);
				em.mask_r(REG_R10, REG_R11, op.width);
			}
			em.store_mem(REG_RDI, op.dst * 8u, REG_R9);
			em.store_mem(REG_RSI, op.dst * 8u, REG_R10);
			++jit_4state_ops_;
		}
		em.patch_i32(jz_skip_grp, static_cast<int32_t>(em.buf.size() - (jz_skip_grp + 4)));
		idx = gend;
	}
	em.emit_epilogue();

	size_t page_sz = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
	size_t alloc_sz = ((em.buf.size() + page_sz - 1u) / page_sz) * page_sz;
	void *mem = ::mmap(nullptr, alloc_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) { wx_errno_ = errno; return false; }
	std::memcpy(mem, em.buf.data(), em.buf.size());
	if (::mprotect(mem, alloc_sz, PROT_READ | PROT_EXEC) != 0) {
		wx_errno_ = errno; ::munmap(mem, alloc_sz); return false;
	}
	__builtin___clear_cache(static_cast<char*>(mem), static_cast<char*>(mem) + em.buf.size());
	code_mem_ = mem; code_size_ = alloc_sz;
	wx4s_fn_ = reinterpret_cast<Jit4sFn>(mem);
	return true;
#else
	(void)ir; (void)op_indices;
	return false;
#endif
}

bool VcsGear1Jit::compile(const VcsSimIR &ir, bool enable_native_wx) {
	release();
	auto t0 = std::chrono::steady_clock::now();
	apply_armor_coarsening(ir, bc_, armor_);

	has_wide_ = (ir.wide_ops > 0 || !ir.latches.empty() || !ir.mems.empty());
	all_ops_2s_ = !has_wide_;
	for (const auto &b : bc_) {
		if (b.opc == VcsBcOpcode::EVAL_4S_IDX || !is_2s_wx_emit_supported(b.opc)) {
			all_ops_2s_ = false;
			break;
		}
	}
	if (enable_native_wx && !has_wide_ && ir.feedback_arcs_broken == 0) {
		if (all_ops_2s_) {
			emit_x86_64_wx_thunk(bc_, static_cast<uint32_t>(ir.sigs.size()));
		} else {
			std::vector<uint32_t> idxs(ir.ops.size());
			for (size_t i = 0; i < ir.ops.size(); ++i) idxs[i] = static_cast<uint32_t>(i);
			emit_x86_64_wx4s_thunk(ir, idxs);
		}
	}
	compile_ms_ = ms_since(t0);
	return true;
}

bool VcsGear1Jit::compile_subset(const VcsSimIR &ir, const std::vector<uint32_t> &op_indices, bool enable_native_wx) {
	release();
	auto t0 = std::chrono::steady_clock::now();
	bc_.reserve(op_indices.size());
	bool all2 = (ir.wide_ops == 0);
	for (uint32_t oi : op_indices) {
		const VcsOp &op = ir.ops[oi];
		VcsBytecodeOp b;
		b.opc = (!op.is_wide && op.is_two_state) ? map_ir_op_to_2s_bc(op.kind) : VcsBcOpcode::EVAL_4S_IDX;
		if (b.opc == VcsBcOpcode::EVAL_4S_IDX || !is_2s_wx_emit_supported(b.opc)) all2 = false;
		b.width = op.width; b.dst = op.dst;
		b.a = op.in[0]; b.b = op.in[1]; b.c = op.in[2];
		b.imm = op.imm_val; b.group_id = op.group_id; b.orig_op_idx = oi;
		bc_.push_back(b);
	}
	all_ops_2s_ = all2;
	if (enable_native_wx && !bc_.empty()) {
		if (all_ops_2s_) emit_x86_64_wx_thunk(bc_, static_cast<uint32_t>(ir.sigs.size()));
		else             emit_x86_64_wx4s_thunk(ir, op_indices);
	}
	compile_ms_ = ms_since(t0);
	return true;
}

void VcsGear1Jit::eval_subset_2s(uint64_t *val) const {
	if (wx_fn_) { wx_fn_(val); return; }
	for (const auto &b : bc_) {
		uint64_t mask = vcs_mask_w(b.width);
		switch (b.opc) {
		case VcsBcOpcode::CONST_2S: val[b.dst] = b.imm & mask; break;
		case VcsBcOpcode::COPY_2S:  val[b.dst] = val[b.a] & mask; break;
		case VcsBcOpcode::NOT_2S:   val[b.dst] = (~val[b.a]) & mask; break;
		case VcsBcOpcode::AND_2S:   val[b.dst] = (val[b.a] & val[b.b]) & mask; break;
		case VcsBcOpcode::NAND_2S:  val[b.dst] = (~(val[b.a] & val[b.b])) & mask; break;
		case VcsBcOpcode::OR_2S:    val[b.dst] = (val[b.a] | val[b.b]) & mask; break;
		case VcsBcOpcode::NOR_2S:   val[b.dst] = (~(val[b.a] | val[b.b])) & mask; break;
		case VcsBcOpcode::XOR_2S:   val[b.dst] = (val[b.a] ^ val[b.b]) & mask; break;
		case VcsBcOpcode::XNOR_2S:  val[b.dst] = (~(val[b.a] ^ val[b.b])) & mask; break;
		case VcsBcOpcode::ADD_2S:   val[b.dst] = (val[b.a] + val[b.b]) & mask; break;
		case VcsBcOpcode::SUB_2S:   val[b.dst] = (val[b.a] - val[b.b]) & mask; break;
		case VcsBcOpcode::MUL_2S:   val[b.dst] = (val[b.a] * val[b.b]) & mask; break;
		case VcsBcOpcode::SHL_2S:   val[b.dst] = (val[b.b] < 64) ? ((val[b.a] << val[b.b]) & mask) : 0ULL; break;
		case VcsBcOpcode::SHR_2S:   val[b.dst] = (val[b.b] < 64) ? ((val[b.a] >> val[b.b]) & mask) : 0ULL; break;
		case VcsBcOpcode::MUX_2S:   val[b.dst] = (val[b.c] ? val[b.b] : val[b.a]) & mask; break;
		default: break;
		}
	}
}

void VcsGear1Jit::eval_comb(const VcsSimIR &ir, VcsState &st) const {
	if (wx_fn_ != nullptr) {
		wx_fn_(st.val.data());
		return;
	}
	if (wx4s_fn_ != nullptr) {
		wx4s_fn_(st.val.data(), st.xz.data(), st.group_dirty.empty() ? nullptr : st.group_dirty.data());
		return;
	}
	if (has_wide_) {
		ir.eval_comb(st);
		return;
	}
	uint64_t *val = st.val.data();
	uint64_t *xz  = st.xz.data();
	int iters = (ir.feedback_arcs_broken > 0) ? 4 : 1;
	for (int it = 0; it < iters; ++it) {
		for (const auto &b : bc_) {
			uint64_t mask = vcs_mask_w(b.width);
			switch (b.opc) {
			case VcsBcOpcode::CONST_2S: val[b.dst] = b.imm & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::COPY_2S:  val[b.dst] = val[b.a] & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::NOT_2S:   val[b.dst] = (~val[b.a]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::AND_2S:   val[b.dst] = (val[b.a] & val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::NAND_2S:  val[b.dst] = (~(val[b.a] & val[b.b])) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::OR_2S:    val[b.dst] = (val[b.a] | val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::NOR_2S:   val[b.dst] = (~(val[b.a] | val[b.b])) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::XOR_2S:   val[b.dst] = (val[b.a] ^ val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::XNOR_2S:  val[b.dst] = (~(val[b.a] ^ val[b.b])) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::ADD_2S:   val[b.dst] = (val[b.a] + val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::SUB_2S:   val[b.dst] = (val[b.a] - val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::MUL_2S:   val[b.dst] = (val[b.a] * val[b.b]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::SHL_2S:   val[b.dst] = (b.width <= 64 && val[b.b] < 64) ? ((val[b.a] << val[b.b]) & mask) : 0; xz[b.dst] = 0; break;
			case VcsBcOpcode::SHR_2S:   val[b.dst] = (val[b.b] < 64) ? ((val[b.a] >> val[b.b]) & mask) : 0; xz[b.dst] = 0; break;
			case VcsBcOpcode::MUX_2S:   val[b.dst] = (val[b.c] ? val[b.b] : val[b.a]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::AND_XOR_2S: val[b.dst] = ((val[b.a] & val[b.b]) ^ val[b.c]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::ADD_ADD_2S: val[b.dst] = (val[b.a] + val[b.b] + val[b.c]) & mask; xz[b.dst] = 0; break;
			case VcsBcOpcode::EVAL_4S_IDX:
				ir.eval_op_dual_rail(ir.ops[b.orig_op_idx], st.val, st.xz);
				break;
			default: break;
			}
		}
	}
}

double VcsGear1Jit::run_cycles(const VcsSimIR &ir, VcsState &st, uint64_t cycles, uint64_t toggle_mask) const {
	auto t0 = std::chrono::steady_clock::now();
	for (uint64_t cyc = 0; cyc < cycles; ++cyc) {
		if (toggle_mask != 0) {
			for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
				uint32_t ps = ir.pi_sigs[i];
				if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
				st.val[ps] = ((cyc * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ toggle_mask) & vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
				st.xz[ps] = 0;
			}
		}
		eval_comb(ir, st);
		ir.step_clock_edge(st, true);
		++st.cycle;
	}
	eval_comb(ir, st);
	return ms_since(t0);
}

// ===========================================================================
// Gear-2 Optimizing Native 256-Shard Merkle-Cached Compiler
// ===========================================================================
VcsGear2ShardCompiler::~VcsGear2ShardCompiler() { release(); }

void VcsGear2ShardCompiler::release() {
#ifndef _WIN32
	for (void *h : dl_handles_) {
		if (h) ::dlclose(h);
	}
#endif
	dl_handles_.clear();
	shard_fns_.clear();
	shards_.clear();
	cached_count_ = 0;
	rebuilt_count_ = 0;
}

static void emit_shard_cpp(const VcsSimIR &ir, uint32_t op_begin, uint32_t op_end, std::ostream &os) {
	os << "#include <cstdint>\n"
	   << "static inline uint64_t mw(unsigned w){return w>=64?~0ULL:((1ULL<<w)-1ULL);}\n"
	   << "extern \"C\" void phx_shard_eval(uint64_t *val, uint64_t *xz, uint64_t *dirty) {\n"
	   << "  (void)dirty;\n";
	for (uint32_t i = op_begin; i < op_end; ++i) {
		const VcsOp &op = ir.ops[i];
		unsigned w = op.width;
		if (op.is_two_state && !op.is_wide) {
			os << "  xz[" << op.dst << "]=0; ";
			switch (op.kind) {
			case VcsOpKind::CONST: os << "val[" << op.dst << "]=" << (op.imm_val & vcs_mask_w(op.width)) << "ULL;\n"; break;
			case VcsOpKind::BUF:   os << "val[" << op.dst << "]=val[" << op.in[0] << "]&mw(" << w << ");\n"; break;
			case VcsOpKind::NOT:   os << "val[" << op.dst << "]=(~val[" << op.in[0] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::AND:   os << "val[" << op.dst << "]=(val[" << op.in[0] << "]&val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::NAND:  os << "val[" << op.dst << "]=(~(val[" << op.in[0] << "]&val[" << op.in[1] << "]))&mw(" << w << ");\n"; break;
			case VcsOpKind::OR:    os << "val[" << op.dst << "]=(val[" << op.in[0] << "]|val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::NOR:   os << "val[" << op.dst << "]=(~(val[" << op.in[0] << "]|val[" << op.in[1] << "]))&mw(" << w << ");\n"; break;
			case VcsOpKind::XOR:   os << "val[" << op.dst << "]=(val[" << op.in[0] << "]^val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::XNOR:  os << "val[" << op.dst << "]=(~(val[" << op.in[0] << "]^val[" << op.in[1] << "]))&mw(" << w << ");\n"; break;
			case VcsOpKind::ADD:   os << "val[" << op.dst << "]=(val[" << op.in[0] << "]+val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::SUB:   os << "val[" << op.dst << "]=(val[" << op.in[0] << "]-val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::MUL:   os << "val[" << op.dst << "]=(val[" << op.in[0] << "]*val[" << op.in[1] << "])&mw(" << w << ");\n"; break;
			case VcsOpKind::SHL:   os << "val[" << op.dst << "]=(val[" << op.in[1] << "]<64?(val[" << op.in[0] << "]<<val[" << op.in[1] << "]):0ULL)&mw(" << w << ");\n"; break;
			case VcsOpKind::SHR:   os << "val[" << op.dst << "]=(val[" << op.in[1] << "]<64?(val[" << op.in[0] << "]>>val[" << op.in[1] << "]):0ULL)&mw(" << w << ");\n"; break;
			case VcsOpKind::MUX:   os << "val[" << op.dst << "]=(val[" << op.in[2] << "]?val[" << op.in[1] << "]:val[" << op.in[0] << "])&mw(" << w << ");\n"; break;
			default: os << "val[" << op.dst << "]=val[" << op.in[0] << "]&mw(" << w << ");\n"; break;
			}
		} else {
			os << "  { uint64_t va=val[" << op.in[0] << "],xa=xz[" << op.in[0]
			   << "],vb=val[" << op.in[1] << "],xb=xz[" << op.in[1] << "],m=mw(" << w << ");\n";
			if (op.kind == VcsOpKind::CONST) {
				os << "    val[" << op.dst << "]=" << (op.imm_val & vcs_mask_w(op.width)) << "ULL; xz[" << op.dst << "]=" << (op.imm_xz & vcs_mask_w(op.width)) << "ULL; }\n";
			} else if (op.kind == VcsOpKind::NOT) {
				os << "    xz[" << op.dst << "]=xa&m; val[" << op.dst << "]=(~va)&(~xa)&m; }\n";
			} else if (op.kind == VcsOpKind::AND) {
				os << "    uint64_t a0=(~va)&(~xa),b0=(~vb)&(~xb); val[" << op.dst << "]=(va&(~xa)&vb&(~xb))&m; xz[" << op.dst << "]=((xa|xb)&(~(a0|b0)))&m; }\n";
			} else if (op.kind == VcsOpKind::OR) {
				os << "    uint64_t a1=va&(~xa),b1=vb&(~xb); val[" << op.dst << "]=(a1|b1)&m; xz[" << op.dst << "]=((xa|xb)&(~(a1|b1)))&m; }\n";
			} else if (op.kind == VcsOpKind::XOR) {
				os << "    uint64_t xo=(xa|xb)&m; xz[" << op.dst << "]=xo; val[" << op.dst << "]=((va^vb)&(~xo))&m; }\n";
			} else if (op.kind == VcsOpKind::MUX) {
				os << "    uint64_t vs=val[" << op.in[2] << "],xs=xz[" << op.in[2] << "];\n"
				   << "    if(xs){uint64_t df=(va^vb)|xa|xb; val[" << op.dst << "]=va&(~df)&m; xz[" << op.dst << "]=df&m;}\n"
				   << "    else{val[" << op.dst << "]=(vs?vb:va)&m; xz[" << op.dst << "]=(vs?xb:xa)&m;} }\n";
			} else {
				os << "    val[" << op.dst << "]=va&m; xz[" << op.dst << "]=xa&m; }\n";
			}
		}
	}
	os << "}\n";
}

bool VcsGear2ShardCompiler::compile_sharded(const VcsSimIR &ir, const std::string &cache_dir,
                                            int max_shards, const std::string &cxx) {
	release();
	auto t0 = std::chrono::steady_clock::now();
	std::error_code ec;
	std::filesystem::create_directories(cache_dir, ec);

	uint32_t total_ops = static_cast<uint32_t>(ir.ops.size());
	int eff_shards = std::clamp(max_shards, 1, 256);
	uint32_t shard_sz = std::max<uint32_t>(64, (total_ops + static_cast<uint32_t>(eff_shards) - 1u) / static_cast<uint32_t>(eff_shards));
	if (total_ops == 0) { compile_ms_ = ms_since(t0); return true; }

	for (uint32_t beg = 0, sid = 0; beg < total_ops; beg += shard_sz, ++sid) {
		uint32_t end = std::min(total_ops, beg + shard_sz);
		std::ostringstream src_ss;
		emit_shard_cpp(ir, beg, end, src_ss);
		std::string src = src_ss.str();
		std::string msha = arena_sha256_hex(reinterpret_cast<const uint8_t*>(src.data()), src.size());
		std::string base = cache_dir + "/shard_" + msha.substr(0, 24);
		std::string cpp_p = base + ".cc";
		std::string so_p  = base + ".so";

		VcsShardInfo si;
		si.shard_id = sid; si.op_begin = beg; si.op_end = end;
		si.merkle_sha256 = msha; si.so_path = so_p;

		if (std::filesystem::is_regular_file(so_p, ec)) {
			si.cache_hit = true; ++cached_count_;
		} else {
			si.cache_hit = false;
			{ std::ofstream ofs(cpp_p, std::ios::binary | std::ios::trunc); if (!ofs) return false; ofs << src; }
			std::string cmd = cxx + " -O3 -std=c++20 -shared -fPIC -o \"" + so_p + "\" \"" + cpp_p + "\" 2>/dev/null";
			if (std::system(cmd.c_str()) != 0) return false;
			++rebuilt_count_;
		}
#ifndef _WIN32
		void *dl = ::dlopen(so_p.c_str(), RTLD_NOW | RTLD_LOCAL);
		if (!dl) return false;
		auto fn = reinterpret_cast<ShardEvalFn>(::dlsym(dl, "phx_shard_eval"));
		if (!fn) { ::dlclose(dl); return false; }
		dl_handles_.push_back(dl);
		shard_fns_.push_back(fn);
#endif
		shards_.push_back(std::move(si));
	}
	compile_ms_ = ms_since(t0);
	return true;
}

void VcsGear2ShardCompiler::eval_comb(const VcsSimIR &ir, VcsState &st) const {
	if (shard_fns_.empty()) { ir.eval_comb(st); return; }
	int iters = (ir.feedback_arcs_broken > 0) ? 4 : 1;
	for (int it = 0; it < iters; ++it) {
		for (ShardEvalFn fn : shard_fns_) fn(st.val.data(), st.xz.data(), st.group_dirty.data());
	}
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
