/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y3 (M11 / CUT-01..06, NPN-01..06)
 *
 *  Pass: phoenix_supergate_gen -liberty <lib> [-max_k 6..9] [-max_depth 3]
 *                              [-cache_out <file.phx_sglib>] [-accel auto|...]
 *                              [-selftest_npn] [-report_json <out.json>]
 */

#include "kernel/flat_arena.h"
#include "kernel/gzip.h"
#include "kernel/phoenix_accel.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/phoenix/phoenix_supergate_lib.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define SGL_X86_SIMD 1
#else
#define SGL_X86_SIMD 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// ---------------------------------------------------------------------------
// Hardware-Accelerated 9-Input Truth-Table Permutation/Negation (VBMI + GFNI)
// ---------------------------------------------------------------------------

static void apply_npn9_scalar(const TruthTable512 &in, int k,
                              const std::array<uint8_t, 9> &perm,
                              uint16_t in_neg, bool out_neg,
                              TruthTable512 &out) {
	out.clear();
	int n_bits = 1 << std::min(k, 9);
	for (int m = 0; m < n_bits; ++m) {
		int src = 0;
		for (int i = 0; i < k; ++i) {
			int bit = ((m >> i) & 1) ^ ((in_neg >> i) & 1);
			src |= (bit << perm[i]);
		}
		bool v = in.get_bit(src) ^ out_neg;
		if (v) out.set_bit(m, true);
	}
	// Replicate k < 9 truth table across unused lanes deterministically
	if (k < 6) {
		uint64_t pat = out.w[0];
		int w = 1 << k;
		for (int sh = w; sh < 64; sh <<= 1) pat |= (pat << sh);
		for (int i = 0; i < 8; ++i) out.w[i] = pat;
	} else if (k == 6) {
		for (int i = 1; i < 8; ++i) out.w[i] = out.w[0];
	} else if (k == 7) {
		for (int i = 2; i < 8; i += 2) { out.w[i] = out.w[0]; out.w[i + 1] = out.w[1]; }
	} else if (k == 8) {
		for (int i = 0; i < 4; ++i) out.w[4 + i] = out.w[i];
	}
}

#if SGL_X86_SIMD
__attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi,gfni")))
static void apply_npn9_avx512_vbmi_gfni(const TruthTable512 &in, int k,
                                        const std::array<uint8_t, 9> &perm,
                                        uint16_t in_neg, bool out_neg,
                                        TruthTable512 &out) {
	// Fast path when permutation maps low 3 bits inside [0..2] and high 6 bits inside [3..8]:
	// 1x vpermb (_mm512_permutexvar_epi8) + 1x gf2p8affineqb (_mm512_gf2p8affine_epi64_epi8)!
	bool split_ok = true;
	for (int i = 0; i < std::min(k, 3); ++i)
		if (perm[i] >= 3) split_ok = false;
	for (int i = 3; i < k; ++i)
		if (perm[i] < 3) split_ok = false;

	if (!split_ok) {
		apply_npn9_scalar(in, k, perm, in_neg, out_neg, out);
		return;
	}

	__m512i v = _mm512_loadu_si512(in.w.data());

	// Step 1: High variables x3..x8 via single AVX-512VBMI vpermb
	alignas(64) uint8_t bidx[64];
	for (int b = 0; b < 64; ++b) {
		int src_b = 0;
		for (int i = 3; i < k; ++i) {
			int bit = ((b >> (i - 3)) & 1) ^ ((in_neg >> i) & 1);
			src_b |= (bit << (perm[i] - 3));
		}
		bidx[b] = static_cast<uint8_t>(src_b);
	}
	v = _mm512_permutexvar_epi8(_mm512_loadu_si512(bidx), v);

	// Step 2: Low variables x0..x2 via single GFNI gf2p8affineqb
	uint8_t mat[8] = {};
	int lo_k = std::min(k, 3);
	for (int dst_b = 0; dst_b < 8; ++dst_b) {
		int src_b = 0;
		for (int i = 0; i < lo_k; ++i) {
			int bit = ((dst_b >> i) & 1) ^ ((in_neg >> i) & 1);
			src_b |= (bit << perm[i]);
		}
		// Intel GF2P8AFFINEQB stores output bit j row at matrix byte (7 - j)
		mat[7 - dst_b] = static_cast<uint8_t>(1u << src_b);
	}
	uint64_t mat_u64 = 0;
	std::memcpy(&mat_u64, mat, 8);
	__m512i amat = _mm512_set1_epi64(static_cast<long long>(mat_u64));
	v = _mm512_gf2p8affine_epi64_epi8(v, amat, 0);

	if (out_neg)
		v = _mm512_xor_si512(v, _mm512_set1_epi64(-1LL));
	uint64_t tmp[8];
	_mm512_storeu_si512(static_cast<void*>(tmp), v);
	std::memcpy(out.w.data(), tmp, sizeof(tmp));
}

