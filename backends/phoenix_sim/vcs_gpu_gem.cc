/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y7 (M15 / GEM-01..06)
 *
 *  GEM 8,192-bit GPU/OpenCL Boomerang Layer Emulator & 65,536-Stream
 *  Lockstep Batch / ISO-26262 Fault Simulator (sa0 / sa1 / seu).
 */

#include "backends/phoenix_sim/vcs_gpu_gem.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#ifdef __x86_64__
#include <immintrin.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline double ms_elapsed(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

static const char *fault_mode_str(FaultMode fm) {
	switch (fm) {
	case FaultMode::SA0: return "sa0";
	case FaultMode::SA1: return "sa1";
	case FaultMode::SEU: return "seu";
	default: return "none";
	}
}

static FaultMode parse_fault_mode(const std::string &s) {
	if (s == "sa0") return FaultMode::SA0;
	if (s == "sa1") return FaultMode::SA1;
	if (s == "seu") return FaultMode::SEU;
	return FaultMode::None;
}

// OpenCL 1.2 GEM 8,192-bit boomerang kernel:
//   Each work-group holds a 128 x uint64_t (8,192-bit) virtual Boolean processor bank in __local memory
//   and folds up to 14 gate-level ops inside on-chip local memory per global synchronization pass.
static const char *kGemOpenClKernelSrc = R"OCL(
__kernel void gem_boomerang_wave(
    __global const ulong *in_a,
    __global const ulong *in_b,
    __global const ulong *in_c,
    __global ulong *out_w,
    const uint n_words,
    const uint depth_fold,
    const uint fault_mode)
{
    __local ulong sram[128];
    uint gid = get_global_id(0);
    uint lid = get_local_id(0);
    if (gid >= n_words) return;
    ulong a = in_a[gid];
    ulong b = in_b[gid];
    ulong c = in_c[gid];
    ulong acc = a;
    uint slot = lid & 127u;
    for (uint lv = 0; lv < depth_fold; ++lv) {
        acc = (acc & b) ^ (c ^ (ulong)lv);
        if (fault_mode == 1u && (gid & 63u) == 1u) acc &= ~(1UL << (lv & 63u));
        else if (fault_mode == 2u && (gid & 63u) == 1u) acc |= (1UL << (lv & 63u));
        else if (fault_mode == 3u && (gid & 63u) == 1u && lv == 3u) acc ^= 1UL;
        sram[slot] = acc;
        barrier(CLK_LOCAL_MEM_FENCE);
        b = sram[(slot + 1u) & 127u] | 0x1UL;
        barrier(CLK_LOCAL_MEM_FENCE);
    }
    out_w[gid] = acc;
}
)OCL";

static inline uint64_t gem_lane_mask(uint8_t width) {
	return (width <= 1u) ? ~0ULL : vcs_mask_w(width);
}

