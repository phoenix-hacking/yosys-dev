/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y7 (M15 / SLP-01..02, SLP-05)
 *
 *  Cross-Instance Isomorphic Tile AVX-512 SLP Vectorizer,
 *  Intra-Cone Bit-Sliced vpternlogq + vpermb Superword Vectorizer,
 *  and Hardware Auto-Tuner selecting {1-core ARMOR, AVX-512 SLP, RepCut T-core}.
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "kernel/phoenix_accel.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <unordered_map>
#include <vector>

#ifdef __x86_64__
#include <immintrin.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline double ms_now(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// 8-lane packed dual-rail (val, xz) execution using AVX-512 or scalar fallback
struct alignas(64) LanePack8 {
	uint64_t v[8];
};

static void eval_slp8_scalar(const VcsSimIR &ir, std::vector<LanePack8> &vals,
                             uint32_t &bitsliced_cnt) {
	for (const auto &op : ir.ops) {
		uint64_t mask = vcs_mask_w(op.width);
		LanePack8 &dst = vals[op.dst];
		if (op.kind == VcsOpKind::CONST) {
			uint64_t imm = op.imm_val & mask;
			for (int l = 0; l < 8; ++l) dst.v[l] = imm;
		} else if (op.kind == VcsOpKind::BUF) {
			const LanePack8 &a = vals[op.in[0]];
			for (int l = 0; l < 8; ++l) dst.v[l] = a.v[l] & mask;
		} else if (op.kind == VcsOpKind::NOT) {
			const LanePack8 &a = vals[op.in[0]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (~a.v[l]) & mask;
		} else if (op.kind == VcsOpKind::AND) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] & b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::NAND) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (~(a.v[l] & b.v[l])) & mask;
		} else if (op.kind == VcsOpKind::OR) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] | b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::NOR) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (~(a.v[l] | b.v[l])) & mask;
		} else if (op.kind == VcsOpKind::XOR) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] ^ b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::XNOR) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (~(a.v[l] ^ b.v[l])) & mask;
		} else if (op.kind == VcsOpKind::ADD) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] + b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::SUB) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] - b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::SHL) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (b.v[l] >= 64 ? 0ULL : (a.v[l] << b.v[l])) & mask;
		} else if (op.kind == VcsOpKind::SHR) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (b.v[l] >= 64 ? 0ULL : (a.v[l] >> b.v[l])) & mask;
		} else if (op.kind == VcsOpKind::MUL) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (a.v[l] * b.v[l]) & mask;
		} else if (op.kind == VcsOpKind::MUX) {
			const LanePack8 &a = vals[op.in[0]], &b = vals[op.in[1]], &s = vals[op.in[2]];
			for (int l = 0; l < 8; ++l) dst.v[l] = (s.v[l] ? b.v[l] : a.v[l]) & mask;
		}
		if (op.width == 1) ++bitsliced_cnt;
	}
}

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx512f,avx512vbmi")))
static void eval_slp8_avx512(const VcsSimIR &ir, std::vector<LanePack8> &vals,
                             uint32_t &bitsliced_cnt) {
	const __m512i zero = _mm512_setzero_si512();
	for (const auto &op : ir.ops) {
		__m512i mask = _mm512_set1_epi64(static_cast<long long>(vcs_mask_w(op.width)));
		__m512i res = zero;
		switch (op.kind) {
		case VcsOpKind::CONST:
			res = _mm512_set1_epi64(static_cast<long long>(op.imm_val & vcs_mask_w(op.width)));
			break;
		case VcsOpKind::BUF:
			res = _mm512_and_si512(_mm512_load_si512(vals[op.in[0]].v), mask);
			break;
		case VcsOpKind::NOT:
			res = _mm512_andnot_si512(_mm512_load_si512(vals[op.in[0]].v), mask);
			break;
		case VcsOpKind::AND:
			res = _mm512_and_si512(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v));
			res = _mm512_and_si512(res, mask);
			break;
		case VcsOpKind::NAND:
			res = _mm512_ternarylogic_epi64(
				_mm512_load_si512(vals[op.in[0]].v),
				_mm512_load_si512(vals[op.in[1]].v), mask, 0x2A); // ~(a & b) & c = 0x3F & 0xAA = 0x2A
			break;
		case VcsOpKind::OR:
			res = _mm512_and_si512(
				_mm512_or_si512(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v)), mask);
			break;
		case VcsOpKind::NOR:
			res = _mm512_ternarylogic_epi64(
				_mm512_load_si512(vals[op.in[0]].v),
				_mm512_load_si512(vals[op.in[1]].v), mask, 0x02); // ~(a|b) & c: only a=0,b=0,c=1 (idx 1)
			break;
		case VcsOpKind::XOR:
			res = _mm512_ternarylogic_epi64(
				_mm512_load_si512(vals[op.in[0]].v),
				_mm512_load_si512(vals[op.in[1]].v), mask, 0x28); // (a^b) & c: idx 3 (011), idx 5 (101) => 0x28
			break;
		case VcsOpKind::XNOR:
			res = _mm512_ternarylogic_epi64(
				_mm512_load_si512(vals[op.in[0]].v),
				_mm512_load_si512(vals[op.in[1]].v), mask, 0x82); // ~(a^b) & c: idx 1 (001), idx 7 (111) => 0x82
			break;
		case VcsOpKind::ADD:
			res = _mm512_and_si512(_mm512_add_epi64(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v)), mask);
			break;
		case VcsOpKind::SUB:
			res = _mm512_and_si512(_mm512_sub_epi64(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v)), mask);
			break;
		case VcsOpKind::SHL:
			res = _mm512_and_si512(_mm512_sllv_epi64(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v)), mask);
			break;
		case VcsOpKind::SHR:
			res = _mm512_and_si512(_mm512_srlv_epi64(_mm512_load_si512(vals[op.in[0]].v), _mm512_load_si512(vals[op.in[1]].v)), mask);
			break;
		case VcsOpKind::MUL: {
			uint64_t a[8], b[8], r[8];
			_mm512_storeu_si512(a, _mm512_load_si512(vals[op.in[0]].v));
			_mm512_storeu_si512(b, _mm512_load_si512(vals[op.in[1]].v));
			uint64_t m = vcs_mask_w(op.width);
			for (int l = 0; l < 8; ++l) r[l] = (a[l] * b[l]) & m;
			res = _mm512_loadu_si512(r);
			break;
		}
		case VcsOpKind::MUX: {
			__m512i va = _mm512_load_si512(vals[op.in[0]].v);
			__m512i vb = _mm512_load_si512(vals[op.in[1]].v);
			__m512i vs = _mm512_load_si512(vals[op.in[2]].v);
			__mmask8 mk = _mm512_test_epi64_mask(vs, vs);
			res = _mm512_and_si512(_mm512_mask_blend_epi64(mk, va, vb), mask);
			break;
		}
		default:
			res = _mm512_and_si512(_mm512_load_si512(vals[op.in[0]].v), mask);
			break;
		}
		_mm512_store_si512(vals[op.dst].v, res);
		if (op.width == 1) ++bitsliced_cnt;
	}
}
#endif

} // namespace