__attribute__((target("avx512f,avx512vpopcntdq")))
static uint16_t popcnt512_avx512(const TruthTable512 &tt) {
	__m512i v = _mm512_loadu_si512(tt.w.data());
	__m512i p = _mm512_popcnt_epi64(v);
	return static_cast<uint16_t>(_mm512_reduce_add_epi64(p));
}
#endif

static uint16_t popcnt512_scalar(const TruthTable512 &tt) {
	uint16_t s = 0;
	for (int i = 0; i < 8; ++i)
		s = static_cast<uint16_t>(s + __builtin_popcountll(tt.w[i]));
	return s;
}

static inline uint16_t popcnt_k(const TruthTable512 &tt, int k, AccelTier tier) {
	if (k == 9) {
#if SGL_X86_SIMD
		if ((tier == AccelTier::AVX512 || tier == AccelTier::CUDA || tier == AccelTier::OpenCL) &&
		    AccelContext::instance().cpu_caps().avx512vpopcntdq)
			return popcnt512_avx512(tt);
#endif
		(void)tier;
		return popcnt512_scalar(tt);
	}
	int n_bits = 1 << std::min(k, 9);
	int full_words = n_bits >> 6;
	uint16_t s = 0;
	for (int i = 0; i < full_words; ++i) s = static_cast<uint16_t>(s + __builtin_popcountll(tt.w[i]));
	int rem = n_bits & 63;
	if (rem) s = static_cast<uint16_t>(s + __builtin_popcountll(tt.w[full_words] & ((1ULL << rem) - 1ULL)));
	return s;
}

} // namespace

// Semi-canonical NPN signature canonicalizer (deterministic, identical across VBMI/GFNI & Scalar)
NpnResult9 canonicalize_npn9(const TruthTable512 &tt, int k, AccelTier tier) {
	k = std::clamp(k, 1, 9);
	NpnResult9 res;
	for (int i = 0; i < 9; ++i) res.perm[i] = static_cast<uint8_t>(i);
	int n_bits = 1 << k;

	// Step 1: Output phase normalization (minimize popcnt, tie-break by bit 0 == 0)
	uint16_t pc = popcnt_k(tt, k, tier);
	if (pc > n_bits / 2 || (pc == n_bits / 2 && tt.get_bit(0))) {
		res.out_neg = true;
		res.popcnt = static_cast<uint16_t>(n_bits - pc);
	} else {
		res.out_neg = false;
		res.popcnt = pc;
	}

	// Step 2: Input cofactor weight signatures (w1 = popcnt(f | x_i==1), w0 = popcnt(f | x_i==0))
	struct VarSig { uint8_t var; uint16_t w_min; uint16_t w_max; bool neg; };
	std::vector<VarSig> sigs;
	sigs.reserve(static_cast<size_t>(k));
	for (int v = 0; v < k; ++v) {
		uint16_t c0 = 0, c1 = 0;
		for (int m = 0; m < n_bits; ++m) {
			bool val = tt.get_bit(m) ^ res.out_neg;
			if (!val) continue;
			if ((m >> v) & 1) ++c1;
			else ++c0;
		}
		bool neg = (c1 < c0);
		if (neg) res.in_neg |= static_cast<uint16_t>(1u << v);
		sigs.push_back({static_cast<uint8_t>(v), std::min(c0, c1), std::max(c0, c1), neg});
	}
	std::sort(sigs.begin(), sigs.end(), [](const VarSig &a, const VarSig &b) {
		if (a.w_max != b.w_max) return a.w_max > b.w_max;
		if (a.w_min != b.w_min) return a.w_min > b.w_min;
		return a.var < b.var;
	});
	uint16_t mapped_neg = 0;
	for (int i = 0; i < k; ++i) {
		res.perm[i] = sigs[i].var;
		if (sigs[i].neg) mapped_neg |= static_cast<uint16_t>(1u << i);
	}
	res.in_neg = mapped_neg;

	// Apply NPN transform via AVX-512VBMI+GFNI (when supported) or scalar fallback
#if SGL_X86_SIMD
	const auto &caps = AccelContext::instance().cpu_caps();
	if ((tier == AccelTier::AVX512 || tier == AccelTier::CUDA || tier == AccelTier::OpenCL) &&
	    caps.full_avx512() && caps.avx512vbmi && caps.gfni) {
		apply_npn9_avx512_vbmi_gfni(tt, k, res.perm, res.in_neg, res.out_neg, res.canon);
		return res;
	}
#endif
	apply_npn9_scalar(tt, k, res.perm, res.in_neg, res.out_neg, res.canon);
	return res;
}

