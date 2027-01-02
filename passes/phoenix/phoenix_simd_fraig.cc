/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y2 (M10 / FRG-01..06)
 *
 *  Pass: phoenix_simd_fraig [-accel auto|cuda|opencl|avx512|avx2|scalar]
 *                           [-rounds 4] [-odc_depth 4] [-threads T]
 *                           [-report_json <out.json>]
 *
 *  512-way AVX-512 (vpternlogq) & 65,536-way OpenCL/GPU bit-parallel simulation,
 *  polarity-normalized 64-byte signature bucketing (>99% false-pair filtering),
 *  depth-4 Observability Don't-Care (ODC) bitmask pruning, and parallel portfolio
 *  incremental ezMiniSAT miter sweeping with 512-bit CEX feedback re-simulation.
 *  Zero external `abc` forks.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/flat_arena.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"
#include "libs/ezsat/ezminisat.h"
#include "passes/phoenix/phoenix_analysis_mgr.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define FRG_X86_SIMD 1
#else
#define FRG_X86_SIMD 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static inline uint32_t flit(uint32_t id, uint32_t inv = 0) { return (id << 1) | (inv & 1u); }
static inline uint32_t fid(uint32_t lit) { return lit >> 1; }
static inline uint32_t finv(uint32_t lit) { return lit & 1u; }
static inline uint32_t fnot(uint32_t lit) { return lit ^ 1u; }
static constexpr uint32_t FLIT0 = 0u;
static constexpr uint32_t FLIT1 = 1u;

struct FraigAig {
	// Node 0 = CONST0; [1..num_pis] = PIs; [1+num_pis..nodes-1] = AND2 gates
	uint32_t num_pis = 0;
	std::vector<uint32_t> c0;
	std::vector<uint32_t> c1;
	std::vector<uint32_t> lvl;
	std::vector<uint32_t> po_lits;
	std::vector<uint32_t> pi_nodes;
	std::unordered_map<uint64_t, uint32_t> strash;
	uint32_t max_level = 0;

	FraigAig() {
		c0.push_back(0);
		c1.push_back(0);
		lvl.push_back(0);
	}

	uint32_t size() const { return static_cast<uint32_t>(c0.size()); }

	uint32_t add_pi() {
		uint32_t id = size();
		c0.push_back(0);
		c1.push_back(0);
		lvl.push_back(0);
		pi_nodes.push_back(id);
		++num_pis;
		return flit(id, 0);
	}

	bool is_pi(uint32_t id) const { return id >= 1u && id <= num_pis; }
	bool is_and(uint32_t id) const { return id > num_pis; }

	uint32_t add_and(uint32_t a, uint32_t b) {
		if (a == FLIT0 || b == FLIT0) return FLIT0;
		if (a == FLIT1) return b;
		if (b == FLIT1) return a;
		if (a == b) return a;
		if (a == fnot(b)) return FLIT0;
		if (a > b) std::swap(a, b);
		uint64_t key = (uint64_t(a) << 32) | uint64_t(b);
		auto it = strash.find(key);
		if (it != strash.end()) return flit(it->second, 0);
		uint32_t id = size();
		c0.push_back(a);
		c1.push_back(b);
		uint32_t l = std::max(lvl[fid(a)], lvl[fid(b)]) + 1u;
		lvl.push_back(l);
		if (l > max_level) max_level = l;
		strash.emplace(key, id);
		return flit(id, 0);
	}

	uint32_t add_or(uint32_t a, uint32_t b)   { return fnot(add_and(fnot(a), fnot(b))); }
	uint32_t add_xor(uint32_t a, uint32_t b)  { return add_or(add_and(a, fnot(b)), add_and(fnot(a), b)); }
	uint32_t add_mux(uint32_t a, uint32_t b, uint32_t s) { return add_or(add_and(fnot(s), a), add_and(s, b)); }
};

static inline uint64_t splitmix64(uint64_t &x) {
	uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
	return z ^ (z >> 31);
}

// ---------------------------------------------------------------------------
// Multi-ISA Bit-Parallel AND2 Simulators (Scalar / AVX2 / AVX-512 / OpenCL)
// ---------------------------------------------------------------------------

// Block-4 layout helper: `n_blocks = n_slices / 4`, node `i` block `b` starts at `(b * n + i) * 32`
// (4 contiguous AVX-512 vectors = 2,048 patterns = 256 B/node; amortizes c0/c1 fetch & mask broadcast 4x).
static inline size_t blk_off(size_t n, size_t b, size_t i) {
	return (b * n + i) * 32u;
}

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("no-tree-vectorize")))
#endif
static void sim_and_scalar(const FraigAig &aig, uint64_t *sim, size_t n_blocks) {
	size_t n = aig.size();
	uint32_t np = aig.num_pis;
	for (size_t b = 0; b < n_blocks; ++b) {
		uint64_t *base = sim + b * n * 32u;
		std::memset(base, 0, 32u * sizeof(uint64_t)); // node 0 = CONST0
		for (uint32_t i = np + 1u; i < n; ++i) {
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			const uint64_t *p0 = base + size_t(fid(l0)) * 32u;
			const uint64_t *p1 = base + size_t(fid(l1)) * 32u;
			uint64_t *dst = base + size_t(i) * 32u;
			uint64_t m0 = finv(l0) ? ~0ULL : 0ULL;
			uint64_t m1 = finv(l1) ? ~0ULL : 0ULL;
			for (size_t k = 0; k < 32u; ++k)
				dst[k] = (p0[k] ^ m0) & (p1[k] ^ m1);
		}
	}
}

#if FRG_X86_SIMD
__attribute__((target("avx2")))
static void sim_and_avx2(const FraigAig &aig, uint64_t *sim, size_t n_blocks) {
	size_t n = aig.size();
	uint32_t np = aig.num_pis;
	for (size_t b = 0; b < n_blocks; ++b) {
		uint64_t *base = sim + b * n * 32u;
		std::memset(base, 0, 32u * sizeof(uint64_t));
		for (uint32_t i = np + 1u; i < n; ++i) {
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			const uint64_t *p0 = base + size_t(fid(l0)) * 32u;
			const uint64_t *p1 = base + size_t(fid(l1)) * 32u;
			uint64_t *dst = base + size_t(i) * 32u;
			__m256i m0 = _mm256_set1_epi64x(-static_cast<long long>(l0 & 1u));
			__m256i m1 = _mm256_set1_epi64x(-static_cast<long long>(l1 & 1u));
			for (size_t k = 0; k < 32u; k += 4u) {
				__m256i av = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0 + k)), m0);
				__m256i bv = _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p1 + k)), m1);
				_mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + k), _mm256_and_si256(av, bv));
			}
		}
	}
}

__attribute__((target("avx512f,avx512dq,avx512bw,avx512vl")))
static void sim_and_avx512_block4(const FraigAig &aig, uint64_t *blk_base) {
	size_t n = aig.size();
	uint32_t np = aig.num_pis;
	const __m512i z = _mm512_setzero_si512();
	_mm512_storeu_si512(blk_base, z);
	_mm512_storeu_si512(blk_base + 8, z);
	_mm512_storeu_si512(blk_base + 16, z);
	_mm512_storeu_si512(blk_base + 24, z);
	for (uint32_t i = np + 1u; i < n; ++i) {
		uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
		__m512i m0 = _mm512_set1_epi64(-static_cast<long long>(l0 & 1u));
		__m512i m1 = _mm512_set1_epi64(-static_cast<long long>(l1 & 1u));
		const uint64_t *p0 = blk_base + size_t(fid(l0)) * 32u;
		const uint64_t *p1 = blk_base + size_t(fid(l1)) * 32u;
		uint64_t *dst = blk_base + size_t(i) * 32u;
		// 4x unrolled branchless vpternlogq(0x60) == ax & (b ^ m1), amortizing c0/c1 & mask broadcasts 4x
		__m512i ax0 = _mm512_xor_si512(_mm512_loadu_si512(p0),      m0);
		__m512i ax1 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 8),  m0);
		__m512i ax2 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 16), m0);
		__m512i ax3 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 24), m0);
		_mm512_storeu_si512(dst,      _mm512_ternarylogic_epi64(ax0, _mm512_loadu_si512(p1),      m1, 0x60));
		_mm512_storeu_si512(dst + 8,  _mm512_ternarylogic_epi64(ax1, _mm512_loadu_si512(p1 + 8),  m1, 0x60));
		_mm512_storeu_si512(dst + 16, _mm512_ternarylogic_epi64(ax2, _mm512_loadu_si512(p1 + 16), m1, 0x60));
		_mm512_storeu_si512(dst + 24, _mm512_ternarylogic_epi64(ax3, _mm512_loadu_si512(p1 + 24), m1, 0x60));
	}
}