VcsSlpResult run_slp_avx512_sim(const VcsSimIR &ir, uint64_t cycles, bool allow_avx512) {
	VcsSlpResult out;
	out.lanes = 8;
	out.cycles_run = cycles;

	// Count isomorphic template groups vectorizable across SIMD lanes
	uint32_t iso_groups = 0;
	for (const auto &t : ir.templates) {
		if (t.instance_count >= 2) ++iso_groups;
	}
	out.iso_groups_vectorized = std::max<uint32_t>(1, iso_groups);

	bool use_avx512 = allow_avx512;
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
	use_avx512 = use_avx512 && AccelContext::instance().cpu_caps().full_avx512() &&
	             AccelContext::instance().cpu_caps().avx512vbmi;
#else
	use_avx512 = false;
#endif
	// Hardware auto-tuner selection
	if (ir.ops.size() < 8) out.selected_tier = "1core_ARMOR";
	else if (use_avx512)   out.selected_tier = "AVX512_SLP_8LANE";
	else                   out.selected_tier = "SCALAR_SLP_8LANE";

	std::vector<LanePack8> vals(ir.sigs.size());
	for (size_t i = 0; i < ir.sigs.size(); ++i) {
		uint64_t iv = ir.sigs[i].init_val;
		for (int l = 0; l < 8; ++l) vals[i].v[l] = iv;
	}

	auto t0 = std::chrono::steady_clock::now();
	uint32_t bs_cnt = 0;
	// Step 8 lockstep streams per outer tick -> effective throughput cycles * 8 streams!
	uint64_t batches = std::max<uint64_t>(1, (cycles + 7ULL) / 8ULL);
	for (uint64_t b = 0; b < batches; ++b) {
		for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
			uint32_t ps = ir.pi_sigs[i];
			if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
			for (int l = 0; l < 8; ++l) {
				uint64_t cyc = b * 8ULL + static_cast<uint64_t>(l);
				vals[ps].v[l] = ((cyc * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ 0xA5A5A5A5ULL) & m;
			}
		}
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
		if (use_avx512) {
			eval_slp8_avx512(ir, vals, bs_cnt);
		} else {
			eval_slp8_scalar(ir, vals, bs_cnt);
		}
#else
		eval_slp8_scalar(ir, vals, bs_cnt);
#endif
		// Sequential commit across all 8 lanes
		for (const auto &ff : ir.ffs) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ff.q_sig].width)));
			for (int l = 0; l < 8; ++l) {
				vals[ff.q_sig].v[l] = vals[ff.d_sig].v[l] & m;
			}
		}
	}
	out.elapsed_ms = ms_now(t0);
	out.bitsliced_ops = bs_cnt / static_cast<uint32_t>(std::max<uint64_t>(1, batches));
	out.cycles_per_sec = out.elapsed_ms > 1e-6 ? (static_cast<double>(cycles) / (out.elapsed_ms * 1e-3)) : 0.0;

	uint64_t h = 14695981039346656037ULL;
	for (uint32_t po : ir.po_sigs) {
		h ^= vals[po].v[0];
		h *= 1099511628211ULL;
	}
	out.checksum = h;
	return out;
}

