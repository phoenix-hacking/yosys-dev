/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y6 (M14 / JIT-01..05)
 *
 *  Gear-1 Instant W^X x86-64 JIT + ARMOR-coarsened bytecode VM
 *  Gear-2 256-Shard Merkle-cached C++20 native .so compiler
 */

#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "kernel/flat_arena.h"
#include "kernel/yosys.h"

#include <algorithm>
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

// Tiny System V AMD64 x86-64 machine-code emitter:
//   Contract: void fn(uint64_t *val)   -- `rdi` holds base pointer `val`.
//   Uses `rax`, `rcx`, `rdx`, `r8` as scratch (all caller-saved on SysV AMD64!).
struct X64Emitter {
	std::vector<uint8_t> buf;

	void emit8(uint8_t b) { buf.push_back(b); }
	void emit32(uint32_t v) {
		for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
	}
	void emit64(uint64_t v) {
		for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
	}

	// mov rax, [rdi + disp32]   (48 8B 87 disp32)
	void load_rax(uint32_t slot) {
		uint32_t disp = slot * 8u;
		emit8(0x48); emit8(0x8B); emit8(0x87); emit32(disp);
	}
	// mov rcx, [rdi + disp32]   (48 8B 8F disp32)
	void load_rcx(uint32_t slot) {
		uint32_t disp = slot * 8u;
		emit8(0x48); emit8(0x8B); emit8(0x8F); emit32(disp);
	}
	// mov rdx, [rdi + disp32]   (48 8B 97 disp32)
	void load_rdx(uint32_t slot) {
		uint32_t disp = slot * 8u;
		emit8(0x48); emit8(0x8B); emit8(0x97); emit32(disp);
	}
	// mov [rdi + disp32], rax   (48 89 87 disp32)
	void store_rax(uint32_t slot) {
		uint32_t disp = slot * 8u;
		emit8(0x48); emit8(0x89); emit8(0x87); emit32(disp);
	}
	// mov rax, imm64            (48 B8 imm64)
	void mov_rax_imm64(uint64_t imm) {
		emit8(0x48); emit8(0xB8); emit64(imm);
	}
	// mov rcx, imm64            (48 B9 imm64)
	void mov_rcx_imm64(uint64_t imm) {
		emit8(0x48); emit8(0xB9); emit64(imm);
	}
	// not rax                   (48 F7 D0)
	void not_rax() { emit8(0x48); emit8(0xF7); emit8(0xD0); }
	// and rax, rcx              (48 21 C8)
	void and_rax_rcx() { emit8(0x48); emit8(0x21); emit8(0xC8); }
	// or rax, rcx               (48 09 C8)
	void or_rax_rcx() { emit8(0x48); emit8(0x09); emit8(0xC8); }
	// xor rax, rcx              (48 31 C8)
	void xor_rax_rcx() { emit8(0x48); emit8(0x31); emit8(0xC8); }
	// xor rax, rdx              (48 31 D0)
	void xor_rax_rdx() { emit8(0x48); emit8(0x31); emit8(0xD0); }
	// add rax, rcx              (48 01 C8)
	void add_rax_rcx() { emit8(0x48); emit8(0x01); emit8(0xC8); }
	// add rax, rdx              (48 01 D0)
	void add_rax_rdx() { emit8(0x48); emit8(0x01); emit8(0xD0); }
	// sub rax, rcx              (48 29 C8)
	void sub_rax_rcx() { emit8(0x48); emit8(0x29); emit8(0xC8); }
	// imul rax, rcx             (48 0F AF C1)
	void imul_rax_rcx() { emit8(0x48); emit8(0x0F); emit8(0xAF); emit8(0xC1); }
	// shl rax, cl               (48 D3 E0)
	void shl_rax_cl() { emit8(0x48); emit8(0xD3); emit8(0xE0); }
	// shr rax, cl               (48 D3 E8)
	void shr_rax_cl() { emit8(0x48); emit8(0xD3); emit8(0xE8); }
	// and rax, imm64 via rcx
	void mask_rax(uint8_t width) {
		if (width >= 64) return;
		uint64_t m = vcs_mask_w(width);
		mov_rcx_imm64(m);
		and_rax_rcx();
	}
	// test rdx, rdx; cmovnz rax, rcx  (branchless mux: rax=a, rcx=b, rdx=sel)
	void mux_rax_rcx_by_rdx() {
		// test rdx, rdx  (48 85 D2)
		emit8(0x48); emit8(0x85); emit8(0xD2);
		// cmovnz rax, rcx (48 0F 45 C1)
		emit8(0x48); emit8(0x0F); emit8(0x45); emit8(0xC1);
	}
	void ret() { emit8(0xC3); }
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

} // namespace