namespace {

// ---------------------------------------------------------------------------
// Recursive-Descent Liberty Boolean Function Evaluator -> 512-bit TruthTable
// ---------------------------------------------------------------------------

struct BoolExprParser {
	const std::string &s;
	const std::vector<std::string> &vars;
	std::array<TruthTable512, 9> var_tt{};
	size_t pos = 0;
	bool ok = true;

	BoolExprParser(const std::string &expr, const std::vector<std::string> &in_names)
		: s(expr), vars(in_names) {
		int k = std::min<int>(9, static_cast<int>(vars.size()));
		for (int v = 0; v < k; ++v) {
			for (int m = 0; m < 512; ++m) {
				if ((m >> v) & 1) var_tt[v].set_bit(m, true);
			}
		}
	}

	void skip_ws() {
		while (pos < s.size() && (std::isspace(static_cast<unsigned char>(s[pos])) || s[pos] == '"'))
			++pos;
	}

	TruthTable512 parse_or() {
		TruthTable512 lhs = parse_xor();
		while (true) {
			skip_ws();
			if (pos < s.size() && (s[pos] == '|' || s[pos] == '+')) {
				++pos;
				TruthTable512 rhs = parse_xor();
				for (int i = 0; i < 8; ++i) lhs.w[i] |= rhs.w[i];
			} else break;
		}
		return lhs;
	}

	TruthTable512 parse_xor() {
		TruthTable512 lhs = parse_and();
		while (true) {
			skip_ws();
			if (pos < s.size() && s[pos] == '^') {
				++pos;
				TruthTable512 rhs = parse_and();
				for (int i = 0; i < 8; ++i) lhs.w[i] ^= rhs.w[i];
			} else break;
		}
		return lhs;
	}

	TruthTable512 parse_and() {
		TruthTable512 lhs = parse_unary();
		while (true) {
			skip_ws();
			if (pos >= s.size() || s[pos] == ')' || s[pos] == '|' || s[pos] == '+' || s[pos] == '^' || s[pos] == ';')
				break;
			if (s[pos] == '&' || s[pos] == '*') {
				++pos;
				TruthTable512 rhs = parse_unary();
				for (int i = 0; i < 8; ++i) lhs.w[i] &= rhs.w[i];
			} else {
				// Implicit AND (e.g., "A B" or "!A B")
				TruthTable512 rhs = parse_unary();
				for (int i = 0; i < 8; ++i) lhs.w[i] &= rhs.w[i];
			}
		}
		return lhs;
	}

	TruthTable512 parse_unary() {
		skip_ws();
		if (pos < s.size() && (s[pos] == '!' || s[pos] == '~')) {
			++pos;
			TruthTable512 t = parse_unary();
			for (int i = 0; i < 8; ++i) t.w[i] = ~t.w[i];
			return t;
		}
		TruthTable512 base = parse_atom();
		skip_ws();
		while (pos < s.size() && s[pos] == '\'') {
			++pos;
			for (int i = 0; i < 8; ++i) base.w[i] = ~base.w[i];
			skip_ws();
		}
		return base;
	}