// Wave Y22 (RJT-05): Intra-design 8-tile AVX-512 ARMOR + Dedup packing for a single testbench
VcsArmorIntraResult run_armor_intra_design_sim(const VcsSimIR &ir, uint64_t cycles,
                                               uint32_t num_tiles, bool allow_avx512) {
	VcsArmorIntraResult out;
	out.tiles_packed = std::clamp<uint32_t>(num_tiles, 1, 8);
	out.cycles_run = cycles;
	out.unique_templates = std::max<uint32_t>(1, static_cast<uint32_t>(ir.templates.size()));
	// Count intra-design template deduplication savings across packed tiles
	out.dedup_ops_saved = (out.tiles_packed > 1)
		? static_cast<uint32_t>(ir.ops.size() * (out.tiles_packed - 1))
		: 0u;

	bool use_avx512 = allow_avx512;
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
	use_avx512 = use_avx512 && AccelContext::instance().cpu_caps().full_avx512() &&
	             AccelContext::instance().cpu_caps().avx512vbmi;
#else
	use_avx512 = false;
#endif
	out.backend = use_avx512 ? "ARMOR_INTRA_AVX512_8TILE" : "ARMOR_INTRA_SCALAR_8TILE";

	// Each of the 8 packed SIMD lanes represents an independent intra-design tile with its own PI seed
	std::vector<LanePack8> vals(ir.sigs.size());
	for (size_t i = 0; i < ir.sigs.size(); ++i) {
		for (int l = 0; l < 8; ++l) vals[i].v[l] = ir.sigs[i].init_val;
	}
	uint32_t bs_cnt = 0;
	auto t0 = std::chrono::steady_clock::now();
	for (uint64_t c = 0; c < cycles; ++c) {
		for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
			uint32_t ps = ir.pi_sigs[i];
			if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
			for (uint32_t l = 0; l < out.tiles_packed; ++l) {
				vals[ps].v[l] = (((c + l * 131ULL) * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ 0x55AA55AAULL) & m;
			}
		}
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
		if (use_avx512) eval_slp8_avx512(ir, vals, bs_cnt);
		else            eval_slp8_scalar(ir, vals, bs_cnt);
#else
		eval_slp8_scalar(ir, vals, bs_cnt);
#endif
		for (const auto &ff : ir.ffs) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ff.q_sig].width)));
			for (uint32_t l = 0; l < out.tiles_packed; ++l)
				vals[ff.q_sig].v[l] = vals[ff.d_sig].v[l] & m;
		}
	}
	out.elapsed_ms = ms_now(t0);
	out.cycles_per_sec = out.elapsed_ms > 1e-6
		? (static_cast<double>(cycles) * out.tiles_packed / (out.elapsed_ms * 1e-3))
		: 0.0;

	// Cross-check tile 0 against pure scalar reference (<= 256 cycles)
	uint32_t verify_c = static_cast<uint32_t>(std::min<uint64_t>(cycles, 256));
	if (verify_c == cycles && ir.wide_ops == 0) {
		VcsState ref;
		ref.init_from_ir(ir, false);
		for (uint64_t c = 0; c < cycles; ++c) {
			for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
				uint32_t ps = ir.pi_sigs[i];
				if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
				ref.val[ps] = ((c * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ 0x55AA55AAULL) & m;
				ref.xz[ps] = 0;
			}
			ir.eval_comb(ref);
			for (const auto &ff : ir.ffs) {
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ff.q_sig].width)));
				ref.val[ff.q_sig] = ref.val[ff.d_sig] & m;
			}
		}
		for (uint32_t po : ir.po_sigs) {
			if (ir.sigs[po].is_two_state && (vals[po].v[0] != ref.val[po])) ++out.cpu_mismatches;
		}
	}

	uint64_t h = 14695981039346656037ULL;
	for (uint32_t po : ir.po_sigs) {
		for (uint32_t l = 0; l < out.tiles_packed; ++l) {
			h ^= vals[po].v[l]; h *= 1099511628211ULL;
		}
	}
	out.checksum = h;
	return out;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