// ===========================================================================
// ARMOR Word-Level Macro-Op Coarsening (JIT-03 & JIT-04)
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

	// Fanout count per signal so we only fuse internal single-use temporaries
	std::vector<uint32_t> use_cnt(ir.sigs.size(), 0);
	for (const auto &op : ir.ops) {
		for (uint8_t j = 0; j < op.num_in; ++j)
			if (op.in[j] < use_cnt.size()) ++use_cnt[op.in[j]];
	}
	for (uint32_t po : ir.po_sigs)
		if (po < use_cnt.size()) ++use_cnt[po];
	for (const auto &ff : ir.ffs)
		if (ff.d_sig < use_cnt.size()) ++use_cnt[ff.d_sig];

	size_t n = ir.ops.size();
	for (size_t i = 0; i < n; ++i) {
		const VcsOp &op = ir.ops[i];
		if (op.is_two_state && i + 1 < n) {
			const VcsOp &nx = ir.ops[i + 1];
			if (nx.is_two_state && op.group_id == nx.group_id && op.width == nx.width &&
			    op.dst < use_cnt.size() && use_cnt[op.dst] == 1) {
				// Fuse AND followed by XOR: dst = (a & b) ^ c
				if (op.kind == VcsOpKind::AND && nx.kind == VcsOpKind::XOR &&
				    (nx.in[0] == op.dst || nx.in[1] == op.dst)) {
					VcsBytecodeOp b;
					b.opc = VcsBcOpcode::AND_XOR_2S;
					b.width = op.width;
					b.dst = nx.dst;
					b.a = op.in[0];
					b.b = op.in[1];
					b.c = (nx.in[0] == op.dst) ? nx.in[1] : nx.in[0];
					b.group_id = op.group_id;
					b.orig_op_idx = static_cast<uint32_t>(i);
					bc_out.push_back(b);
					++stats_out.macro_ops_fused;
					++i;
					continue;
				}
				// Fuse ADD followed by ADD: dst = a + b + c
				if (op.kind == VcsOpKind::ADD && nx.kind == VcsOpKind::ADD &&
				    (nx.in[0] == op.dst || nx.in[1] == op.dst)) {
					VcsBytecodeOp b;
					b.opc = VcsBcOpcode::ADD_ADD_2S;
					b.width = op.width;
					b.dst = nx.dst;
					b.a = op.in[0];
					b.b = op.in[1];
					b.c = (nx.in[0] == op.dst) ? nx.in[1] : nx.in[0];
					b.group_id = op.group_id;
					b.orig_op_idx = static_cast<uint32_t>(i);
					bc_out.push_back(b);
					++stats_out.macro_ops_fused;
					++i;
					continue;
				}
			}
		}

		VcsBytecodeOp b;
		b.opc = op.is_two_state ? map_ir_op_to_2s_bc(op.kind) : VcsBcOpcode::EVAL_4S_IDX;
		b.width = op.width;
		b.dst = op.dst;
		b.a = op.in[0];
		b.b = op.in[1];
		b.c = op.in[2];
		b.imm = op.imm_val;
		b.group_id = op.group_id;
		b.orig_op_idx = static_cast<uint32_t>(i);
		bc_out.push_back(b);
	}
	stats_out.ops_after = static_cast<uint32_t>(bc_out.size());
}

// ===========================================================================
// Gear-1 Instant Compiler (Bytecode + W^X x86-64 Machine-Code Thunk)
// ===========================================================================
VcsGear1Jit::~VcsGear1Jit() { release(); }

void VcsGear1Jit::release() {
#ifndef _WIN32
	if (code_mem_ && code_size_ > 0) {
		::munmap(code_mem_, code_size_);
	}
#endif
	code_mem_ = nullptr;
	code_size_ = 0;
	wx_fn_ = nullptr;
	wx_errno_ = 0;
	all_ops_2s_ = false;
	bc_.clear();
	group_begin_.clear();
	group_end_.clear();
}