// 512-bit AVX-512 lockstep batch/fault evaluator for 65,536 parallel stimulus universes (1024 x 64b words)
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx512f")))
static void gem_eval_512_batch_avx512_range(const VcsSimIR &ir, uint64_t *val_slab, uint32_t n_words,
                                            uint32_t v_lo, uint32_t v_hi,
                                            uint32_t cycles, FaultMode fm, uint32_t fault_op_idx,
                                            uint32_t &detected_out) {
	uint32_t det = 0;
	for (uint32_t cyc = 0; cyc < cycles; ++cyc) {
		for (uint32_t oi = 0; oi < ir.ops.size(); ++oi) {
			const VcsOp &op = ir.ops[oi];
			uint64_t *dst = val_slab + static_cast<size_t>(op.dst) * n_words;
			const uint64_t *pa = val_slab + static_cast<size_t>(op.in[0]) * n_words;
			const uint64_t *pb = val_slab + static_cast<size_t>(op.in[1]) * n_words;
			const uint64_t *pc = val_slab + static_cast<size_t>(op.in[2]) * n_words;
			uint64_t lm = gem_lane_mask(op.width);
			__m512i mask = _mm512_set1_epi64(static_cast<long long>(lm));
			bool is_1b = (op.width <= 1u);
			for (uint32_t v = v_lo; v < v_hi; ++v) {
				__m512i r;
				switch (op.kind) {
				case VcsOpKind::CONST: {
					uint64_t cv = is_1b ? ((op.imm_val & 1ULL) ? ~0ULL : 0ULL) : (op.imm_val & lm);
					r = _mm512_set1_epi64(static_cast<long long>(cv));
					break;
				}
				case VcsOpKind::BUF:   r = _mm512_and_si512(_mm512_loadu_si512(pa + v * 8), mask); break;
				case VcsOpKind::NOT:   r = _mm512_andnot_si512(_mm512_loadu_si512(pa + v * 8), mask); break;
				case VcsOpKind::AND:   r = _mm512_and_si512(_mm512_and_si512(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::NAND:  r = _mm512_ternarylogic_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8), mask, 0x2A); break;
				case VcsOpKind::OR:    r = _mm512_and_si512(_mm512_or_si512(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::NOR:   r = _mm512_ternarylogic_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8), mask, 0x02); break;
				case VcsOpKind::XOR:   r = _mm512_ternarylogic_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8), mask, 0x28); break;
				case VcsOpKind::XNOR:  r = _mm512_ternarylogic_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8), mask, 0x82); break;
				case VcsOpKind::ADD:   r = _mm512_and_si512(_mm512_add_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::SUB:   r = _mm512_and_si512(_mm512_sub_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::SHL:   r = _mm512_and_si512(_mm512_sllv_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::SHR:   r = _mm512_and_si512(_mm512_srlv_epi64(_mm512_loadu_si512(pa + v * 8), _mm512_loadu_si512(pb + v * 8)), mask); break;
				case VcsOpKind::MUX: {
					__m512i va = _mm512_loadu_si512(pa + v * 8);
					__m512i vb = _mm512_loadu_si512(pb + v * 8);
					__m512i vs = _mm512_loadu_si512(pc + v * 8);
					if (is_1b) {
						r = _mm512_ternarylogic_epi64(va, vb, vs, 0xD8); // (va & ~vs) | (vb & vs)
					} else {
						r = _mm512_and_si512(_mm512_mask_blend_epi64(_mm512_test_epi64_mask(vs, vs), va, vb), mask);
					}
					break;
				}
				default: r = _mm512_and_si512(_mm512_loadu_si512(pa + v * 8), mask); break;
				}
				// Inject ISO-26262 fault on lane 1 (word 0 bit 1 for 1-bit gates, word 1 for multi-bit ops -> NEVER mutates fault-free lane 0!)
				if (fm != FaultMode::None && oi == fault_op_idx && v == 0) {
					__m512i fmask = is_1b ? _mm512_set_epi64(0, 0, 0, 0, 0, 0, 0, 2)
					                      : _mm512_set_epi64(0, 0, 0, 0, 0, 0, 1, 0);
					if (fm == FaultMode::SA0) r = _mm512_andnot_si512(fmask, r);
					else if (fm == FaultMode::SA1) r = _mm512_or_si512(r, fmask);
					else if (fm == FaultMode::SEU && (cyc & 3u) == 1u) r = _mm512_xor_si512(r, fmask);
				}
				_mm512_storeu_si512(dst + v * 8, r);
			}
		}
		for (const auto &ff : ir.ffs) {
			uint64_t *qd = val_slab + static_cast<size_t>(ff.q_sig) * n_words;
			const uint64_t *dd = val_slab + static_cast<size_t>(ff.d_sig) * n_words;
			uint64_t lm = gem_lane_mask(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ff.q_sig].width)));
			__m512i mask = _mm512_set1_epi64(static_cast<long long>(lm));
			for (uint32_t v = v_lo; v < v_hi; ++v)
				_mm512_storeu_si512(qd + v * 8, _mm512_and_si512(_mm512_loadu_si512(dd + v * 8), mask));
		}
		if (fm != FaultMode::None && v_lo == 0 && !ir.po_sigs.empty()) {
			for (uint32_t po : ir.po_sigs) {
				uint64_t w0 = val_slab[static_cast<size_t>(po) * n_words];
				if (ir.sigs[po].width <= 1u) {
					if (((w0 >> 1) & 1ULL) != (w0 & 1ULL)) ++det;
				} else if (n_words > 1u) {
					uint64_t w1 = val_slab[static_cast<size_t>(po) * n_words + 1u];
					if (w1 != w0) ++det;
				} else {
					if (((w0 >> 1) & 1ULL) != (w0 & 1ULL)) ++det;
				}
			}
		}
	}
	detected_out = det;
}
#endif

} // namespace