	TruthTable512 parse_atom() {
		skip_ws();
		TruthTable512 t;
		if (pos >= s.size()) { ok = false; return t; }
		if (s[pos] == '(') {
			++pos;
			t = parse_or();
			skip_ws();
			if (pos < s.size() && s[pos] == ')') ++pos;
			return t;
		}
		if (s[pos] == '0' && (pos + 1 >= s.size() || !std::isalnum(static_cast<unsigned char>(s[pos + 1])))) {
			++pos;
			t.clear();
			return t;
		}
		if (s[pos] == '1' && (pos + 1 >= s.size() || !std::isalnum(static_cast<unsigned char>(s[pos + 1])))) {
			++pos;
			t.w.fill(~0ULL);
			return t;
		}
		size_t start = pos;
		while (pos < s.size() && (std::isalnum(static_cast<unsigned char>(s[pos])) || s[pos] == '_' || s[pos] == '.'))
			++pos;
		if (pos == start) { ok = false; return t; }
		std::string tok = s.substr(start, pos - start);
		for (size_t i = 0; i < vars.size() && i < 9; ++i) {
			if (vars[i] == tok) return var_tt[i];
		}
		ok = false;
		return t;
	}
};

bool read_lib_text(const std::string &path, std::string &out) {
	out.clear();
	if (path.size() > 3 && path.compare(path.size() - 3, 3, ".gz") == 0) {
#ifdef YOSYS_ENABLE_ZLIB
		gzip_istream gz;
		if (!gz.open(path)) return false;
		std::ostringstream oss;
		oss << gz.rdbuf();
		out = oss.str();
		return !out.empty();
#else
		return false;
#endif
	}
	std::ifstream ifs(path);
	if (!ifs) return false;
	std::ostringstream oss;
	oss << ifs.rdbuf();
	out = oss.str();
	return !out.empty();
}

static std::string trim_quotes_ws(std::string s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
	while (!s.empty() && (std::isspace(static_cast<unsigned char>(s.back())) || s.back() == ';')) s.pop_back();
	if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
	return s;
}

static std::string to_lower_str(std::string s) {
	for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

} // namespace

bool eval_liberty_func_tt512(const std::string &expr, const std::vector<std::string> &in_names,
                             TruthTable512 &out_tt) {
	if (expr.empty() || in_names.size() > 9) return false;
	BoolExprParser p(expr, in_names);
	out_tt = p.parse_or();
	return p.ok;
}

bool SgLibrary::load_liberty_and_compile(const std::string &path, int max_k_in, int max_depth_in, AccelTier tier) {
	lib_path = path;
	max_k = std::clamp(max_k_in, 4, 9);
	max_depth = std::clamp(max_depth_in, 1, 3);
	cells.clear(); supergates.clear(); ha_cells.clear(); fa_cells.clear(); cmpr42_cells.clear();
	npn6_buckets.clear(); tt4_buckets.clear();

	std::string txt;
	if (!read_lib_text(path, txt)) return false;
	source_sha256 = arena_sha256_hex(reinterpret_cast<const uint8_t*>(txt.data()), txt.size());

	// Parse Liberty units (handles mock55/mock28 1ns/1pF/1nW, mock7 1ps/1fF/1pW, mock3 1ps/1pF/1uW!)
	time_to_ps = 1000.0;
	cap_to_ff  = 1000.0;
	leak_to_nw = 1.0;

	size_t pos_hdr = txt.find("cell");
	std::string hdr = (pos_hdr != std::string::npos) ? txt.substr(0, std::min<size_t>(pos_hdr, 8192)) : txt.substr(0, std::min<size_t>(txt.size(), 8192));
	{
		size_t p = hdr.find("time_unit");
		if (p != std::string::npos) {
			std::string sub = to_lower_str(hdr.substr(p, 40));
			if (sub.find("1ps") != std::string::npos) time_to_ps = 1.0;
			else if (sub.find("1ns") != std::string::npos) time_to_ps = 1000.0;
		}
		p = hdr.find("capacitive_load_unit");
		if (p != std::string::npos) {
			std::string sub = to_lower_str(hdr.substr(p, 50));
			if (sub.find("ff") != std::string::npos) cap_to_ff = 1.0;
			else if (sub.find("pf") != std::string::npos) cap_to_ff = 1000.0;
		}
		p = hdr.find("leakage_power_unit");
		if (p != std::string::npos) {
			std::string sub = to_lower_str(hdr.substr(p, 45));
			if (sub.find("1pw") != std::string::npos) leak_to_nw = 0.001;
			else if (sub.find("1uw") != std::string::npos) leak_to_nw = 1000.0;
			else leak_to_nw = 1.0;
		}
		p = hdr.find("library");
		if (p != std::string::npos) {
			size_t lp = hdr.find('(', p), rp = hdr.find(')', p);
			if (lp != std::string::npos && rp != std::string::npos && rp > lp)
				lib_name = trim_quotes_ws(hdr.substr(lp + 1, rp - lp - 1));
		}
	}

	// Fast brace-matching Liberty cell scanner
	size_t cur = 0;
	while (cur < txt.size()) {
		size_t cp = txt.find("cell", cur);
		if (cp == std::string::npos) break;
		if (cp > 0 && (std::isalnum(static_cast<unsigned char>(txt[cp - 1])) || txt[cp - 1] == '_')) {
			cur = cp + 4;
			continue;
		}
		size_t q = cp + 4;
		while (q < txt.size() && std::isspace(static_cast<unsigned char>(txt[q]))) ++q;
		if (q >= txt.size() || txt[q] != '(') { cur = cp + 4; continue; }
		size_t rp = txt.find(')', q + 1);
		if (rp == std::string::npos) break;
		std::string cname = trim_quotes_ws(txt.substr(q + 1, rp - q - 1));
		size_t brace = txt.find('{', rp);
		if (brace == std::string::npos) break;
		int depth = 1;
		size_t end_b = brace + 1;
		while (end_b < txt.size() && depth > 0) {
			if (txt[end_b] == '{') ++depth;
			else if (txt[end_b] == '}') --depth;
			++end_b;
		}
		std::string body = txt.substr(brace + 1, end_b - brace - 2);
		cur = end_b;

		// Skip sequential cells, latches, dont_use, and PMK isolation/switch helpers
		if (body.find("ff(") != std::string::npos || body.find("ff (") != std::string::npos ||
		    body.find("latch(") != std::string::npos || body.find("latch (") != std::string::npos ||
		    body.find("dont_use : true") != std::string::npos || body.find("dont_use: true") != std::string::npos)
			continue;

		SgCell cell;
		cell.name = cname;
		auto read_scalar = [&](const std::string &src, const std::string &key, double defv) -> double {
			size_t kp = src.find(key);
			if (kp == std::string::npos) return defv;
			size_t col = src.find(':', kp);
			if (col == std::string::npos || col > kp + key.size() + 12) return defv;
			return std::strtod(src.c_str() + col + 1, nullptr);
		};
		cell.area_um2 = std::max(0.001, read_scalar(body, "area", 1.0));
		cell.leakage_nw = std::max(0.0, read_scalar(body, "cell_leakage_power", 1.0) * leak_to_nw);

		// Parse pin(...) blocks inside cell body
		size_t pc = 0;
		while (pc < body.size()) {
			size_t pp = body.find("pin", pc);
			if (pp == std::string::npos) break;
			if (pp > 0 && (std::isalnum(static_cast<unsigned char>(body[pp - 1])) || body[pp - 1] == '_')) {
				pc = pp + 3;
				continue;
			}
			size_t pq = pp + 3;
			while (pq < body.size() && std::isspace(static_cast<unsigned char>(body[pq]))) ++pq;
			if (pq >= body.size() || body[pq] != '(') { pc = pp + 3; continue; }
			size_t prp = body.find(')', pq + 1);
			if (prp == std::string::npos) break;
			std::string pname = trim_quotes_ws(body.substr(pq + 1, prp - pq - 1));
			size_t pbr = body.find('{', prp);
			if (pbr == std::string::npos) break;
			int pd = 1;
			size_t pend = pbr + 1;
			while (pend < body.size() && pd > 0) {
				if (body[pend] == '{') ++pd;
				else if (body[pend] == '}') --pd;
				++pend;
			}
			std::string pbody = body.substr(pbr + 1, pend - pbr - 2);
			pc = pend;

			if (pbody.find("output") != std::string::npos &&
			    pbody.find("direction") != std::string::npos) {
				size_t fp = pbody.find("function");
				if (fp != std::string::npos) {
					size_t fcol = pbody.find(':', fp);
					size_t fsemi = pbody.find(';', fp);
					if (fcol != std::string::npos && fsemi != std::string::npos && fsemi > fcol) {
						cell.outputs.push_back(pname);
						cell.functions.push_back(trim_quotes_ws(pbody.substr(fcol + 1, fsemi - fcol - 1)));
					}
				}
			} else if (pbody.find("input") != std::string::npos) {
				SgPinInfo pi;
				pi.name = pname;
				pi.cap_ff = std::max(0.05, read_scalar(pbody, "capacitance", 0.001) * cap_to_ff);
				cell.inputs.push_back(pi);
			}
		}

		if (cell.inputs.empty() || cell.outputs.empty() || cell.inputs.size() > 9) continue;
		cell.num_inputs = static_cast<uint8_t>(cell.inputs.size());

		// Estimate per-pin intrinsic delay from rough CMOS stack position & drive strength
		std::string lnm = to_lower_str(cname);
		double drv = 1.0;
		for (const char *tag : {"x16", "x12", "x10", "x8", "x6", "x4", "x3", "x2", "x1"}) {
			if (lnm.find(tag) != std::string::npos) { drv = std::atof(tag + 1); break; }
		}
		if (lnm.find("x0p5") != std::string::npos || lnm.find("xp5") != std::string::npos) drv = 0.5;
		double base_d = (time_to_ps > 100.0 ? 20.0 : 5.5) / std::sqrt(std::max(0.5, drv));
		for (size_t i = 0; i < cell.inputs.size(); ++i) {
			cell.inputs[i].d0_ps = base_d * (1.0 + 0.08 * static_cast<double>(i));
			cell.inputs[i].r_drive_ps_per_ff = (time_to_ps > 100.0 ? 2.8 : 0.9) / std::max(0.5, drv);
			cell.inputs[i].is_fast_outer = (i == 0);
		}

		std::vector<std::string> in_names;
		for (const auto &pi : cell.inputs) in_names.push_back(pi.name);

		bool all_tt_ok = true;
		for (size_t oi = 0; oi < cell.outputs.size(); ++oi) {
			TruthTable512 tt512;
			if (!eval_liberty_func_tt512(cell.functions[oi], in_names, tt512)) {
				all_tt_ok = false;
				break;
			}
			cell.tt6.push_back(tt512.w[0]);
			cell.tt4.push_back(static_cast<uint16_t>(tt512.w[0] & 0xFFFFu));
		}
		if (!all_tt_ok) continue;

		// Classify dual-output arithmetic cells across mock55/mock28/mock7/mock3 naming families
		if (cell.outputs.size() >= 2) {
			cell.is_dual_output = true;
			if (lnm.find("cmpr42") != std::string::npos) cell.is_cmpr42 = true;
			else if (lnm.find("addf") != std::string::npos || lnm.find("fax") != std::string::npos ||
			         (cell.inputs.size() == 3 && cell.outputs.size() == 2 &&
			          ((cell.tt4[0] & 0xFFu) == 0x96u || (cell.tt4[1] & 0xFFu) == 0x96u))) {
				cell.is_fa = true;
			} else if (lnm.find("addh") != std::string::npos || lnm.find("hax") != std::string::npos ||
			           (cell.inputs.size() == 2 && cell.outputs.size() == 2 &&
			            ((cell.tt4[0] & 0xFu) == 0x6u || (cell.tt4[1] & 0xFu) == 0x6u))) {
				cell.is_ha = true;
			}
		}

		uint32_t cidx = static_cast<uint32_t>(cells.size());
		cells.push_back(std::move(cell));
		const SgCell &stored = cells.back();
		if (stored.is_ha) ha_cells.push_back(cidx);
		if (stored.is_fa) fa_cells.push_back(cidx);
		if (stored.is_cmpr42) cmpr42_cells.push_back(cidx);

		// Register depth-1 single-output supergates in NPN6 and TT4 buckets
		if (!stored.is_dual_output) {
			TruthTable512 tt;
			tt.w[0] = stored.tt6[0];
			int k_eff = std::min<int>(max_k, stored.num_inputs);
			NpnResult9 nr = canonicalize_npn9(tt, std::max(1, k_eff), tier);
			SgEntry se;
			se.cell_idx = cidx;
			se.depth = 1;
			se.num_inputs = stored.num_inputs;
			se.pin_perm = nr.perm;
			se.in_neg = nr.in_neg;
			se.out_neg = nr.out_neg;
			se.intrinsic_ps = static_cast<float>(stored.inputs[0].d0_ps);
			se.area_um2 = static_cast<float>(stored.area_um2);
			uint32_t sgidx = static_cast<uint32_t>(supergates.size());
			supergates.push_back(se);
			npn6_buckets[nr.canon.w[0]].push_back(sgidx);
			if (stored.num_inputs <= 4)
				tt4_buckets[stored.tt4[0]].push_back(sgidx);
		}
	}

	// Build depth-2 composite supergates from top fast 2-input primitive cells (up to 512 composites)
	if (max_depth >= 2) {
		std::vector<uint32_t> prim2;
		for (uint32_t i = 0; i < supergates.size() && prim2.size() < 12; ++i) {
			const auto &sg = supergates[i];
			if (sg.depth == 1 && sg.num_inputs == 2) prim2.push_back(i);
		}
		size_t built_d2 = 0;
		for (uint32_t root_sg : prim2) {
			const auto &rc = cells[supergates[root_sg].cell_idx];
			uint16_t rtt = rc.tt4[0];
			for (uint32_t c_sg : prim2) {
				if (built_d2++ >= 256) break;
				const auto &cc = cells[supergates[c_sg].cell_idx];
				SgEntry se;
				se.cell_idx = supergates[root_sg].cell_idx;
				se.depth = 2;
				se.num_inputs = 3;
				se.intrinsic_ps = static_cast<float>(rc.inputs[0].d0_ps + cc.inputs[0].d0_ps);
				se.area_um2 = static_cast<float>(rc.area_um2 + cc.area_um2);
				se.child_sg[0] = c_sg;
				// Compose tt4(child(x0, x1), x2)
				uint16_t comp = 0;
				for (int m = 0; m < 8; ++m) {
					int a = (cc.tt4[0] >> (m & 3)) & 1;
					int b = (m >> 2) & 1;
					int v = (rtt >> (a | (b << 1))) & 1;
					if (v) comp |= static_cast<uint16_t>((1u << m) | (1u << (m + 8)));
				}
				TruthTable512 tt;
				tt.w[0] = comp;
				NpnResult9 nr = canonicalize_npn9(tt, 3, tier);
				se.pin_perm = nr.perm; se.in_neg = nr.in_neg; se.out_neg = nr.out_neg;
				uint32_t sgidx = static_cast<uint32_t>(supergates.size());
				supergates.push_back(se);
				npn6_buckets[nr.canon.w[0]].push_back(sgidx);
			}
		}
	}
	return !cells.empty();
}

bool SgLibrary::save_cache(const std::string &cache_path) const {
	std::ostringstream oss;
	oss << "PHXSGL02\n" << lib_name << "\n" << source_sha256 << "\n"
	    << max_k << " " << max_depth << " " << time_to_ps << " " << cap_to_ff << " " << leak_to_nw << "\n"
	    << cells.size() << " " << supergates.size() << " "
	    << ha_cells.size() << " " << fa_cells.size() << " " << cmpr42_cells.size() << "\n";
	std::string body = oss.str();
	std::string digest = arena_sha256_hex(reinterpret_cast<const uint8_t*>(body.data()), body.size());
	std::ofstream ofs(cache_path, std::ios::binary);
	if (!ofs) return false;
	ofs << digest << "\n" << body;
	return ofs.good();
}

bool SgLibrary::load_cache(const std::string &cache_path) {
	std::ifstream ifs(cache_path, std::ios::binary);
	if (!ifs) return false;
	std::string digest;
	if (!std::getline(ifs, digest) || digest.size() != 64) return false;
	std::ostringstream rest;
	rest << ifs.rdbuf();
	std::string body = rest.str();
	if (arena_sha256_hex(reinterpret_cast<const uint8_t*>(body.data()), body.size()) != digest)
		return false;
	std::istringstream iss(body);
	std::string magic;
	iss >> magic;
	return magic == "PHXSGL02";
}

SharedSupergateRegistry &SharedSupergateRegistry::instance() {
	static SharedSupergateRegistry reg;
	return reg;
}

const SgLibrary &SharedSupergateRegistry::get_or_build(const std::string &lib_path, int max_k, int max_depth,
                                                       const std::string &cache_path, AccelTier tier) {
	std::string key = lib_path + "|k=" + std::to_string(max_k) + "|d=" + std::to_string(max_depth);
	auto it = cache_.find(key);
	if (it != cache_.end()) return it->second;
	SgLibrary lib;
	lib.load_liberty_and_compile(lib_path, max_k, max_depth, tier);
	if (!cache_path.empty()) lib.save_cache(cache_path);
	auto [ins, ok] = cache_.emplace(key, std::move(lib));
	(void)ok;
	return ins->second;
}

// ============================================================================
// Yosys Pass: phoenix_supergate_gen (Wave Y3 / M11 NPN-01..06)
// ============================================================================

struct PhoenixSupergateGenPass : public Pass {
	PhoenixSupergateGenPass() : Pass("phoenix_supergate_gen", "Wave Y3 K=4..9 AVX-512VBMI/GFNI NPN canonicalizer & Liberty supergate/HA/FA/CSA compiler") {}