bool VcsGear1Jit::emit_x86_64_wx_thunk(const std::vector<VcsBytecodeOp> &ops, uint32_t num_sigs) {
#if defined(__x86_64__) && !defined(_WIN32)
	if (ops.empty() || ops.size() > 200000 || num_sigs > 10000000u) return false;
	X64Emitter em;
	em.buf.reserve(ops.size() * 24 + 32);
	for (const auto &op : ops) {
		if (!is_2s_wx_emit_supported(op.opc)) return false;
		switch (op.opc) {
		case VcsBcOpcode::CONST_2S:
			em.mov_rax_imm64(op.imm & vcs_mask_w(op.width));
			em.store_rax(op.dst);
			break;
		case VcsBcOpcode::COPY_2S:
			em.load_rax(op.a);
			em.mask_rax(op.width);
			em.store_rax(op.dst);
			break;
		case VcsBcOpcode::NOT_2S:
			em.load_rax(op.a);
			em.not_rax();
			em.mask_rax(op.width);
			em.store_rax(op.dst);
			break;
		case VcsBcOpcode::AND_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.and_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::NAND_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.and_rax_rcx(); em.not_rax();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::OR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.or_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::NOR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.or_rax_rcx(); em.not_rax();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::XOR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.xor_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::XNOR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.xor_rax_rcx(); em.not_rax();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::ADD_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.add_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::SUB_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.sub_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::MUL_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.imul_rax_rcx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::SHL_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.shl_rax_cl();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::SHR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.shr_rax_cl();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::MUX_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.load_rdx(op.c);
			em.mux_rax_rcx_by_rdx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::AND_XOR_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.and_rax_rcx();
			em.load_rdx(op.c); em.xor_rax_rdx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		case VcsBcOpcode::ADD_ADD_2S:
			em.load_rax(op.a); em.load_rcx(op.b); em.add_rax_rcx();
			em.load_rdx(op.c); em.add_rax_rdx();
			em.mask_rax(op.width); em.store_rax(op.dst);
			break;
		default:
			return false;
		}
	}
	em.ret();

	size_t page_sz = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
	size_t alloc_sz = ((em.buf.size() + page_sz - 1u) / page_sz) * page_sz;
	void *mem = ::mmap(nullptr, alloc_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) {
		wx_errno_ = errno;
		return false;
	}
	std::memcpy(mem, em.buf.data(), em.buf.size());
	if (::mprotect(mem, alloc_sz, PROT_READ | PROT_EXEC) != 0) {
		wx_errno_ = errno;
		::munmap(mem, alloc_sz);
		return false;
	}
	__builtin___clear_cache(static_cast<char*>(mem), static_cast<char*>(mem) + em.buf.size());
	code_mem_ = mem;
	code_size_ = alloc_sz;
	wx_fn_ = reinterpret_cast<JitFn>(mem);
	return true;
#else
	(void)ops;
	(void)num_sigs;
	return false;
#endif
}

bool VcsGear1Jit::compile(const VcsSimIR &ir, bool enable_native_wx) {
	release();
	auto t0 = std::chrono::steady_clock::now();
	apply_armor_coarsening(ir, bc_, armor_);

	all_ops_2s_ = true;
	for (const auto &b : bc_) {
		if (b.opc == VcsBcOpcode::EVAL_4S_IDX || !is_2s_wx_emit_supported(b.opc)) {
			all_ops_2s_ = false;
			break;
		}
	}
	if (enable_native_wx && all_ops_2s_ && ir.feedback_arcs_broken == 0) {
		emit_x86_64_wx_thunk(bc_, static_cast<uint32_t>(ir.sigs.size()));
	}
	// If W^X is disallowed by kernel (EACCES/EPERM), record errno cleanly; bytecode fallback runs seamlessly.
	compile_ms_ = ms_since(t0);
	return true;
}

void VcsGear1Jit::eval_comb(const VcsSimIR &ir, VcsState &st) const {
	if (wx_fn_ != nullptr) {
		wx_fn_(st.val.data());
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
// Gear-2 Optimizing Native 256-Shard Merkle-Cached Compiler (JIT-02)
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
		if (op.is_two_state) {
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
			default:
				os << "val[" << op.dst << "]=val[" << op.in[0] << "]&mw(" << w << ");\n";
				break;
			}
		} else {
			// Exact dual-rail 4-state fallback expressions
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
	if (total_ops == 0) {
		compile_ms_ = ms_since(t0);
		return true;
	}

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
		si.shard_id = sid;
		si.op_begin = beg;
		si.op_end = end;
		si.merkle_sha256 = msha;
		si.so_path = so_p;

		if (std::filesystem::is_regular_file(so_p, ec)) {
			si.cache_hit = true;
			++cached_count_;
		} else {
			si.cache_hit = false;
			{
				std::ofstream ofs(cpp_p, std::ios::binary | std::ios::trunc);
				if (!ofs) return false;
				ofs << src;
			}
			std::string cmd = cxx + " -O3 -std=c++20 -shared -fPIC -o \"" + so_p + "\" \"" + cpp_p + "\" 2>/dev/null";
			int rc = std::system(cmd.c_str());
			if (rc != 0) return false;
			++rebuilt_count_;
		}

#ifndef _WIN32
		void *dl = ::dlopen(so_p.c_str(), RTLD_NOW | RTLD_LOCAL);
		if (!dl) return false;
		auto fn = reinterpret_cast<ShardEvalFn>(::dlsym(dl, "phx_shard_eval"));
		if (!fn) {
			::dlclose(dl);
			return false;
		}
		dl_handles_.push_back(dl);
		shard_fns_.push_back(fn);
#endif
		shards_.push_back(std::move(si));
	}

	compile_ms_ = ms_since(t0);
	return true;
}

void VcsGear2ShardCompiler::eval_comb(const VcsSimIR &ir, VcsState &st) const {
	if (shard_fns_.empty()) {
		ir.eval_comb(st);
		return;
	}
	int iters = (ir.feedback_arcs_broken > 0) ? 4 : 1;
	for (int it = 0; it < iters; ++it) {
		for (ShardEvalFn fn : shard_fns_) {
			fn(st.val.data(), st.xz.data(), st.group_dirty.data());
		}
	}
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