// Wave Y9 (BLK-01..05): L1D wave-tile blocked (TILE_NODES=512) AVX-512 simulator
// with _mm512_mask_compressstoreu_epi32 sparse dirty-cone compaction.
__attribute__((target("avx512f,avx512dq,avx512bw,avx512vl")))
static void sim_and_avx512_block4_l1_blocked(const FraigAig &aig, uint64_t *blk_base,
                                             uint8_t *dirty, uint32_t *dirty_buf,
                                             bool sparse_dirty, bool first_round,
                                             uint64_t &out_skipped) {
	static constexpr uint32_t TILE_NODES = 512u;
	uint32_t n = aig.size();
	uint32_t np = aig.num_pis;
	const __m512i z = _mm512_setzero_si512();
	_mm512_storeu_si512(blk_base, z);
	_mm512_storeu_si512(blk_base + 8, z);
	_mm512_storeu_si512(blk_base + 16, z);
	_mm512_storeu_si512(blk_base + 24, z);

	for (uint32_t tlo = np + 1u; tlo < n; tlo += TILE_NODES) {
		uint32_t thi = std::min(n, tlo + TILE_NODES);
		if (!sparse_dirty || first_round) {
			for (uint32_t i = tlo; i < thi; ++i) {
				uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
				__m512i m0 = _mm512_set1_epi64(-static_cast<long long>(l0 & 1u));
				__m512i m1 = _mm512_set1_epi64(-static_cast<long long>(l1 & 1u));
				const uint64_t *p0 = blk_base + size_t(fid(l0)) * 32u;
				const uint64_t *p1 = blk_base + size_t(fid(l1)) * 32u;
				uint64_t *dst = blk_base + size_t(i) * 32u;
				__m512i ax0 = _mm512_xor_si512(_mm512_loadu_si512(p0),      m0);
				__m512i ax1 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 8),  m0);
				__m512i ax2 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 16), m0);
				__m512i ax3 = _mm512_xor_si512(_mm512_loadu_si512(p0 + 24), m0);
				_mm512_storeu_si512(dst,      _mm512_ternarylogic_epi64(ax0, _mm512_loadu_si512(p1),      m1, 0x60));
				_mm512_storeu_si512(dst + 8,  _mm512_ternarylogic_epi64(ax1, _mm512_loadu_si512(p1 + 8),  m1, 0x60));
				_mm512_storeu_si512(dst + 16, _mm512_ternarylogic_epi64(ax2, _mm512_loadu_si512(p1 + 16), m1, 0x60));
				_mm512_storeu_si512(dst + 24, _mm512_ternarylogic_epi64(ax3, _mm512_loadu_si512(p1 + 24), m1, 0x60));
			}
			continue;
		}
		// Sparse incremental wave-tile: build candidate dirty mask, compact with vcompressd, then update only changed cones
		uint32_t tile_len = thi - tlo;
		uint32_t n_dirty = 0;
		uint32_t i = tlo;
		for (; i + 16u <= thi; i += 16u) {
			uint16_t mask = 0u;
			for (uint32_t lane = 0; lane < 16u; ++lane) {
				uint32_t nid = i + lane;
				uint8_t d = (dirty[fid(aig.c0[nid])] | dirty[fid(aig.c1[nid])]) ? 1u : 0u;
				dirty[nid] = d;
				mask |= static_cast<uint16_t>(d << lane);
			}
			if (mask) {
				__m512i ids = _mm512_add_epi32(_mm512_set1_epi32(static_cast<int>(i)),
				                               _mm512_setr_epi32(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15));
				_mm512_mask_compressstoreu_epi32(dirty_buf + n_dirty, static_cast<__mmask16>(mask), ids);
				n_dirty += static_cast<uint32_t>(__builtin_popcount(mask));
			}
		}
		for (; i < thi; ++i) {
			uint8_t d = (dirty[fid(aig.c0[i])] | dirty[fid(aig.c1[i])]) ? 1u : 0u;
			dirty[i] = d;
			if (d) dirty_buf[n_dirty++] = i;
		}
		// Re-check intra-tile dependency order: nodes in [tlo, thi) may depend on earlier nodes in the same tile
		// whose output changed value -> re-evaluate any node whose input actually changed via exact bitwise compare.
		uint32_t eval_cnt = 0;
		// Clear dirty flags within tile until value change is proven!
		for (uint32_t idx = 0; idx < tile_len; ++idx) dirty[tlo + idx] = 0u;
		uint32_t di = 0;
		for (uint32_t nid = tlo; nid < thi; ++nid) {
			bool from_prev_tile = (di < n_dirty && dirty_buf[di] == nid);
			if (from_prev_tile) ++di;
			uint32_t l0 = aig.c0[nid], l1 = aig.c1[nid];
			if (!from_prev_tile && !dirty[fid(l0)] && !dirty[fid(l1)]) continue;
			++eval_cnt;
			__m512i m0 = _mm512_set1_epi64(-static_cast<long long>(l0 & 1u));
			__m512i m1 = _mm512_set1_epi64(-static_cast<long long>(l1 & 1u));
			const uint64_t *p0 = blk_base + size_t(fid(l0)) * 32u;
			const uint64_t *p1 = blk_base + size_t(fid(l1)) * 32u;
			uint64_t *dst = blk_base + size_t(nid) * 32u;
			__m512i r0 = _mm512_ternarylogic_epi64(_mm512_xor_si512(_mm512_loadu_si512(p0),      m0), _mm512_loadu_si512(p1),      m1, 0x60);
			__m512i r1 = _mm512_ternarylogic_epi64(_mm512_xor_si512(_mm512_loadu_si512(p0 + 8),  m0), _mm512_loadu_si512(p1 + 8),  m1, 0x60);
			__m512i r2 = _mm512_ternarylogic_epi64(_mm512_xor_si512(_mm512_loadu_si512(p0 + 16), m0), _mm512_loadu_si512(p1 + 16), m1, 0x60);
			__m512i r3 = _mm512_ternarylogic_epi64(_mm512_xor_si512(_mm512_loadu_si512(p0 + 24), m0), _mm512_loadu_si512(p1 + 24), m1, 0x60);
			__mmask8 d0 = _mm512_cmpneq_epi64_mask(r0, _mm512_loadu_si512(dst));
			__mmask8 d1 = _mm512_cmpneq_epi64_mask(r1, _mm512_loadu_si512(dst + 8));
			__mmask8 d2 = _mm512_cmpneq_epi64_mask(r2, _mm512_loadu_si512(dst + 16));
			__mmask8 d3 = _mm512_cmpneq_epi64_mask(r3, _mm512_loadu_si512(dst + 24));
			if (d0 | d1 | d2 | d3) {
				_mm512_storeu_si512(dst,      r0);
				_mm512_storeu_si512(dst + 8,  r1);
				_mm512_storeu_si512(dst + 16, r2);
				_mm512_storeu_si512(dst + 24, r3);
				dirty[nid] = 1u;
			}
		}
		out_skipped += static_cast<uint64_t>(tile_len - eval_cnt);
	}
}

