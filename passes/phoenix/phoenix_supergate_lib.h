/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y3 (M11 / CUT-01..06, NPN-01..06)
 *
 *  Hardware-accelerated Semi-Canonical NPN Engine (K=4..9 using AVX-512VBMI vpermb
 *  and GFNI gf2p8affineqb + scalar fallback), depth-1..3 Liberty supergate compiler,
 *  dual-output arithmetic cell extractor (HA/FA/CMPR42), unit normalizer across
 *  mock55..mock3, and SHA-256-verified .phx_sglib binary cache / SharedSupergateRegistry.
 */

#ifndef PHOENIX_SUPERGATE_LIB_H
#define PHOENIX_SUPERGATE_LIB_H

#include "kernel/phoenix_accel.h"
#include "kernel/yosys.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

// 512-bit truth table holding any K=1..9 Boolean function in one __m512i register
struct TruthTable512 {
	std::array<uint64_t, 8> w{};

	bool operator==(const TruthTable512 &o) const { return w == o.w; }
	void clear() { w.fill(0ULL); }
	bool get_bit(int m) const { return ((w[m >> 6] >> (m & 63)) & 1ULL) != 0ULL; }
	void set_bit(int m, bool v) {
		if (v) w[m >> 6] |= (1ULL << (m & 63));
		else   w[m >> 6] &= ~(1ULL << (m & 63));
	}
	uint64_t hash64() const {
		uint64_t h = 14695981039346656037ULL;
		for (int i = 0; i < 8; ++i) {
			h ^= w[i];
			h *= 1099511628211ULL;
		}
		return h;
	}
};

struct NpnResult9 {
	TruthTable512 canon{};
	std::array<uint8_t, 9> perm{}; // canon var i maps to original input perm[i]
	uint16_t in_neg = 0;
	bool out_neg = false;
	uint16_t popcnt = 0;
};

// Dispatched NPN canonicalizer (AVX-512VBMI+GFNI vs Scalar, guaranteed bit-exact)
NpnResult9 canonicalize_npn9(const TruthTable512 &tt, int k, AccelTier tier);

struct SgPinInfo {
	std::string name;
	double cap_ff = 1.0;        // normalized to femtofarads (fF)
	double d0_ps = 5.0;         // normalized to picoseconds (ps)
	double r_drive_ps_per_ff = 1.5;
	bool is_fast_outer = false; // lowest-delay CMOS stack pin flag
};

struct SgCell {
	std::string name;
	double area_um2 = 1.0;
	double leakage_nw = 1.0;
	bool is_comb = true;
	bool is_dual_output = false;
	bool is_ha = false;
	bool is_fa = false;
	bool is_cmpr42 = false;
	std::vector<SgPinInfo> inputs;
	std::vector<std::string> outputs;
	std::vector<std::string> functions; // parallel to outputs
	std::vector<uint64_t> tt6;          // K<=6 truth tables per output
	std::vector<uint16_t> tt4;          // K<=4 truth tables per output
	uint8_t num_inputs = 0;
};

struct SgEntry {
	uint32_t cell_idx = 0;      // index into SgLibrary::cells
	uint8_t depth = 1;          // 1..3
	uint8_t num_inputs = 1;     // 1..9
	std::array<uint8_t, 9> pin_perm{};
	uint16_t in_neg = 0;
	bool out_neg = false;
	float intrinsic_ps = 5.0f;
	float area_um2 = 1.0f;
	uint32_t child_sg[2] = {UINT32_MAX, UINT32_MAX}; // optional composite sub-supergates
};

struct SgLibrary {
	std::string lib_name;
	std::string lib_path;
	double time_to_ps = 1.0;      // 1ns -> 1000, 1ps -> 1
	double cap_to_ff  = 1.0;      // 1pF -> 1000, 1fF -> 1
	double leak_to_nw = 1.0;      // 1uW -> 1000, 1nW -> 1, 1pW -> 0.001
	int max_k = 6;
	int max_depth = 3;

	std::vector<SgCell> cells;
	std::vector<SgEntry> supergates;
	std::vector<uint32_t> ha_cells;
	std::vector<uint32_t> fa_cells;
	std::vector<uint32_t> cmpr42_cells;
	std::unordered_map<uint64_t, std::vector<uint32_t>> npn6_buckets;
	std::unordered_map<uint16_t, std::vector<uint32_t>> tt4_buckets;
	std::string source_sha256;

	bool load_liberty_and_compile(const std::string &path, int max_k_in = 6, int max_depth_in = 3, AccelTier tier = AccelTier::Scalar);
	bool save_cache(const std::string &cache_path) const;
	bool load_cache(const std::string &cache_path);
};

// Process-wide immutable registry avoiding redundant Liberty recompilation across passes
class SharedSupergateRegistry {
public:
	static SharedSupergateRegistry &instance();
	const SgLibrary &get_or_build(const std::string &lib_path, int max_k, int max_depth,
	                              const std::string &cache_path = "", AccelTier tier = AccelTier::Scalar);
private:
	std::unordered_map<std::string, SgLibrary> cache_;
};

// Evaluate 16/64/512-bit truth table for a Liberty boolean expression over up to 9 pins
bool eval_liberty_func_tt512(const std::string &expr, const std::vector<std::string> &in_names,
                             TruthTable512 &out_tt);

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_SUPERGATE_LIB_H