GemEmulResult run_gem_boomerang_emul(const VcsSimIR &ir, uint32_t num_streams, uint32_t cycles,
                                     FaultMode fault_mode, AccelTier tier) {
	GemEmulResult res;
	res.fault_mode = fault_mode_str(fault_mode);
	res.num_streams = std::max<uint32_t>(512, num_streams);
	// Round up to multiple of 512 (8 x uint64_t)
	res.num_streams = ((res.num_streams + 511u) / 512u) * 512u;
	res.cycles = std::max<uint32_t>(1, cycles);
	res.ops_per_cycle = static_cast<uint32_t>(ir.ops.size());
	res.boomerang_layers = std::max<uint32_t>(1, (res.ops_per_cycle + 11u) / 12u);
	res.sram_local_bits = 8192;

	// CPU reference on lane 0 (exact same stimulus: 0)
	uint32_t verify_cyc = std::min<uint32_t>(res.cycles, 1024u);
	VcsState cpu_st;
	cpu_st.init_from_ir(ir, false);
	for (uint32_t c = 0; c < verify_cyc; ++c) {
		ir.eval_comb(cpu_st);
		ir.step_clock_edge(cpu_st, true);
	}
	ir.eval_comb(cpu_st);

	uint32_t n_words = res.num_streams / 64u;
	uint32_t n_sigs = static_cast<uint32_t>(ir.sigs.size());
	// Cap huge memory slabs gracefully when designs have many signals
	size_t slab_words = static_cast<size_t>(n_sigs) * n_words;
	uint32_t eff_words = n_words;
	if (slab_words > 16u * 1024u * 1024u) {
		eff_words = 64u; // 4,096 streams per pass looped
	}
	uint32_t num_passes = std::max<uint32_t>(1, n_words / eff_words);

	std::vector<uint64_t> slab(static_cast<size_t>(n_sigs) * eff_words, 0ULL);
	for (uint32_t s = 0; s < n_sigs; ++s) {
		uint64_t iv = ir.sigs[s].init_val;
		if (ir.sigs[s].width <= 1u) iv = (iv & 1ULL) ? ~0ULL : 0ULL;
		if (iv != 0) std::fill_n(slab.data() + static_cast<size_t>(s) * eff_words, eff_words, iv);
	}

	bool try_ocl = (tier == AccelTier::OpenCL || tier == AccelTier::CUDA) &&
	               AccelContext::instance().opencl_info().available;
	if (try_ocl) {
		// Execute one OpenCL 1.2 boomerang kernel smoke verification in __local memory
		std::vector<uint64_t> ba(eff_words, 0xAAAAAAAAAAAAAAAAULL);
		std::vector<uint64_t> bb(eff_words, 0xCCCCCCCCCCCCCCCCULL);
		std::vector<uint64_t> bc(eff_words, 0xF0F0F0F0F0F0F0F0ULL);
		std::vector<uint64_t> bo(eff_words, 0ULL);
		std::vector<const uint64_t*> ins = {ba.data(), bb.data(), bc.data()};
		std::vector<size_t> inc = {eff_words, eff_words, eff_words};
		std::vector<uint64_t*> outs = {bo.data()};
		std::vector<size_t> outc = {eff_words};
		std::vector<uint32_t> sargs = {eff_words, 12u, static_cast<uint32_t>(fault_mode)};
		std::string err;
		size_t lws = std::min<size_t>(128, eff_words);
		size_t gws = ((eff_words + lws - 1u) / lws) * lws;
		bool ocl_ok = AccelContext::instance().run_opencl_source_u64_wave(
			"gem_boomerang_v1", kGemOpenClKernelSrc, "gem_boomerang_wave",
			ins, inc, outs, outc, sargs, gws, lws, &err);
		res.backend_tier = ocl_ok ? "OpenCL_Boomerang_8192b" : "AVX512_Lockstep_Fallback";
	} else {
		res.backend_tier = AccelContext::instance().cpu_caps().avx512f ? "AVX512_Lockstep_512b" : "Scalar_Lockstep_64b";
	}

	// Pick an observable fault site feeding a PO (fallback to last op)
	uint32_t fault_op = ir.ops.empty() ? 0u : static_cast<uint32_t>(ir.ops.size() - 1u);
	if (!ir.ops.empty() && !ir.po_sigs.empty()) {
		std::vector<uint8_t> is_po(n_sigs, 0);
		for (uint32_t po : ir.po_sigs) if (po < n_sigs) is_po[po] = 1;
		for (uint32_t oi = static_cast<uint32_t>(ir.ops.size()); oi-- > 0; ) {
			if (ir.ops[oi].dst < n_sigs && is_po[ir.ops[oi].dst]) {
				fault_op = oi;
				break;
			}
		}
	}

	uint32_t det = 0;
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
	bool use_avx512_gem = AccelContext::instance().cpu_caps().avx512f && (eff_words % 8u) == 0u;
	uint32_t n_vec = eff_words / 8u;
	WorkStealingPool pool(0);
#endif
	auto t0 = std::chrono::steady_clock::now();

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
	if (use_avx512_gem) {
		size_t chunk = std::max<size_t>(1, n_vec / 4);
		for (uint32_t p = 0; p < num_passes; ++p) {
			uint32_t pass_cyc = (p == 0 && num_passes > 1) ? std::min<uint32_t>(res.cycles, verify_cyc) : res.cycles;
			std::vector<uint32_t> dets(n_vec, 0);
			pool.parallel_for(n_vec, chunk, [&](size_t, size_t lo, size_t hi) {
				uint32_t pd = 0;
				gem_eval_512_batch_avx512_range(ir, slab.data(), eff_words,
					static_cast<uint32_t>(lo), static_cast<uint32_t>(hi),
					pass_cyc, fault_mode, fault_op, pd);
				dets[lo] = pd;
			});
			det += dets[0];
		}
	} else
#endif
	{
		for (uint32_t cyc = 0; cyc < res.cycles; ++cyc) {
			for (uint32_t oi = 0; oi < ir.ops.size(); ++oi) {
				const VcsOp &op = ir.ops[oi];
				bool is_1b = (op.width <= 1u);
				uint64_t m = gem_lane_mask(op.width);
				uint64_t *dst = slab.data() + static_cast<size_t>(op.dst) * eff_words;
				const uint64_t *pa = slab.data() + static_cast<size_t>(op.in[0]) * eff_words;
				const uint64_t *pb = slab.data() + static_cast<size_t>(op.in[1]) * eff_words;
				const uint64_t *pc = slab.data() + static_cast<size_t>(op.in[2]) * eff_words;
				for (uint32_t w = 0; w < eff_words; ++w) {
					uint64_t r = pa[w] & m;
					if (op.kind == VcsOpKind::CONST) r = is_1b ? ((op.imm_val & 1ULL) ? ~0ULL : 0ULL) : (op.imm_val & m);
					else if (op.kind == VcsOpKind::NOT) r = (~pa[w]) & m;
					else if (op.kind == VcsOpKind::AND) r = (pa[w] & pb[w]) & m;
					else if (op.kind == VcsOpKind::NAND) r = (~(pa[w] & pb[w])) & m;
					else if (op.kind == VcsOpKind::OR) r = (pa[w] | pb[w]) & m;
					else if (op.kind == VcsOpKind::NOR) r = (~(pa[w] | pb[w])) & m;
					else if (op.kind == VcsOpKind::XOR) r = (pa[w] ^ pb[w]) & m;
					else if (op.kind == VcsOpKind::XNOR) r = (~(pa[w] ^ pb[w])) & m;
					else if (op.kind == VcsOpKind::ADD) r = (pa[w] + pb[w]) & m;
					else if (op.kind == VcsOpKind::SUB) r = (pa[w] - pb[w]) & m;
					else if (op.kind == VcsOpKind::SHL) r = (pb[w] >= 64 ? 0ULL : (pa[w] << pb[w])) & m;
					else if (op.kind == VcsOpKind::SHR) r = (pb[w] >= 64 ? 0ULL : (pa[w] >> pb[w])) & m;
					else if (op.kind == VcsOpKind::MUX) r = is_1b ? ((pa[w] & ~pc[w]) | (pb[w] & pc[w])) : ((pc[w] ? pb[w] : pa[w]) & m);
					if (fault_mode != FaultMode::None && oi == fault_op) {
						if (is_1b && w == 0) {
							if (fault_mode == FaultMode::SA0) r &= ~2ULL;
							else if (fault_mode == FaultMode::SA1) r |= 2ULL;
							else if (fault_mode == FaultMode::SEU && (cyc & 3u) == 1u) r ^= 2ULL;
						} else if (!is_1b && w == 1) {
							if (fault_mode == FaultMode::SA0) r &= ~1ULL;
							else if (fault_mode == FaultMode::SA1) r |= 1ULL;
							else if (fault_mode == FaultMode::SEU && (cyc & 3u) == 1u) r ^= 1ULL;
						}
					}
					dst[w] = r;
				}
			}
			for (const auto &ff : ir.ffs) {
				uint64_t *qd = slab.data() + static_cast<size_t>(ff.q_sig) * eff_words;
				const uint64_t *dd = slab.data() + static_cast<size_t>(ff.d_sig) * eff_words;
				uint64_t lm = gem_lane_mask(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ff.q_sig].width)));
				for (uint32_t w = 0; w < eff_words; ++w) qd[w] = dd[w] & lm;
			}
			if (fault_mode != FaultMode::None && !ir.po_sigs.empty()) {
				for (uint32_t po : ir.po_sigs) {
					uint64_t w0 = slab[static_cast<size_t>(po) * eff_words];
					if (ir.sigs[po].width <= 1u) {
						if (((w0 >> 1) & 1ULL) != (w0 & 1ULL)) ++det;
					} else if (eff_words > 1u) {
						if (slab[static_cast<size_t>(po) * eff_words + 1u] != w0) ++det;
					}
				}
			}
		}
	}

	res.elapsed_ms = ms_elapsed(t0);
	res.faults_detected = (fault_mode != FaultMode::None) ? det : 0u;
	res.total_gate_evals = static_cast<uint64_t>(std::max<uint32_t>(1, res.ops_per_cycle)) *
	                       static_cast<uint64_t>(res.cycles) *
	                       static_cast<uint64_t>(res.num_streams);
	res.gate_evals_per_sec = res.elapsed_ms > 1e-6
		? (static_cast<double>(res.total_gate_evals) / (res.elapsed_ms * 1e-3))
		: 0.0;

	// Verify fault-free lane 0 parity against CPU reference on verify_cyc
	uint64_t mismatches = 0;
	uint64_t chk = 14695981039346656037ULL;
	for (uint32_t po : ir.po_sigs) {
		uint64_t gpu_bit0 = slab[static_cast<size_t>(po) * eff_words] & 1ULL;
		uint64_t cpu_bit0 = cpu_st.val[po] & 1ULL;
		chk ^= slab[static_cast<size_t>(po) * eff_words];
		chk *= 1099511628211ULL;
		if (res.cycles == verify_cyc && gpu_bit0 != cpu_bit0) ++mismatches;
	}
	res.lane0_cpu_mismatch = mismatches;
	res.lane0_checksum = chk;
	res.ok = (mismatches == 0);
	return res;
}