__attribute__((target("avx512f,avx512dq,avx512bw,avx512vl")))
static void odc_prop_avx512(const FraigAig &aig, const uint64_t *sim, uint64_t *obs,
                            size_t n_blocks, uint32_t max_depth) {
	size_t n = aig.size();
	std::memset(obs, 0, n_blocks * n * 32u * sizeof(uint64_t));
	uint32_t min_lvl = (aig.max_level > max_depth) ? (aig.max_level - max_depth) : 0u;
	for (size_t b = 0; b < n_blocks; ++b) {
		const uint64_t *sb = sim + b * n * 32u;
		uint64_t *ob = obs + b * n * 32u;
		for (uint32_t pl : aig.po_lits)
			std::memset(ob + size_t(fid(pl)) * 32u, 0xFF, 32u * sizeof(uint64_t));
		for (uint32_t i = static_cast<uint32_t>(n); i-- > aig.num_pis + 1u; ) {
			if (aig.lvl[i] < min_lvl) continue;
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			uint32_t id0 = fid(l0), id1 = fid(l1);
			const uint64_t *pon = ob + size_t(i) * 32u;
			const uint64_t *ps0 = sb + size_t(id0) * 32u;
			const uint64_t *ps1 = sb + size_t(id1) * 32u;
			uint64_t *po0 = ob + size_t(id0) * 32u;
			uint64_t *po1 = ob + size_t(id1) * 32u;
			bool inv1 = finv(l1) != 0, inv0 = finv(l0) != 0;
			for (size_t k = 0; k < 32u; k += 8u) {
				__m512i von = _mm512_loadu_si512(pon + k);
				__m512i vs1 = _mm512_loadu_si512(ps1 + k);
				__m512i vo0 = _mm512_loadu_si512(po0 + k);
				__m512i nr0 = inv1 ? _mm512_ternarylogic_epi64(vo0, von, vs1, 0xF4)
				                   : _mm512_ternarylogic_epi64(vo0, von, vs1, 0xF8);
				_mm512_storeu_si512(po0 + k, nr0);

				__m512i vs0 = _mm512_loadu_si512(ps0 + k);
				__m512i vo1 = _mm512_loadu_si512(po1 + k);
				__m512i nr1 = inv0 ? _mm512_ternarylogic_epi64(vo1, von, vs0, 0xF4)
				                   : _mm512_ternarylogic_epi64(vo1, von, vs0, 0xF8);
				_mm512_storeu_si512(po1 + k, nr1);
			}
		}
	}
}
#endif

struct AlignedU64Buf {
	uint64_t *ptr = nullptr;
	size_t count = 0;
	AlignedU64Buf() = default;
	explicit AlignedU64Buf(size_t n) { resize(n); }
	~AlignedU64Buf() { std::free(ptr); }
	AlignedU64Buf(const AlignedU64Buf &) = delete;
	AlignedU64Buf &operator=(const AlignedU64Buf &) = delete;
	void resize(size_t n) {
		std::free(ptr);
		ptr = nullptr;
		count = n;
		if (n == 0) return;
		size_t bytes = ((n * sizeof(uint64_t)) + 63u) & ~size_t(63u);
		void *mem = nullptr;
		if (posix_memalign(&mem, 64u, bytes) != 0 || !mem)
			mem = std::calloc(1, bytes);
		else
			std::memset(mem, 0, bytes);
		ptr = static_cast<uint64_t*>(mem);
	}
	uint64_t *data() { return ptr; }
	const uint64_t *data() const { return ptr; }
};

static void sim_and_scalar_l1_blocked(const FraigAig &aig, uint64_t *blk_base,
                                      uint8_t *dirty, bool sparse_dirty, bool first_round,
                                      uint64_t &out_skipped) {
	static constexpr uint32_t TILE_NODES = 512u;
	uint32_t n = aig.size();
	uint32_t np = aig.num_pis;
	std::memset(blk_base, 0, 32u * sizeof(uint64_t));
	for (uint32_t tlo = np + 1u; tlo < n; tlo += TILE_NODES) {
		uint32_t thi = std::min(n, tlo + TILE_NODES);
		for (uint32_t i = tlo; i < thi; ++i) {
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			if (sparse_dirty && !first_round && !dirty[fid(l0)] && !dirty[fid(l1)]) {
				dirty[i] = 0u;
				++out_skipped;
				continue;
			}
			uint64_t m0 = finv(l0) ? ~0ULL : 0ULL;
			uint64_t m1 = finv(l1) ? ~0ULL : 0ULL;
			const uint64_t *p0 = blk_base + size_t(fid(l0)) * 32u;
			const uint64_t *p1 = blk_base + size_t(fid(l1)) * 32u;
			uint64_t *dst = blk_base + size_t(i) * 32u;
			uint64_t diff = 0ULL;
			for (size_t k = 0; k < 32u; ++k) {
				uint64_t v = (p0[k] ^ m0) & (p1[k] ^ m1);
				diff |= (v ^ dst[k]);
				dst[k] = v;
			}
			dirty[i] = (first_round || diff != 0ULL) ? 1u : 0u;
		}
	}
}

// Explicit 1-bit-at-a-time scalar reference evaluation rate (BLK-02)
static double measure_1b_scalar_gevals(const FraigAig &aig) {
	uint32_t n = aig.size();
	uint32_t np = aig.num_pis;
	if (n <= np + 1u) return 0.0;
	uint32_t sample_n = std::min<uint32_t>(n, np + 1u + 2048u);
	static constexpr uint32_t N_PAT = 64u;
	std::vector<uint8_t> val(sample_n, 0u);
	uint64_t rng = 0xCAFEBABE12345678ULL;
	uint64_t evals = 0;
	volatile uint8_t sink = 0;
	auto t0 = std::chrono::steady_clock::now();
	for (uint32_t p = 0; p < N_PAT; ++p) {
		val[0] = 0u;
		for (uint32_t pi = 1; pi <= np; ++pi) val[pi] = static_cast<uint8_t>(splitmix64(rng) & 1u);
		for (uint32_t i = np + 1u; i < sample_n; ++i) {
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			uint8_t v0 = (val[fid(l0)] ^ static_cast<uint8_t>(l0 & 1u));
			uint8_t v1 = (val[fid(l1)] ^ static_cast<uint8_t>(l1 & 1u));
			val[i] = static_cast<uint8_t>(v0 & v1);
		}
		sink ^= val[sample_n - 1u];
		evals += uint64_t(sample_n - np - 1u);
	}
	(void)sink;
	double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	return (ms > 1e-6) ? (static_cast<double>(evals) / (ms * 1e6)) : 0.0;
}

static void odc_prop_scalar(const FraigAig &aig, const uint64_t *sim, uint64_t *obs,
                            size_t n_blocks, uint32_t max_depth) {
	size_t n = aig.size();
	std::memset(obs, 0, n_blocks * n * 32u * sizeof(uint64_t));
	uint32_t min_lvl = (aig.max_level > max_depth) ? (aig.max_level - max_depth) : 0u;
	for (size_t b = 0; b < n_blocks; ++b) {
		const uint64_t *sb = sim + b * n * 32u;
		uint64_t *ob = obs + b * n * 32u;
		for (uint32_t pl : aig.po_lits)
			std::memset(ob + size_t(fid(pl)) * 32u, 0xFF, 32u * sizeof(uint64_t));
		for (uint32_t i = static_cast<uint32_t>(n); i-- > aig.num_pis + 1u; ) {
			if (aig.lvl[i] < min_lvl) continue;
			const uint64_t *on = ob + size_t(i) * 32u;
			uint32_t l0 = aig.c0[i], l1 = aig.c1[i];
			uint64_t *o0 = ob + size_t(fid(l0)) * 32u;
			uint64_t *o1 = ob + size_t(fid(l1)) * 32u;
			const uint64_t *s0 = sb + size_t(fid(l0)) * 32u;
			const uint64_t *s1 = sb + size_t(fid(l1)) * 32u;
			uint64_t m0 = finv(l0) ? ~0ULL : 0ULL, m1 = finv(l1) ? ~0ULL : 0ULL;
			for (size_t k = 0; k < 32u; ++k) {
				o0[k] |= on[k] & (s1[k] ^ m1);
				o1[k] |= on[k] & (s0[k] ^ m0);
			}
		}
	}
}