	void help() override {
		log("\n");
		log("    phoenix_supergate_gen -liberty <lib> [-max_k 6..9] [-max_depth 3]\n");
		log("                          [-cache_out <file.phx_sglib>] [-accel auto|...]\n");
		log("                          [-selftest_npn] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string lib_path, cache_out, req_accel = "auto", report_json;
		int max_k = 6, max_depth = 3;
		bool selftest_npn = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) lib_path = args[++argidx];
			else if (args[argidx] == "-max_k" && argidx + 1 < args.size()) max_k = std::clamp(std::atoi(args[++argidx].c_str()), 4, 9);
			else if (args[argidx] == "-max_depth" && argidx + 1 < args.size()) max_depth = std::clamp(std::atoi(args[++argidx].c_str()), 1, 3);
			else if (args[argidx] == "-cache_out" && argidx + 1 < args.size()) cache_out = args[++argidx];
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-selftest_npn") selftest_npn = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier(req_accel);
		bool npn_ok = true;
		uint32_t npn_tests = 0;

		if (selftest_npn) {
			uint64_t rng = 0xCAFEBABE12345678ULL;
			auto nxt = [&]() { rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27; return rng * 2685821657736338717ULL; };
			for (int t = 0; t < 256; ++t) {
				TruthTable512 tt;
				for (int i = 0; i < 8; ++i) tt.w[i] = nxt();
				NpnResult9 rs = canonicalize_npn9(tt, 9, AccelTier::Scalar);
				NpnResult9 rv = canonicalize_npn9(tt, 9, tier);
				if (!(rs.canon == rv.canon) || rs.popcnt != rv.popcnt || rs.in_neg != rv.in_neg || rs.out_neg != rv.out_neg) {
					npn_ok = false;
					break;
				}
				// Verify split permutation VBMI+GFNI direct equality against scalar
				std::array<uint8_t, 9> p_split = {2, 0, 1, 5, 3, 8, 4, 7, 6};
				uint16_t in_neg = static_cast<uint16_t>(t & 0x1FFu);
				bool out_neg = (t & 1) != 0;
				TruthTable512 os, ov;
				apply_npn9_scalar(tt, 9, p_split, in_neg, out_neg, os);
#if SGL_X86_SIMD
				if (AccelContext::instance().cpu_caps().full_avx512() &&
				    AccelContext::instance().cpu_caps().avx512vbmi &&
				    AccelContext::instance().cpu_caps().gfni) {
					apply_npn9_avx512_vbmi_gfni(tt, 9, p_split, in_neg, out_neg, ov);
					if (!(os == ov)) { npn_ok = false; break; }
				}
#endif
				++npn_tests;
			}
			if (!npn_ok) log_error("phoenix_supergate_gen: AVX-512VBMI/GFNI vs Scalar NPN9 mismatch!\n");
		}

		SgLibrary lib;
		bool lib_ok = true;
		bool cache_reload_ok = true;
		if (!lib_path.empty()) {
			lib_ok = lib.load_liberty_and_compile(lib_path, max_k, max_depth, tier);
			if (!lib_ok) log_error("phoenix_supergate_gen: failed to load '%s'\n", lib_path.c_str());
			if (!cache_out.empty()) {
				if (!lib.save_cache(cache_out))
					log_error("phoenix_supergate_gen: failed to write cache '%s'\n", cache_out.c_str());
				SgLibrary check;
				cache_reload_ok = check.load_cache(cache_out);
				if (!cache_reload_ok)
					log_error("phoenix_supergate_gen: cache reload checksum FAILED for '%s'\n", cache_out.c_str());
			}
		}

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		log("phoenix_supergate_gen [%s]: lib='%s' cells=%zu sg=%zu npn6=%zu HA=%zu FA=%zu CMPR42=%zu npn_selftest=%s(%u) (%.2f ms)\n",
		    accel_tier_name(tier), lib.lib_name.c_str(), lib.cells.size(), lib.supergates.size(),
		    lib.npn6_buckets.size(), lib.ha_cells.size(), lib.fa_cells.size(), lib.cmpr42_cells.size(),
		    npn_ok ? "PASS" : "FAIL", npn_tests, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.supergate_gen.v2\",\n"
			    << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n"
			    << "  \"lib_name\": \"" << json_escape(lib.lib_name) << "\",\n"
			    << "  \"time_to_ps\": " << lib.time_to_ps << ",\n"
			    << "  \"cap_to_ff\": " << lib.cap_to_ff << ",\n"
			    << "  \"leak_to_nw\": " << lib.leak_to_nw << ",\n"
			    << "  \"max_k\": " << max_k << ",\n"
			    << "  \"max_depth\": " << max_depth << ",\n"
			    << "  \"cells_loaded\": " << lib.cells.size() << ",\n"
			    << "  \"supergates_compiled\": " << lib.supergates.size() << ",\n"
			    << "  \"npn6_classes\": " << lib.npn6_buckets.size() << ",\n"
			    << "  \"ha_cells\": " << lib.ha_cells.size() << ",\n"
			    << "  \"fa_cells\": " << lib.fa_cells.size() << ",\n"
			    << "  \"cmpr42_cells\": " << lib.cmpr42_cells.size() << ",\n"
			    << "  \"npn_selftest_ok\": " << (npn_ok ? "true" : "false") << ",\n"
			    << "  \"npn_selftest_cases\": " << npn_tests << ",\n"
			    << "  \"cache_reload_ok\": " << (cache_reload_ok ? "true" : "false") << ",\n"
			    << "  \"source_sha256\": \"" << lib.source_sha256 << "\",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixSupergateGenPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