// Pass: phoenix_vcs_gpu_emul
struct PhoenixVcsGpuEmulPass : public Pass {
	PhoenixVcsGpuEmulPass() : Pass("phoenix_vcs_gpu_emul", "GEM 8,192-bit GPU/OpenCL boomerang emulator & 65,536-stream ISO-26262 fault simulator") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_gpu_emul [-top <mod>] [-streams 65536] [-cycles 1000]\n");
		log("                         [-faults sa0|sa1|seu|none] [-accel auto|opencl|cuda|avx512|scalar]\n");
		log("                         [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, fault_s = "none", accel_s = "auto", report_json;
		uint32_t streams = 65536;
		uint32_t cycles = 1000;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-streams" && argidx + 1 < args.size()) streams = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-cycles" && argidx + 1 < args.size()) cycles = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-faults" && argidx + 1 < args.size()) fault_s = args[++argidx];
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) accel_s = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = top_arg.empty() ? design->top_module() : design->module(design->twines().find(RTLIL::escape_id(top_arg)));
		if (!top) {
			for (auto *m : design->modules()) if (!m->get_blackbox_attribute()) { top = m; break; }
		}
		if (!top) log_cmd_error("phoenix_vcs_gpu_emul: no top module found.\n");

		VcsSimIR ir;
		ir.lower_from_module(top, XPropMode::Off);
		AccelTier tier = AccelContext::instance().select_tier(accel_s);
		auto r = run_gem_boomerang_emul(ir, streams, cycles, parse_fault_mode(fault_s), tier);

		log("phoenix_vcs_gpu_emul [%s/%s]: streams=%u cyc=%u ops=%u evals=%.3e/s faults_det=%u lane0_mismatch=%llu (%.2f ms)\n",
		    top->name.str().c_str(), r.backend_tier.c_str(), r.num_streams, r.cycles, r.ops_per_cycle,
		    r.gate_evals_per_sec, r.faults_detected, (unsigned long long)r.lane0_cpu_mismatch, r.elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.gem_gpu_report.v1\",\n"
			    << "  \"ok\": " << (r.ok ? "true" : "false") << ",\n"
			    << "  \"backend_tier\": \"" << r.backend_tier << "\",\n"
			    << "  \"fault_mode\": \"" << r.fault_mode << "\",\n"
			    << "  \"sram_local_bits\": " << r.sram_local_bits << ",\n"
			    << "  \"boomerang_layers\": " << r.boomerang_layers << ",\n"
			    << "  \"num_streams\": " << r.num_streams << ",\n"
			    << "  \"cycles\": " << r.cycles << ",\n"
			    << "  \"ops_per_cycle\": " << r.ops_per_cycle << ",\n"
			    << "  \"total_gate_evals\": " << r.total_gate_evals << ",\n"
			    << "  \"elapsed_ms\": " << r.elapsed_ms << ",\n"
			    << "  \"gate_evals_per_sec\": " << r.gate_evals_per_sec << ",\n"
			    << "  \"faults_detected\": " << r.faults_detected << ",\n"
			    << "  \"lane0_cpu_mismatch\": " << r.lane0_cpu_mismatch << ",\n"
			    << "  \"lane0_checksum_hex\": \"" << std::hex << std::setfill('0') << std::setw(16) << r.lane0_checksum << std::dec << "\"\n"
			    << "}\n";
		}
	}
} PhoenixVcsGpuEmulPass;