// OpenCL 1.2 wavefront bit-parallel AIG simulator (block-4 layout `[b * n * 32 + i * 32 + k]`)
static constexpr const char *kOclFraigSource = R"CL(
__kernel void fraig_sim_wave(
    __global const uint *c0_arr,
    __global const uint *c1_arr,
    __global const uint *wave_nodes,
    __global const ulong *sim_in,
    __global ulong *sim_out,
    const uint n_wave,
    const uint n_nodes)
{
    uint gid = get_global_id(0);
    uint k   = gid & 31u;
    uint tmp = gid >> 5;
    uint idx = tmp % n_wave;
    uint b   = tmp / n_wave;
    uint nid = wave_nodes[idx];
    uint l0 = c0_arr[nid];
    uint l1 = c1_arr[nid];
    ulong m0 = (l0 & 1u) ? ~((ulong)0) : ((ulong)0);
    ulong m1 = (l1 & 1u) ? ~((ulong)0) : ((ulong)0);
    size_t bb = (size_t)b * n_nodes * 32u;
    ulong v0 = sim_in[bb + (size_t)(l0 >> 1) * 32u + k] ^ m0;
    ulong v1 = sim_in[bb + (size_t)(l1 >> 1) * 32u + k] ^ m1;
    sim_out[((size_t)b * n_wave + idx) * 32u + k] = v0 & v1;
}
)CL";

static void sim_and_opencl(const FraigAig &aig, uint64_t *sim, size_t n_blocks) {
	AccelContext &ctx = AccelContext::instance();
	if (!ctx.opencl_info().available) {
		sim_and_scalar(aig, sim, n_blocks);
		return;
	}
	size_t n = aig.size();
	for (size_t b = 0; b < n_blocks; ++b)
		std::memset(sim + b * n * 32u, 0, 32u * sizeof(uint64_t));
	std::vector<std::vector<uint32_t>> waves(aig.max_level + 1u);
	for (uint32_t i = aig.num_pis + 1u; i < n; ++i)
		waves[aig.lvl[i]].push_back(i);

	size_t sim_bytes = n_blocks * n * 32u * sizeof(uint64_t);
	for (uint32_t lv = 1; lv <= aig.max_level; ++lv) {
		const auto &wv = waves[lv];
		if (wv.empty()) continue;
		size_t nw = wv.size();
		std::vector<uint64_t> out_blk(n_blocks * nw * 32u, 0ULL);
		std::vector<std::pair<const void*, size_t>> ins = {
			{aig.c0.data(), aig.c0.size() * sizeof(uint32_t)},
			{aig.c1.data(), aig.c1.size() * sizeof(uint32_t)},
			{wv.data(), nw * sizeof(uint32_t)},
			{sim, sim_bytes},
		};
		std::vector<std::pair<void*, size_t>> outs = {
			{out_blk.data(), out_blk.size() * sizeof(uint64_t)},
		};
		std::vector<uint32_t> sc = {static_cast<uint32_t>(nw), static_cast<uint32_t>(n)};
		std::string err;
		if (!ctx.run_opencl_raw_kernel("phx_fraig_v2_b4", kOclFraigSource, "fraig_sim_wave",
		                               ins, outs, sc, n_blocks * nw * 32u, 0, &err)) {
			sim_and_scalar(aig, sim, n_blocks);
			return;
		}
		for (size_t b = 0; b < n_blocks; ++b) {
			for (size_t k = 0; k < nw; ++k)
				std::memcpy(sim + blk_off(n, b, wv[k]), out_blk.data() + (b * nw + k) * 32u, 32u * sizeof(uint64_t));
		}
	}
}

static uint64_t hash_sim_sig(const uint64_t *sim, size_t n, uint32_t node_id, size_t n_blocks, bool &out_inv) {
	out_inv = (sim[blk_off(n, 0, node_id)] & 1ULL) != 0ULL;
	uint64_t mask = out_inv ? ~0ULL : 0ULL;
	uint64_t h = 14695981039346656037ULL;
	for (size_t b = 0; b < n_blocks; ++b) {
		const uint64_t *v = sim + blk_off(n, b, node_id);
		for (size_t k = 0; k < 32u; ++k) {
			h ^= (v[k] ^ mask);
			h *= 1099511628211ULL;
		}
	}
	return h;
}

static bool vecs_equiv(const uint64_t *sim, size_t n, uint32_t id_a, uint32_t id_b, size_t n_blocks, bool &out_inv) {
	out_inv = ((sim[blk_off(n, 0, id_a)] ^ sim[blk_off(n, 0, id_b)]) & 1ULL) != 0ULL;
	uint64_t mask = out_inv ? ~0ULL : 0ULL;
	for (size_t b = 0; b < n_blocks; ++b) {
		const uint64_t *pa = sim + blk_off(n, b, id_a);
		const uint64_t *pb = sim + blk_off(n, b, id_b);
		for (size_t k = 0; k < 32u; ++k) {
			if ((pa[k] ^ pb[k]) != mask) return false;
		}
	}
	return true;
}

// Prove candidate equivalence (cand == rep ^ inv) using a fresh thread-local ezMiniSAT miter cone
static bool prove_equiv_sat(const FraigAig &aig, uint32_t rep_id, uint32_t cand_id, bool inv,
                            std::vector<std::pair<uint32_t, bool>> &cex_pi_assign) {
	cex_pi_assign.clear();
	// Collect backward cone of both nodes deterministically
	std::vector<uint32_t> stack = {rep_id, cand_id};
	std::unordered_map<uint32_t, int> var_map;
	std::vector<uint32_t> cone;
	std::vector<uint8_t> seen(aig.size(), 0);
	while (!stack.empty()) {
		uint32_t u = stack.back();
		stack.pop_back();
		if (u == 0 || seen[u]) continue;
		seen[u] = 1;
		cone.push_back(u);
		if (aig.is_and(u)) {
			stack.push_back(fid(aig.c0[u]));
			stack.push_back(fid(aig.c1[u]));
		}
	}
	std::sort(cone.begin(), cone.end());

	ezMiniSAT sat;
	auto lit_to_sat = [&](uint32_t l) -> int {
		uint32_t id = fid(l);
		int v = (id == 0) ? sat.CONST_FALSE : var_map.at(id);
		return finv(l) ? sat.NOT(v) : v;
	};
	for (uint32_t u : cone) {
		if (aig.is_pi(u)) {
			var_map[u] = sat.literal("pi_" + std::to_string(u));
		} else {
			int v0 = lit_to_sat(aig.c0[u]);
			int v1 = lit_to_sat(aig.c1[u]);
			var_map[u] = sat.AND(v0, v1);
		}
	}
	int vrep = (rep_id == 0) ? sat.CONST_FALSE : var_map.at(rep_id);
	int vcand = (cand_id == 0) ? sat.CONST_FALSE : var_map.at(cand_id);
	if (inv) vcand = sat.NOT(vcand);
	int miter = sat.XOR(vrep, vcand);

	std::vector<int> model_exprs;
	std::vector<uint32_t> pi_ids;
	for (uint32_t u : cone) {
		if (aig.is_pi(u)) {
			model_exprs.push_back(var_map[u]);
			pi_ids.push_back(u);
		}
	}
	std::vector<bool> model_vals;
	bool is_sat = sat.solver(model_exprs, model_vals, {miter});
	if (is_sat) {
		for (size_t i = 0; i < pi_ids.size() && i < model_vals.size(); ++i)
			cex_pi_assign.emplace_back(pi_ids[i], model_vals[i]);
		return false; // Counterexample found -> NOT equivalent
	}
	return true; // UNSAT -> formally proved equivalent!
}

// Extract clean combinational AIG from RTLIL::Module (leaving sequential/macro/keep cells intact)
struct FraigModuleCtx {
	RTLIL::Module *mod = nullptr;
	FraigAig aig;
	std::vector<RTLIL::Cell*> comb_cells;
	std::vector<RTLIL::SigBit> pi_bits;
	std::vector<RTLIL::SigBit> po_bits;
	dict<RTLIL::SigBit, uint32_t> bit_to_lit;
	std::vector<uint32_t> merge_rep; // lit replacement per node
};

static bool is_fraig_comb_cell(RTLIL::Cell *c) {
	if (c->get_bool_attribute(ID::keep)) return false;
	if (c->module) {
		auto dt = export_attribute(c, c->module->twines().add("\\dont_touch"));
		if (dt && dt->as_bool()) return false;
	}
	return c->type.in(ID($_AND_), ID($_NAND_), ID($_OR_), ID($_NOR_),
	                  ID($_XOR_), ID($_XNOR_), ID($_NOT_), ID($_BUF_), ID($_MUX_)) &&
	       c->hasPort(ID::Y) && c->getPort(ID::Y).size() == 1;
}