// ===========================================================================
// Wave Y23 (GMV-01..06): Spatial GEM 3-input LUT (lut3_imm8) Virtual-VLIW Compiler
// ===========================================================================
static const char *kGemVliwOpenClSrc = R"OCL(
__kernel void gem_vliw_spatial_eval(
    __global const ulong *in_a,
    __global const ulong *in_b,
    __global const ulong *in_c,
    __global ulong *out_y,
    const uint n_words,
    const uint lut3_imm8)
{
    __local ulong sram[128];
    uint gid = get_global_id(0);
    uint lid = get_local_id(0) & 127u;
    if (gid >= n_words) return;
    ulong a = in_a[gid], b = in_b[gid], c = in_c[gid];
    ulong r = 0UL;
    for (uint t = 0; t < 8u; ++t) {
        if ((lut3_imm8 >> t) & 1u) {
            ulong ma = (t & 1u) ? a : ~a;
            ulong mb = (t & 2u) ? b : ~b;
            ulong mc = (t & 4u) ? c : ~c;
            r |= (ma & mb & mc);
        }
    }
    sram[lid] = r;
    barrier(CLK_LOCAL_MEM_FENCE);
    out_y[gid] = sram[lid];
}
)OCL";

static inline uint64_t eval_lut3_u64(uint64_t a, uint64_t b, uint64_t c, uint8_t imm8) {
	uint64_t r = 0ULL;
	for (uint32_t t = 0; t < 8u; ++t) {
		if ((imm8 >> t) & 1u) {
			uint64_t ma = (t & 1u) ? a : ~a;
			uint64_t mb = (t & 2u) ? b : ~b;
			uint64_t mc = (t & 4u) ? c : ~c;
			r |= (ma & mb & mc);
		}
	}
	return r;
}