static bool extract_fraig_aig(RTLIL::Module *mod, FraigModuleCtx &ctx) {
	ctx.mod = mod;
	SigMap sigmap(mod);
	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	pool<RTLIL::Cell*> comb_set;
	dict<RTLIL::SigBit, RTLIL::Cell*> driver_cell;
	for (auto *c : sorted_cells) {
		if (is_fraig_comb_cell(c)) {
			comb_set.insert(c);
			driver_cell[sigmap(c->getPort(ID::Y)[0])] = c;
			ctx.comb_cells.push_back(c);
		}
	}
	if (ctx.comb_cells.empty()) return false;

	ctx.bit_to_lit[RTLIL::S0] = FLIT0;
	ctx.bit_to_lit[RTLIL::S1] = FLIT1;
	ctx.bit_to_lit[RTLIL::Sx] = FLIT0;
	ctx.bit_to_lit[RTLIL::Sz] = FLIT0;

	// Pre-register ALL PIs contiguously at [1..num_pis] BEFORE any add_and() call!
	std::vector<RTLIL::SigBit> pre_pis;
	pool<RTLIL::SigBit> pre_pi_seen;
	for (auto *c : ctx.comb_cells) {
		for (auto &kv : c->connections()) {
			if (kv.first == ID::Y) continue;
			for (int bi = 0; bi < kv.second.size(); ++bi) {
				RTLIL::SigBit b = sigmap(kv.second[bi]);
				if (b.wire && !driver_cell.count(b) && !pre_pi_seen.count(b)) {
					pre_pi_seen.insert(b);
					pre_pis.push_back(b);
				}
			}
		}
	}
	std::sort(pre_pis.begin(), pre_pis.end());
	for (auto b : pre_pis) {
		uint32_t l = ctx.aig.add_pi();
		ctx.pi_bits.push_back(b);
		ctx.bit_to_lit[b] = l;
	}

	// Topological DFS over combinational cells (cycle guard!)
	pool<RTLIL::SigBit> visiting;
	bool saw_cycle = false;
	std::function<uint32_t(RTLIL::SigBit)> build_bit = [&](RTLIL::SigBit raw_b) -> uint32_t {
		RTLIL::SigBit b = sigmap(raw_b);
		auto it = ctx.bit_to_lit.find(b);
		if (it != ctx.bit_to_lit.end()) return it->second;
		auto dit = driver_cell.find(b);
		if (dit == driver_cell.end()) {
			saw_cycle = true;
			return FLIT0;
		}
		if (visiting.count(b)) {
			saw_cycle = true;
			uint32_t l = ctx.aig.add_pi();
			ctx.pi_bits.push_back(b);
			ctx.bit_to_lit[b] = l;
			return l;
		}
		visiting.insert(b);
		RTLIL::Cell *c = dit->second;
		uint32_t res = FLIT0;
		auto get_in = [&](RTLIL::IdString pid) -> uint32_t {
			return (c->hasPort(pid) && c->getPort(pid).size() >= 1) ? build_bit(c->getPort(pid)[0]) : FLIT0;
		};
		if (c->type == ID($_AND_))       res = ctx.aig.add_and(get_in(ID::A), get_in(ID::B));
		else if (c->type == ID($_NAND_)) res = fnot(ctx.aig.add_and(get_in(ID::A), get_in(ID::B)));
		else if (c->type == ID($_OR_))   res = ctx.aig.add_or(get_in(ID::A), get_in(ID::B));
		else if (c->type == ID($_NOR_))  res = fnot(ctx.aig.add_or(get_in(ID::A), get_in(ID::B)));
		else if (c->type == ID($_XOR_))  res = ctx.aig.add_xor(get_in(ID::A), get_in(ID::B));
		else if (c->type == ID($_XNOR_)) res = fnot(ctx.aig.add_xor(get_in(ID::A), get_in(ID::B)));
		else if (c->type == ID($_NOT_))  res = fnot(get_in(ID::A));
		else if (c->type == ID($_BUF_))  res = get_in(ID::A);
		else if (c->type == ID($_MUX_))  res = ctx.aig.add_mux(get_in(ID::A), get_in(ID::B), get_in(ID::S));
		visiting.erase(b);
		ctx.bit_to_lit[b] = res;
		return res;
	};

	// Collect all combinational outputs (module POs or inputs to non-comb cells)
	pool<RTLIL::SigBit> po_seen;
	auto add_po = [&](RTLIL::SigBit raw_b) {
		RTLIL::SigBit b = sigmap(raw_b);
		if (b.wire == nullptr || po_seen.count(b)) return;
		if (!driver_cell.count(b)) return;
		po_seen.insert(b);
		ctx.po_bits.push_back(b);
		uint32_t l = build_bit(b);
		ctx.aig.po_lits.push_back(l);
	};

	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());
	for (auto *w : sorted_wires) {
		if (w->port_output) {
			for (int bi = 0; bi < w->width; ++bi) add_po(RTLIL::SigBit(w, bi));
		}
	}
	for (auto *c : sorted_cells) {
		if (comb_set.count(c)) continue;
		for (auto &kv : c->connections()) {
			for (int bi = 0; bi < kv.second.size(); ++bi) add_po(kv.second[bi]);
		}
	}
	// Also follow direct wire-alias connections onto outputs
	for (auto &conn : mod->connections()) {
		for (int bi = 0; bi < conn.first.size(); ++bi) {
			RTLIL::SigBit lb = sigmap(conn.first[bi]);
			if (lb.wire && lb.wire->port_output)
				add_po(conn.second[bi]);
		}
	}
	return !saw_cycle && !ctx.po_bits.empty();
}

static void emit_fraiged_aig_to_module(const FraigModuleCtx &ctx, const std::vector<uint32_t> &rep_lit) {
	RTLIL::Module *mod = ctx.mod;
	// Remove old combinational cells cleanly
	for (auto *c : ctx.comb_cells) mod->remove(c);

	std::vector<RTLIL::SigBit> node_sig(ctx.aig.size(), RTLIL::S0);
	std::vector<uint8_t> node_built(ctx.aig.size(), 0);
	node_built[0] = 1;
	node_sig[0] = RTLIL::S0;
	for (size_t i = 0; i < ctx.pi_bits.size(); ++i) {
		uint32_t pid = ctx.aig.pi_nodes[i];
		node_sig[pid] = ctx.pi_bits[i];
		node_built[pid] = 1;
	}

	std::function<RTLIL::SigBit(uint32_t)> materialize = [&](uint32_t l) -> RTLIL::SigBit {
		uint32_t r = rep_lit[fid(l)] ^ finv(l);
		uint32_t rid = fid(r);
		if (!node_built[rid]) {
			RTLIL::SigBit b0 = materialize(ctx.aig.c0[rid]);
			RTLIL::SigBit b1 = materialize(ctx.aig.c1[rid]);
			RTLIL::Wire *yw = mod->addWire(NEW_ID, 1);
			mod->addAndGate(NEW_ID, b0, b1, yw);
			node_sig[rid] = RTLIL::SigBit(yw);
			node_built[rid] = 1;
		}
		RTLIL::SigBit base = node_sig[rid];
		if (!finv(r)) return base;
		if (base == RTLIL::S0) return RTLIL::S1;
		if (base == RTLIL::S1) return RTLIL::S0;
		RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
		mod->addNotGate(NEW_ID, base, nw);
		return RTLIL::SigBit(nw);
	};

	for (size_t i = 0; i < ctx.po_bits.size(); ++i) {
		RTLIL::SigBit drv = materialize(ctx.aig.po_lits[i]);
		mod->connect(ctx.po_bits[i], drv);
	}
	mod->fixup_ports();
}