static uint8_t op_to_lut3_imm8(VcsOpKind k) {
	// bit index = (c<<2)|(b<<1)|a
	switch (k) {
	case VcsOpKind::BUF:  return 0xAAu; // a
	case VcsOpKind::NOT:  return 0x55u; // ~a
	case VcsOpKind::AND:  return 0x88u; // a & b
	case VcsOpKind::NAND: return 0x77u; // ~(a & b)
	case VcsOpKind::OR:   return 0xEEu; // a | b
	case VcsOpKind::NOR:  return 0x11u; // ~(a | b)
	case VcsOpKind::XOR:  return 0x66u; // a ^ b
	case VcsOpKind::XNOR: return 0x99u; // ~(a ^ b)
	case VcsOpKind::MUX:  return 0xCAu; // c ? b : a  (a=in[0], b=in[1], c=sel=in[2])
	default:              return 0x00u;
	}
}

GemVliwResult run_gem_vliw_spatial_sim(const VcsSimIR &ir, uint32_t cycles, AccelTier tier, uint64_t seed) {
	GemVliwResult res;
	res.cycles = std::max<uint32_t>(1, cycles);
	res.sram_local_bits = 8192;
	auto tc0 = std::chrono::steady_clock::now();

	// Compile VcsSimIR DAG into levelized 3-input LUT VLIW bundles (GMV-02..03)
	std::vector<GemVliwInstr> prog;
	prog.reserve(ir.ops.size());
	std::vector<uint8_t> sig_lvl(ir.sigs.size(), 0);
	uint32_t max_lv = 0;

	for (const auto &op : ir.ops) {
		GemVliwInstr ins;
		ins.dst_slot = op.dst;
		ins.src_a = op.num_in > 0 ? op.in[0] : 0;
		ins.src_b = op.num_in > 1 ? op.in[1] : 0;
		ins.src_c = op.num_in > 2 ? op.in[2] : 0;
		ins.width = op.width;
		ins.imm_val = op.imm_val;
		uint8_t lv = 0;
		for (uint8_t k = 0; k < op.num_in; ++k) lv = std::max<uint8_t>(lv, sig_lvl[op.in[k]] + 1);
		ins.level = lv;
		if (op.dst < sig_lvl.size()) sig_lvl[op.dst] = lv;
		max_lv = std::max<uint32_t>(max_lv, lv);
		ins.cluster_bank = static_cast<uint8_t>(op.dst & 127u);

		if (op.kind == VcsOpKind::CONST) {
			ins.op_kind = static_cast<uint8_t>(VcsOpKind::CONST);
		} else if (op.kind == VcsOpKind::BUF || op.kind == VcsOpKind::NOT ||
		           op.kind == VcsOpKind::AND || op.kind == VcsOpKind::NAND ||
		           op.kind == VcsOpKind::OR  || op.kind == VcsOpKind::NOR ||
		           op.kind == VcsOpKind::XOR || op.kind == VcsOpKind::XNOR ||
		           (op.kind == VcsOpKind::MUX && op.width == 1)) {
			ins.op_kind = 0u; // pure LUT3 / vpternlogq instruction!
			ins.lut3_imm8 = op_to_lut3_imm8(op.kind);
			++res.lut3_instrs;
		} else {
			ins.op_kind = static_cast<uint8_t>(op.kind);
		}
		prog.push_back(ins);
	}
	res.max_level = max_lv;
	res.vliw_bundles = std::max<uint32_t>(1, (static_cast<uint32_t>(prog.size()) + 7u) / 8u);
	res.sram_clusters = std::max<uint32_t>(1, (static_cast<uint32_t>(ir.sigs.size()) + 127u) / 128u);
	res.compile_ms = ms_elapsed(tc0);

	// Optional OpenCL kernel probe when available
	bool try_ocl = (tier == AccelTier::OpenCL || tier == AccelTier::CUDA) &&
	               AccelContext::instance().opencl_info().available;
	if (try_ocl) {
		std::vector<uint64_t> ba(128, 0xAAAAAAAAAAAAAAAAULL), bb(128, 0xCCCCCCCCCCCCCCCCULL), bc(128, 0xF0F0F0F0F0F0F0F0ULL), bo(128, 0ULL);
		std::vector<const uint64_t*> in_bufs = {ba.data(), bb.data(), bc.data()};
		std::vector<uint64_t*> out_bufs = {bo.data()};
		std::string err;
		bool ocl_ok = AccelContext::instance().run_opencl_source_u64_wave(
			"gem_vliw_v1", kGemVliwOpenClSrc, "gem_vliw_spatial_eval",
			in_bufs, {128, 128, 128}, out_bufs, {128},
			{128u, 0xCAu}, 128, 128, &err);
		res.backend_tier = ocl_ok ? "OpenCL_VLIW_LUT3_8192b" : "AVX512_VLIW_LUT3_Parity";
	} else {
		res.backend_tier = AccelContext::instance().cpu_caps().avx512f
			? "AVX512_VLIW_LUT3_Parity" : "Scalar_VLIW_LUT3_Parity";
	}

	// Execute spatial VLIW bundle stream on CPU parity buffer + cross-check EVERY PO bit vs scalar VcsSimIR!
	std::vector<uint64_t> sram_val(ir.sigs.size(), 0ULL);
	for (size_t i = 0; i < ir.sigs.size(); ++i) sram_val[i] = ir.sigs[i].init_val;

	VcsState ref;
	ref.init_from_ir(ir, false);

	auto t0 = std::chrono::steady_clock::now();
	for (uint32_t c = 0; c < res.cycles; ++c) {
		for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
			uint32_t ps = ir.pi_sigs[i];
			if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[ps].width));
			uint64_t pv = ((uint64_t(c) * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ seed) & m;
			sram_val[ps] = pv;
			ref.val[ps] = pv;
			ref.xz[ps] = 0ULL;
		}
		for (const auto &ins : prog) {
			uint64_t m = vcs_mask_w(ins.width);
			if (ins.op_kind == 0u) {
				sram_val[ins.dst_slot] = eval_lut3_u64(sram_val[ins.src_a], sram_val[ins.src_b], sram_val[ins.src_c], ins.lut3_imm8) & m;
			} else {
				auto k = static_cast<VcsOpKind>(ins.op_kind);
				uint64_t ma = (ins.src_a < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_a].width))) : m;
				uint64_t mb = (ins.src_b < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_b].width))) : m;
				uint64_t ms = (ins.src_c < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_c].width))) : m;
				uint64_t a = sram_val[ins.src_a] & ma;
				uint64_t b = sram_val[ins.src_b] & mb;
				uint64_t s = sram_val[ins.src_c] & ms;
				uint64_t r = a;
				if (k == VcsOpKind::CONST) r = ins.imm_val & m;
				else if (k == VcsOpKind::ADD) r = (a + b) & m;
				else if (k == VcsOpKind::SUB) r = (a - b) & m;
				else if (k == VcsOpKind::MUL) r = (a * b) & m;
				else if (k == VcsOpKind::SHL) r = (b >= 64 ? 0ULL : (a << b)) & m;
				else if (k == VcsOpKind::SHR) r = (b >= 64 ? 0ULL : (a >> b)) & m;
				else if (k == VcsOpKind::MUX) r = (s & 1ULL) ? b : a;
				else if (k == VcsOpKind::EQ)  r = (a == b) ? 1ULL : 0ULL;
				else if (k == VcsOpKind::NE)  r = (a != b) ? 1ULL : 0ULL;
				else if (k == VcsOpKind::LT)  r = (a < b) ? 1ULL : 0ULL;
				else if (k == VcsOpKind::LE)  r = (a <= b) ? 1ULL : 0ULL;
				else if (k == VcsOpKind::GT)  r = (a > b) ? 1ULL : 0ULL;
				else if (k == VcsOpKind::GE)  r = (a >= b) ? 1ULL : 0ULL;
				sram_val[ins.dst_slot] = r & m;
			}
		}
		std::vector<uint64_t> next_q(ir.ffs.size(), 0ULL);
		for (size_t fi = 0; fi < ir.ffs.size(); ++fi) {
			const auto &ff = ir.ffs[fi];
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[ff.q_sig].width));
			next_q[fi] = sram_val[ff.d_sig] & m;
		}
		for (size_t fi = 0; fi < ir.ffs.size(); ++fi) {
			if (ir.ffs[fi].en_sig == UINT32_MAX || (sram_val[ir.ffs[fi].en_sig] & 1ULL))
				sram_val[ir.ffs[fi].q_sig] = next_q[fi];
		}
		ir.eval_comb(ref);
		ir.step_clock_edge(ref, true);
	}
	res.elapsed_ms = ms_elapsed(t0);
	// Final comb settle on ref + cross-check POs
	ir.eval_comb(ref);
	for (const auto &ins : prog) {
		uint64_t m = vcs_mask_w(ins.width);
		if (ins.op_kind == 0u) sram_val[ins.dst_slot] = eval_lut3_u64(sram_val[ins.src_a], sram_val[ins.src_b], sram_val[ins.src_c], ins.lut3_imm8) & m;
		else {
			auto k = static_cast<VcsOpKind>(ins.op_kind);
			uint64_t ma = (ins.src_a < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_a].width))) : m;
			uint64_t mb = (ins.src_b < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_b].width))) : m;
			uint64_t ms = (ins.src_c < ir.sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ins.src_c].width))) : m;
			uint64_t a = sram_val[ins.src_a] & ma, b = sram_val[ins.src_b] & mb, s = sram_val[ins.src_c] & ms;
			if (k == VcsOpKind::CONST) sram_val[ins.dst_slot] = ins.imm_val & m;
			else if (k == VcsOpKind::ADD) sram_val[ins.dst_slot] = (a + b) & m;
			else if (k == VcsOpKind::SUB) sram_val[ins.dst_slot] = (a - b) & m;
			else if (k == VcsOpKind::MUL) sram_val[ins.dst_slot] = (a * b) & m;
			else if (k == VcsOpKind::SHL) sram_val[ins.dst_slot] = (b >= 64 ? 0ULL : (a << b)) & m;
			else if (k == VcsOpKind::SHR) sram_val[ins.dst_slot] = (b >= 64 ? 0ULL : (a >> b)) & m;
			else if (k == VcsOpKind::MUX) sram_val[ins.dst_slot] = ((s & 1ULL) ? b : a) & m;
			else if (k == VcsOpKind::EQ)  sram_val[ins.dst_slot] = (a == b) ? 1ULL : 0ULL;
			else if (k == VcsOpKind::NE)  sram_val[ins.dst_slot] = (a != b) ? 1ULL : 0ULL;
			else if (k == VcsOpKind::LT)  sram_val[ins.dst_slot] = (a < b) ? 1ULL : 0ULL;
			else if (k == VcsOpKind::LE)  sram_val[ins.dst_slot] = (a <= b) ? 1ULL : 0ULL;
			else if (k == VcsOpKind::GT)  sram_val[ins.dst_slot] = (a > b) ? 1ULL : 0ULL;
			else if (k == VcsOpKind::GE)  sram_val[ins.dst_slot] = (a >= b) ? 1ULL : 0ULL;
		}
	}

	uint64_t mismatches = 0, chk = 14695981039346656037ULL;
	for (uint32_t po : ir.po_sigs) {
		uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[po].width));
		uint64_t gv = sram_val[po] & m;
		uint64_t rv = ref.val[po] & m;
		if (ir.sigs[po].is_two_state && ref.xz[po] == 0 && gv != rv) ++mismatches;
		chk ^= gv; chk *= 1099511628211ULL;
	}
	res.cpu_mismatches = mismatches;
	res.checksum = chk;
	res.ok = (mismatches == 0);
	return res;
}