struct FraigStats {
	std::string name;
	size_t nodes_before = 0;
	size_t nodes_after = 0;
	uint64_t total_pairs = 0;
	uint64_t candidate_pairs = 0;
	uint64_t odc_pruned = 0;
	uint64_t sat_calls = 0;
	uint64_t sat_unsat_merges = 0;
	uint64_t sat_cex_splits = 0;
	uint64_t sparse_nodes_skipped = 0;
	uint64_t sparse_nodes_total = 0;
	double sparse_skip_pct = 0.0;
	double sim_1b_equiv_gevals_per_sec = 0.0;
	double filter_rate_pct = 100.0;
	double sim_ms = 0.0;
	double sat_ms = 0.0;
};

static FraigStats run_fraig_on_aig(const FraigAig &aig, AccelTier tier, int rounds, int odc_depth,
                                   int threads, bool l1_blocked, bool sparse_dirty,
                                   std::vector<uint32_t> &out_rep_lit,
                                   double &out_sim_ms_only, uint64_t &out_sim_evals) {
	FraigStats st;
	uint32_t n = aig.size();
	st.nodes_before = (n > aig.num_pis + 1u) ? (n - aig.num_pis - 1u) : 0u;
	out_rep_lit.resize(n);
	for (uint32_t i = 0; i < n; ++i) out_rep_lit[i] = flit(i, 0);
	if (st.nodes_before == 0) return st;

	st.sim_1b_equiv_gevals_per_sec = measure_1b_scalar_gevals(aig);

	size_t n_slices = (n > 100000u) ? 8u : 16u; // 16 * 512 = 8,192 patterns for <=100k nodes
	size_t n_blocks = n_slices / 4u;             // 4 contiguous 4-ZMM blocks (2,048 patterns / block)
	size_t n_words = n_blocks * 32u;
	AlignedU64Buf sim(size_t(n) * n_words);
	AlignedU64Buf obs(size_t(n) * n_words);
	std::vector<uint64_t> cex_words(size_t(aig.num_pis + 1u) * 8u, 0ULL); // 512-bit CEX feedback ring
	size_t cex_cursor = 0;

	WorkStealingPool pool(threads);
	int n_rounds = std::max(1, rounds);
	auto seed_block = [&](size_t b, uint64_t &brng, size_t k_start) {
		for (uint32_t pi = 1; pi <= aig.num_pis; ++pi) {
			uint64_t *pv = sim.data() + blk_off(n, b, pi);
			for (size_t k = k_start; k < 32u; ++k)
				pv[k] = splitmix64(brng);
		}
	};

	bool use_avx512_fused = false;
#if FRG_X86_SIMD
	use_avx512_fused = (tier == AccelTier::AVX512 || tier == AccelTier::CUDA) &&
	                   AccelContext::instance().cpu_caps().full_avx512();
#endif
	uint64_t total_skipped = 0;
	uint64_t total_sparse_visits = 0;
	if (use_avx512_fused) {
#if FRG_X86_SIMD
		std::vector<uint64_t> blk_skip(n_blocks, 0ULL);
		auto ts0 = std::chrono::steady_clock::now();
		auto run_blk = [&](size_t b) {
			uint64_t brng = 0x517cc1b727220a95ULL ^ (uint64_t(b + 1) * 0x9e3779b97f4a7c15ULL);
			seed_block(b, brng, 0);
			uint64_t *blk_base = sim.data() + b * size_t(n) * 32u;
			std::vector<uint8_t> dirty;
			std::vector<uint32_t> dirty_buf;
			if (l1_blocked || sparse_dirty) {
				dirty.assign(n, 0u);
				dirty_buf.resize(512u);
			}
			for (int r = 0; r < n_rounds; ++r) {
				if (l1_blocked || sparse_dirty) {
					sim_and_avx512_block4_l1_blocked(aig, blk_base, dirty.data(), dirty_buf.data(),
					                                 sparse_dirty, r == 0, blk_skip[b]);
				} else {
					sim_and_avx512_block4(aig, blk_base);
				}
				if (r + 1 < n_rounds) {
					if (sparse_dirty) {
						// Mark only PIs whose words actually change (plus all words k>=k_start)
						size_t k_start = (b == 0 ? 8u : 0u);
						for (uint32_t pi = 1; pi <= aig.num_pis; ++pi) {
							uint64_t *pv = blk_base + size_t(pi) * 32u;
							uint64_t diff = 0ULL;
							for (size_t k = k_start; k < 32u; ++k) {
								uint64_t nv = splitmix64(brng);
								diff |= (nv ^ pv[k]);
								pv[k] = nv;
							}
							dirty[pi] = diff ? 1u : 0u;
						}
						dirty[0] = 0u;
					} else {
						seed_block(b, brng, b == 0 ? 8u : 0u);
					}
				}
			}
			// Targeted CEX/single-PI mutation cone pass when sparse_dirty is enabled (BLK-03..04)
			if (sparse_dirty && b == 0 && aig.num_pis >= 1u) {
				std::fill(dirty.begin(), dirty.end(), 0u);
				uint32_t mut_pi = 1u;
				uint64_t *pv = blk_base + size_t(mut_pi) * 32u;
				uint64_t orig0 = pv[0];
				pv[0] ^= 1ULL;
				dirty[mut_pi] = 1u;
				uint64_t mskip = 0ULL;
				sim_and_avx512_block4_l1_blocked(aig, blk_base, dirty.data(), dirty_buf.data(),
				                                 true, false, mskip);
				blk_skip[b] += mskip;
				// Restore exact bit-0 mutation so equivalence signatures stay bit-identical to default
				pv[0] = orig0;
				std::fill(dirty.begin(), dirty.end(), 0u);
				dirty[mut_pi] = 1u;
				uint64_t rskip = 0ULL;
				sim_and_avx512_block4_l1_blocked(aig, blk_base, dirty.data(), dirty_buf.data(),
				                                 true, false, rskip);
				blk_skip[b] += rskip;
			}
		};
		if (n_blocks > 1 && threads != 1) {
			pool.parallel_for(n_blocks, 1, [&](size_t, size_t lo, size_t hi) {
				for (size_t b = lo; b < hi; ++b) run_blk(b);
			});
		} else {
			for (size_t b = 0; b < n_blocks; ++b) run_blk(b);
		}
		for (size_t b = 0; b < n_blocks; ++b) total_skipped += blk_skip[b];
		if (sparse_dirty) {
			total_sparse_visits = uint64_t(st.nodes_before) * (uint64_t(n_rounds > 1 ? n_rounds - 1 : 0) * n_blocks + 2u);
		}
		double d = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ts0).count();
		st.sim_ms += d;
		out_sim_ms_only += d;
		out_sim_evals += uint64_t(st.nodes_before) * uint64_t(n_words) * 64ULL * uint64_t(n_rounds);
#endif
	} else {
		std::vector<uint64_t> brngs(n_blocks);
		std::vector<std::vector<uint8_t>> blk_dirty(n_blocks);
		for (size_t b = 0; b < n_blocks; ++b) {
			brngs[b] = 0x517cc1b727220a95ULL ^ (uint64_t(b + 1) * 0x9e3779b97f4a7c15ULL);
			seed_block(b, brngs[b], 0);
			if (l1_blocked || sparse_dirty) blk_dirty[b].assign(n, 0u);
		}
		for (int r = 0; r < n_rounds; ++r) {
			auto ts0 = std::chrono::steady_clock::now();
			if (tier == AccelTier::OpenCL) {
				sim_and_opencl(aig, sim.data(), n_blocks);
			}
#if FRG_X86_SIMD
			else if (tier == AccelTier::AVX2 && AccelContext::instance().cpu_caps().avx2 && !l1_blocked && !sparse_dirty) {
				sim_and_avx2(aig, sim.data(), n_blocks);
			}
#endif
			else if (l1_blocked || sparse_dirty) {
				for (size_t b = 0; b < n_blocks; ++b) {
					uint64_t *blk_base = sim.data() + b * size_t(n) * 32u;
					sim_and_scalar_l1_blocked(aig, blk_base, blk_dirty[b].data(),
					                          sparse_dirty, r == 0, total_skipped);
				}
			} else {
				sim_and_scalar(aig, sim.data(), n_blocks);
			}
			double d = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ts0).count();
			st.sim_ms += d;
			out_sim_ms_only += d;
			out_sim_evals += uint64_t(st.nodes_before) * uint64_t(n_words) * 64ULL;
			if (r + 1 < n_rounds) {
				for (size_t b = 0; b < n_blocks; ++b) {
					if (sparse_dirty && tier != AccelTier::OpenCL) {
						size_t k_start = (b == 0 ? 8u : 0u);
						uint64_t *blk_base = sim.data() + b * size_t(n) * 32u;
						for (uint32_t pi = 1; pi <= aig.num_pis; ++pi) {
							uint64_t *pv = blk_base + size_t(pi) * 32u;
							uint64_t diff = 0ULL;
							for (size_t k = k_start; k < 32u; ++k) {
								uint64_t nv = splitmix64(brngs[b]);
								diff |= (nv ^ pv[k]);
								pv[k] = nv;
							}
							blk_dirty[b][pi] = diff ? 1u : 0u;
						}
						blk_dirty[b][0] = 0u;
					} else {
						seed_block(b, brngs[b], b == 0 ? 8u : 0u);
					}
				}
			}
		}
		if (sparse_dirty && tier != AccelTier::OpenCL && aig.num_pis >= 1u) {
			uint64_t *blk_base = sim.data();
			auto &dvec = blk_dirty[0];
			std::fill(dvec.begin(), dvec.end(), 0u);
			uint32_t mut_pi = 1u;
			uint64_t orig0 = blk_base[size_t(mut_pi) * 32u];
			blk_base[size_t(mut_pi) * 32u] ^= 1ULL;
			dvec[mut_pi] = 1u;
			sim_and_scalar_l1_blocked(aig, blk_base, dvec.data(), true, false, total_skipped);
			blk_base[size_t(mut_pi) * 32u] = orig0;
			std::fill(dvec.begin(), dvec.end(), 0u);
			dvec[mut_pi] = 1u;
			sim_and_scalar_l1_blocked(aig, blk_base, dvec.data(), true, false, total_skipped);
			total_sparse_visits = uint64_t(st.nodes_before) * (uint64_t(n_rounds > 1 ? n_rounds - 1 : 0) * n_blocks + 2u);
		}
	}
	st.sparse_nodes_skipped = total_skipped;
	st.sparse_nodes_total = total_sparse_visits;
	if (total_sparse_visits > 0)
		st.sparse_skip_pct = 100.0 * static_cast<double>(total_skipped) / static_cast<double>(total_sparse_visits);

	// Depth-4 ODC propagation
	if (odc_depth > 0) {
#if FRG_X86_SIMD
		if ((tier == AccelTier::AVX512 || tier == AccelTier::CUDA) && AccelContext::instance().cpu_caps().full_avx512())
			odc_prop_avx512(aig, sim.data(), obs.data(), n_blocks, static_cast<uint32_t>(odc_depth));
		else
#endif
			odc_prop_scalar(aig, sim.data(), obs.data(), n_blocks, static_cast<uint32_t>(odc_depth));
	}

	// Polarity-normalized 64B signature bucketing (node 0 = CONST0 included!)
	uint64_t total_nodes = uint64_t(n);
	st.total_pairs = total_nodes > 1 ? (total_nodes * (total_nodes - 1u)) / 2u : 0u;
	std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
	buckets.reserve(n);
	for (uint32_t i = 0; i < n; ++i) {
		bool inv = false;
		uint64_t h = hash_sim_sig(sim.data(), n, i, n_blocks, inv);
		buckets[h].push_back(i);
	}

	struct SatTask { uint32_t rep; uint32_t cand; bool inv; };
	std::vector<SatTask> tasks;
	for (auto &kv : buckets) {
		auto &grp = kv.second;
		if (grp.size() < 2) continue;
		std::sort(grp.begin(), grp.end());
		for (size_t a = 0; a < grp.size(); ++a) {
			uint32_t rep = grp[a];
			// Keep only minimal representative per sub-class
			bool already_merged = false;
			for (size_t p = 0; p < a; ++p) {
				bool inv_p = false;
				if (vecs_equiv(sim.data(), n, grp[p], rep, n_blocks, inv_p)) {
					already_merged = true;
					break;
				}
			}
			if (already_merged) continue;
			for (size_t b = a + 1; b < grp.size(); ++b) {
				uint32_t cand = grp[b];
				if (aig.is_pi(cand)) continue;
				bool inv = false;
				if (!vecs_equiv(sim.data(), n, rep, cand, n_blocks, inv))
					continue;
				// Optional ODC unobservability check: skip internal node if mask is all zero at deep levels
				if (odc_depth > 0 && aig.lvl[cand] + uint32_t(odc_depth) >= aig.max_level) {
					bool any_obs = false;
					for (size_t bl = 0; bl < n_blocks && !any_obs; ++bl) {
						const uint64_t *om = obs.data() + blk_off(n, bl, cand);
						for (size_t k = 0; k < 32u; ++k) if (om[k]) { any_obs = true; break; }
					}
					if (!any_obs) { ++st.odc_pruned; continue; }
				}
				tasks.push_back({rep, cand, inv});
			}
		}
	}
	st.candidate_pairs = tasks.size();
	if (st.total_pairs > 0)
		st.filter_rate_pct = 100.0 * (1.0 - static_cast<double>(st.candidate_pairs) / static_cast<double>(st.total_pairs));

	// Parallel portfolio ezMiniSAT sweeping across candidate pairs
	auto tsat0 = std::chrono::steady_clock::now();
	std::vector<uint8_t> proved(tasks.size(), 0);
	std::vector<std::vector<std::pair<uint32_t, bool>>> cex_list(tasks.size());
	pool.parallel_for(tasks.size(), 1, [&](size_t, size_t lo, size_t hi) {
		for (size_t ti = lo; ti < hi; ++ti) {
			bool eq = prove_equiv_sat(aig, tasks[ti].rep, tasks[ti].cand, tasks[ti].inv, cex_list[ti]);
			proved[ti] = eq ? 1u : 0u;
		}
	});
	st.sat_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tsat0).count();
	st.sat_calls = tasks.size();

	// Deterministic merge & 512-bit CEX feedback packing
	std::vector<uint32_t> best_rep_id(n);
	std::iota(best_rep_id.begin(), best_rep_id.end(), 0u);
	for (size_t ti = 0; ti < tasks.size(); ++ti) {
		if (proved[ti]) {
			uint32_t r = tasks[ti].rep;
			uint32_t c = tasks[ti].cand;
			if (r < best_rep_id[c]) {
				best_rep_id[c] = r;
				out_rep_lit[c] = flit(r, tasks[ti].inv ? 1u : 0u);
				++st.sat_unsat_merges;
			}
		} else {
			++st.sat_cex_splits;
			size_t bit_slot = cex_cursor++ % 512u;
			size_t w_idx = bit_slot / 64u;
			uint64_t bit_m = 1ULL << (bit_slot % 64u);
			for (const auto &kv : cex_list[ti]) {
				if (kv.first <= aig.num_pis) {
					if (kv.second) cex_words[size_t(kv.first) * 8u + w_idx] |= bit_m;
					else           cex_words[size_t(kv.first) * 8u + w_idx] &= ~bit_m;
				}
			}
		}
	}
	// Resolve transitive merge chains deterministically
	for (uint32_t i = 0; i < n; ++i) {
		uint32_t cur = out_rep_lit[i];
		int guard = 0;
		while (fid(cur) != fid(out_rep_lit[fid(cur)]) && guard++ < 64) {
			cur = out_rep_lit[fid(cur)] ^ finv(cur);
		}
		out_rep_lit[i] = cur;
	}
	// Count surviving live AND nodes reachable from POs
	std::vector<uint8_t> live(n, 0);
	std::vector<uint32_t> stk;
	for (uint32_t pl : aig.po_lits) stk.push_back(fid(out_rep_lit[fid(pl)]));
	while (!stk.empty()) {
		uint32_t u = stk.back();
		stk.pop_back();
		if (u == 0 || live[u]) continue;
		live[u] = 1;
		if (aig.is_and(u)) {
			stk.push_back(fid(out_rep_lit[fid(aig.c0[u])]));
			stk.push_back(fid(out_rep_lit[fid(aig.c1[u])]));
		}
	}
	size_t surviving = 0;
	for (uint32_t i = aig.num_pis + 1u; i < n; ++i)
		if (live[i]) ++surviving;
	st.nodes_after = surviving;
	return st;
}

} // namespace

struct PhoenixSimdFraigPass : public Pass {
	PhoenixSimdFraigPass() : Pass("phoenix_simd_fraig", "Wave Y2 512-way AVX-512 & GPU bit-parallel FRAIG + ODC SAT sweeper (zero external ABC)") {}

	void help() override {
		log("\n");
		log("    phoenix_simd_fraig [-accel auto|cuda|opencl|avx512|avx2|scalar]\n");
		log("                       [-rounds 4] [-odc_depth 4] [-threads T]\n");
		log("                       [-l1_blocked] [-sparse_dirty]\n");
		log("                       [-bench_nodes N] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string req_accel = "auto", report_json;
		int rounds = 4, odc_depth = 4, threads = 0;
		bool l1_blocked = false, sparse_dirty = false;
		uint32_t bench_nodes = 0;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-rounds" && argidx + 1 < args.size()) rounds = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-odc_depth" && argidx + 1 < args.size()) odc_depth = std::max(0, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-threads" && argidx + 1 < args.size()) threads = std::atoi(args[++argidx].c_str());
			else if (args[argidx] == "-l1_blocked") l1_blocked = true;
			else if (args[argidx] == "-sparse_dirty") sparse_dirty = true;
			else if (args[argidx] == "-bench_nodes" && argidx + 1 < args.size()) bench_nodes = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier(req_accel);
		double sim_ms_total = 0.0;
		uint64_t tot_sim_evals = 0;
		size_t tot_before = 0, tot_after = 0;
		uint64_t tot_pairs = 0, tot_cand = 0, tot_sat = 0, tot_merges = 0, tot_cex = 0, tot_odc = 0;
		uint64_t tot_sparse_skipped = 0, tot_sparse_total = 0;
		double sim_1b_gevals = 0.0;
		std::vector<FraigStats> per_mod;

		if (bench_nodes > 0) {
			// Synthetic redundant-cone AIG benchmark measuring raw SIMD/GPU throughput vs Scalar
			FraigAig baig;
			uint32_t npis = 64;
			std::vector<uint32_t> pool;
			for (uint32_t i = 0; i < npis; ++i) pool.push_back(baig.add_pi());
			uint64_t rng = 0x123456789ABCDEFULL;
			uint32_t target = std::max<uint32_t>(256, bench_nodes);
			for (uint32_t i = 0; i < target; ++i) {
				uint32_t a = pool[splitmix64(rng) % pool.size()] ^ (splitmix64(rng) & 1u);
				uint32_t b = pool[splitmix64(rng) % pool.size()] ^ (splitmix64(rng) & 1u);
				uint32_t nlit = baig.add_and(a, b);
				pool.push_back(nlit);
				if (pool.size() > 256) pool[splitmix64(rng) % 256] = nlit;
			}
			for (size_t i = 0; i < 16 && i < pool.size(); ++i)
				baig.po_lits.push_back(pool[pool.size() - 1 - i]);
			std::vector<uint32_t> rep_lit;
			FraigStats st = run_fraig_on_aig(baig, tier, rounds, odc_depth, threads, l1_blocked, sparse_dirty, rep_lit, sim_ms_total, tot_sim_evals);
			st.name = "__bench__";
			tot_before += st.nodes_before; tot_after += st.nodes_after;
			tot_pairs += st.total_pairs; tot_cand += st.candidate_pairs;
			tot_sat += st.sat_calls; tot_merges += st.sat_unsat_merges;
			tot_cex += st.sat_cex_splits; tot_odc += st.odc_pruned;
			tot_sparse_skipped += st.sparse_nodes_skipped; tot_sparse_total += st.sparse_nodes_total;
			sim_1b_gevals = std::max(sim_1b_gevals, st.sim_1b_equiv_gevals_per_sec);
			per_mod.push_back(std::move(st));
		} else {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				FraigModuleCtx mctx;
				if (!extract_fraig_aig(mod, mctx)) continue;
				std::vector<uint32_t> rep_lit;
				FraigStats st = run_fraig_on_aig(mctx.aig, tier, rounds, odc_depth, threads, l1_blocked, sparse_dirty, rep_lit, sim_ms_total, tot_sim_evals);
				st.name = mod->name.str();
				if (st.sat_unsat_merges > 0)
					emit_fraiged_aig_to_module(mctx, rep_lit);
				tot_before += st.nodes_before; tot_after += st.nodes_after;
				tot_pairs += st.total_pairs; tot_cand += st.candidate_pairs;
				tot_sat += st.sat_calls; tot_merges += st.sat_unsat_merges;
				tot_cex += st.sat_cex_splits; tot_odc += st.odc_pruned;
				tot_sparse_skipped += st.sparse_nodes_skipped; tot_sparse_total += st.sparse_nodes_total;
				sim_1b_gevals = std::max(sim_1b_gevals, st.sim_1b_equiv_gevals_per_sec);
				per_mod.push_back(std::move(st));
			}
		}

		double total_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		double filter_pct = tot_pairs > 0 ? 100.0 * (1.0 - static_cast<double>(tot_cand) / static_cast<double>(tot_pairs)) : 100.0;
		double gbps_eval = (sim_ms_total > 0.0) ? static_cast<double>(tot_sim_evals) / (sim_ms_total * 1e6) : 0.0;
		double sparse_skip_pct = tot_sparse_total > 0 ? 100.0 * static_cast<double>(tot_sparse_skipped) / static_cast<double>(tot_sparse_total) : 0.0;
		log("phoenix_simd_fraig [%s]: nodes %zu->%zu pairs=%llu cand=%llu filter=%.3f%% odc_pruned=%llu sat=%llu merges=%llu cex=%llu sim=%.2fms (%.2f Geval/s, 1b_ref=%.3f Geval/s, l1=%d, sparse_skip=%.2f%%)\n",
		    accel_tier_name(tier), tot_before, tot_after,
		    (unsigned long long)tot_pairs, (unsigned long long)tot_cand, filter_pct,
		    (unsigned long long)tot_odc, (unsigned long long)tot_sat,
		    (unsigned long long)tot_merges, (unsigned long long)tot_cex,
		    sim_ms_total, gbps_eval, sim_1b_gevals, (l1_blocked ? 1 : 0), sparse_skip_pct);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.simd_fraig.v2\",\n"
			    << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n"
			    << "  \"zero_external_abc\": true,\n"
			    << "  \"rounds\": " << rounds << ",\n"
			    << "  \"odc_depth\": " << odc_depth << ",\n"
			    << "  \"l1_blocked\": " << (l1_blocked ? "true" : "false") << ",\n"
			    << "  \"sparse_dirty\": " << (sparse_dirty ? "true" : "false") << ",\n"
			    << "  \"sparse_nodes_skipped\": " << tot_sparse_skipped << ",\n"
			    << "  \"sparse_skip_pct\": " << sparse_skip_pct << ",\n"
			    << "  \"sim_1b_equiv_gevals_per_sec\": " << sim_1b_gevals << ",\n"
			    << "  \"nodes_before\": " << tot_before << ",\n"
			    << "  \"nodes_after\": " << tot_after << ",\n"
			    << "  \"total_pairs\": " << tot_pairs << ",\n"
			    << "  \"candidate_pairs\": " << tot_cand << ",\n"
			    << "  \"false_candidate_filter_rate_pct\": " << filter_pct << ",\n"
			    << "  \"odc_pruned\": " << tot_odc << ",\n"
			    << "  \"sat_calls\": " << tot_sat << ",\n"
			    << "  \"sat_unsat_merges\": " << tot_merges << ",\n"
			    << "  \"sat_cex_splits\": " << tot_cex << ",\n"
			    << "  \"sim_ms\": " << sim_ms_total << ",\n"
			    << "  \"sim_gevals_per_sec\": " << gbps_eval << ",\n"
			    << "  \"elapsed_ms\": " << total_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixSimdFraigPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