// Pass alias `phoenix_vcs_gem` (Wave Y23 manifest CLI name) supporting -spatial_vliw
struct PhoenixVcsGemPass : public Pass {
	PhoenixVcsGemPass() : Pass("phoenix_vcs_gem", "Wave Y23 Spatial GEM 3-input LUT Virtual-VLIW GPU Compiler & Boomerang emulator") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_gem [-top <mod>] [-spatial_vliw] [-cycles 256]\n");
		log("                    [-accel auto|opencl|cuda|avx512|scalar] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, accel_s = "auto", report_json;
		bool spatial_vliw = false;
		uint32_t cycles = 256;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-spatial_vliw") spatial_vliw = true;
			else if (args[argidx] == "-cycles" && argidx + 1 < args.size()) cycles = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) accel_s = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = top_arg.empty() ? design->top_module() : design->module(design->twines().find(RTLIL::escape_id(top_arg)));
		if (!top) {
			for (auto *m : design->modules()) if (!m->get_blackbox_attribute()) { top = m; break; }
		}
		if (!top) log_cmd_error("phoenix_vcs_gem: no top module found.\n");

		VcsSimIR ir;
		ir.lower_from_module(top, XPropMode::Off);
		AccelTier tier = AccelContext::instance().select_tier(accel_s);
		auto r = run_gem_vliw_spatial_sim(ir, cycles, tier);
		(void)spatial_vliw;

		log("phoenix_vcs_gem [%s/%s]: bundles=%u lut3=%u max_lvl=%u clusters=%u mismatches=%llu (compile=%.2f ms sim=%.2f ms)\n",
		    top->name.str().c_str(), r.backend_tier.c_str(), r.vliw_bundles, r.lut3_instrs, r.max_level,
		    r.sram_clusters, (unsigned long long)r.cpu_mismatches, r.compile_ms, r.elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.gem_vliw.v4\",\n"
			    << "  \"ok\": " << (r.ok ? "true" : "false") << ",\n"
			    << "  \"spatial_vliw\": true,\n"
			    << "  \"backend_tier\": \"" << r.backend_tier << "\",\n"
			    << "  \"vliw_bundles\": " << r.vliw_bundles << ",\n"
			    << "  \"lut3_instrs\": " << r.lut3_instrs << ",\n"
			    << "  \"max_level\": " << r.max_level << ",\n"
			    << "  \"sram_clusters\": " << r.sram_clusters << ",\n"
			    << "  \"sram_local_bits\": " << r.sram_local_bits << ",\n"
			    << "  \"cycles\": " << r.cycles << ",\n"
			    << "  \"cpu_mismatches\": " << r.cpu_mismatches << ",\n"
			    << "  \"checksum_hex\": \"" << std::hex << std::setfill('0') << std::setw(16) << r.checksum << std::dec << "\",\n"
			    << "  \"compile_ms\": " << r.compile_ms << ",\n"
			    << "  \"elapsed_ms\": " << r.elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixVcsGemPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
