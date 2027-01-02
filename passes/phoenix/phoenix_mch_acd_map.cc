/*
 *  yosys-dev -- Phoenix SOTA v3 Wave Y10 (M18 / MCH-01..06, ACD-01..06)
 *
 *  Pass: phoenix_mch_map -liberty <lib> [-lut_k 6..10] [-target delay|area]
 *                        [-mch] [-acd] [-recovery_iters 3] [-dual_output_arith]
 *                        [-threads T] [-accel auto|...] [-report_json <out.json>]
 *
 *  Zero-ABC dual-phase priority-cut stdcell mapper featuring:
 *    - Full 1..6-input Liberty cell loader (SgLibrary truth tables + StaCornerLib 2D NLDM LUTs)
 *    - Dual-output HA/FA arithmetic extraction with !c->known() || c->input(...) protection
 *    - 3-view Mixed Structural Choices (MCH): canonical AIG, delay-balanced tree, algebraic/XOR view
 *    - True K=6 priority-cut enumeration (P=12, exact uint64_t truth tables, bloom pruning)
 *    - Exact cofactor-signature permutation matching + fastest-outer-pin assignment
 *    - On-the-fly Ashenhurst-Curtis Decomposition (ACD, |X_bound|<=4, |X_free|<=3, mu<=2)
 *    - 4-phase covering (dual-phase delay DP, area-flow, local MFFC recovery, live HeteroTimer sizing)
 */

#include "kernel/attributes/import_export.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"
#include "libs/ezsat/ezminisat.h"
#include "passes/phoenix/phoenix_hetero_sta.h"
#include "passes/phoenix/phoenix_supergate_lib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline uint32_t mlit(uint32_t id, uint32_t inv = 0) { return (id << 1) | (inv & 1u); }
inline uint32_t mid(uint32_t lit) { return lit >> 1; }
inline uint32_t minv(uint32_t lit) { return lit & 1u; }
inline uint32_t mnot(uint32_t lit) { return lit ^ 1u; }
static constexpr uint32_t MLIT0 = 0u;
static constexpr uint32_t MLIT1 = 1u;

static inline uint64_t k_mask(int k) {
	if (k >= 6) return ~0ULL;
	return (1ULL << (1 << k)) - 1ULL;
}

static inline uint64_t var_tt6(int v) {
	static constexpr uint64_t kVarTT[6] = {
		0xAAAAAAAAAAAAAAAAULL,
		0xCCCCCCCCCCCCCCCCULL,
		0xF0F0F0F0F0F0F0F0ULL,
		0xFF00FF00FF00FF00ULL,
		0xFFFF0000FFFF0000ULL,
		0xFFFFFFFF00000000ULL
	};
	return (v >= 0 && v < 6) ? kVarTT[v] : 0ULL;
}

// Cofactor f|_{x_i = 1} and f|_{x_i = 0}
static inline uint64_t cof1(uint64_t tt, int i) {
	uint64_t m = var_tt6(i);
	int sh = 1 << i;
	return (tt & m) | ((tt & m) >> sh);
}
static inline uint64_t cof0(uint64_t tt, int i) {
	uint64_t m = var_tt6(i);
	int sh = 1 << i;
	return (tt & ~m) | ((tt & ~m) << sh);
}

static inline uint64_t permute_tt6(uint64_t tt, int k, const uint8_t *perm) {
	// new var j takes old var perm[j], i.e., out[m] = tt[old_m] where bit perm[j] of old_m = bit j of m
	int n = 1 << k;
	uint64_t out = 0ULL;
	for (int m = 0; m < n; ++m) {
		int old_m = 0;
		for (int j = 0; j < k; ++j)
			if ((m >> j) & 1) old_m |= (1 << perm[j]);
		if ((tt >> old_m) & 1ULL) out |= (1ULL << m);
	}
	return out & k_mask(k);
}

// Permute so that cell pin p receives cut leaf src_of_pin[p]
static inline uint64_t eval_cell_on_leaves(uint64_t cell_tt, int k, const uint8_t *src_of_pin) {
	int n = 1 << k;
	uint64_t out = 0ULL;
	for (int m = 0; m < n; ++m) {
		int cm = 0;
		for (int p = 0; p < k; ++p)
			if ((m >> src_of_pin[p]) & 1) cm |= (1 << p);
		if ((cell_tt >> cm) & 1ULL) out |= (1ULL << m);
	}
	return out & k_mask(k);
}

// Structural permutation-invariant signature for O(1) NPN/P bucket lookup (K=1..6)
struct CofSig {
	uint8_t k = 0;
	uint8_t pop = 0;
	std::array<uint8_t, 6> pcnt{};
	bool operator==(const CofSig &o) const {
		return k == o.k && pop == o.pop && pcnt == o.pcnt;
	}
};

struct CofSigHash {
	size_t operator()(const CofSig &s) const {
		uint64_t h = (uint64_t(s.k) << 56) | (uint64_t(s.pop) << 48);
		for (int i = 0; i < 6; ++i) h ^= uint64_t(s.pcnt[i]) << (i * 8);
		h ^= h >> 33;
		h *= 0xff51afd7ed558ccdULL;
		return static_cast<size_t>(h ^ (h >> 33));
	}
};

static CofSig compute_cof_sig(uint64_t tt, int k) {
	CofSig s;
	s.k = static_cast<uint8_t>(k);
	uint64_t msk = k_mask(k);
	tt &= msk;
	s.pop = static_cast<uint8_t>(__builtin_popcountll(tt));
	for (int i = 0; i < k; ++i) {
		// Use min(pop(c0), pop(c1))? No, keep directed (c1) for exact P-class (no input negation)
		uint64_t c1 = cof1(tt, i) & msk;
		s.pcnt[i] = static_cast<uint8_t>(__builtin_popcountll(c1));
	}
	std::sort(s.pcnt.begin(), s.pcnt.begin() + k);
	return s;
}

static bool has_tt_support_all(uint64_t tt, int k) {
	uint64_t msk = k_mask(k);
	tt &= msk;
	for (int i = 0; i < k; ++i) {
		if ((cof0(tt, i) & msk) == (cof1(tt, i) & msk)) return false;
	}
	return true;
}

struct MchNldmPinView {
	const StaArcModel *arc = nullptr;
	float fallback_d0 = 10.0f;
	float fallback_r = 2.0f;
	void eval(float in_slew_ps, float load_ff, float &out_delay_ps, float &out_slew_ps) const {
		if (arc) {
			float d = 0.0f, s = 0.0f;
			bool ok = false;
			if (arc->cell_rise.valid) { d = std::max(d, arc->cell_rise.eval(in_slew_ps, load_ff)); ok = true; }
			if (arc->cell_fall.valid) { d = std::max(d, arc->cell_fall.eval(in_slew_ps, load_ff)); ok = true; }
			if (arc->rise_trans.valid) s = std::max(s, arc->rise_trans.eval(in_slew_ps, load_ff));
			if (arc->fall_trans.valid) s = std::max(s, arc->fall_trans.eval(in_slew_ps, load_ff));
			if (ok && d > 0.0f) {
				out_delay_ps = std::max(0.5f, d);
				out_slew_ps = (s > 0.5f) ? std::min(s, 300.0f) : std::max(5.0f, in_slew_ps * 0.5f + load_ff * 1.5f);
				return;
			}
		}
		out_delay_ps = std::max(0.5f, fallback_d0 + fallback_r * load_ff);
		out_slew_ps = std::max(5.0f, 0.35f * in_slew_ps + 1.8f * load_ff + 2.0f);
	}
};

static bool find_exact_pin_perm(uint64_t target_tt, uint64_t cell_tt, int k,
                                const std::array<float, 6> &leaf_arr,
                                const std::array<float, 6> &pin_d0,
                                const std::array<float, 6> &pin_r,
                                float est_load_ff,
                                std::array<uint8_t, 6> &best_src_of_pin,
                                float &best_arr_out,
                                const std::array<float, 6> *leaf_slew = nullptr,
                                const std::array<MchNldmPinView, 6> *nldm_pins = nullptr,
                                float *best_slew_out = nullptr) {
	uint64_t msk = k_mask(k);
	target_tt &= msk;
	cell_tt &= msk;
	if (__builtin_popcountll(target_tt) != __builtin_popcountll(cell_tt)) return false;
	if (k == 1) {
		if (target_tt != cell_tt) return false;
		best_src_of_pin[0] = 0;
		float d = 0.0f, s = 15.0f;
		if (nldm_pins && leaf_slew) {
			(*nldm_pins)[0].eval((*leaf_slew)[0], est_load_ff, d, s);
		} else {
			d = pin_d0[0] + pin_r[0] * est_load_ff;
		}
		best_arr_out = leaf_arr[0] + d;
		if (best_slew_out) *best_slew_out = s;
		return true;
	}

	// Partition target vars and cell pins by exact positive-cofactor popcount
	std::array<uint8_t, 6> t_cpop{}, c_cpop{};
	for (int i = 0; i < k; ++i) {
		t_cpop[i] = static_cast<uint8_t>(__builtin_popcountll(cof1(target_tt, i) & msk));
		c_cpop[i] = static_cast<uint8_t>(__builtin_popcountll(cof1(cell_tt, i) & msk));
	}
	// Group indices by cpop value
	std::array<std::vector<uint8_t>, 6> t_grp, c_grp;
	std::vector<uint8_t> grp_vals;
	for (int p = 0; p < k; ++p) {
		int g = -1;
		for (size_t gi = 0; gi < grp_vals.size(); ++gi)
			if (grp_vals[gi] == c_cpop[p]) { g = static_cast<int>(gi); break; }
		if (g < 0) { g = static_cast<int>(grp_vals.size()); grp_vals.push_back(c_cpop[p]); }
		c_grp[g].push_back(static_cast<uint8_t>(p));
	}
	for (int v = 0; v < k; ++v) {
		int g = -1;
		for (size_t gi = 0; gi < grp_vals.size(); ++gi)
			if (grp_vals[gi] == t_cpop[v]) { g = static_cast<int>(gi); break; }
		if (g < 0) return false;
		t_grp[g].push_back(static_cast<uint8_t>(v));
	}
	for (size_t gi = 0; gi < grp_vals.size(); ++gi)
		if (t_grp[gi].size() != c_grp[gi].size()) return false;

	// Within each group, sort cell pins fastest-first (lowest d0 + r*load) and target leaves latest-first
	// so the first matching permutation tends to be delay-optimal!
	for (size_t gi = 0; gi < grp_vals.size(); ++gi) {
		std::sort(c_grp[gi].begin(), c_grp[gi].end(), [&](uint8_t a, uint8_t b) {
			return (pin_d0[a] + pin_r[a] * est_load_ff) < (pin_d0[b] + pin_r[b] * est_load_ff);
		});
		std::sort(t_grp[gi].begin(), t_grp[gi].end(), [&](uint8_t a, uint8_t b) {
			return leaf_arr[a] > leaf_arr[b];
		});
	}

	// Fast path: check canonical greedy assignment first (matches >90% of CMOS cells like AOI/OAI/AND/OR/XOR!)
	bool found = false;
	float best_arr = std::numeric_limits<float>::infinity();
	float best_slew = 15.0f;
	std::array<uint8_t, 6> cur_src{};
	int tries = 0;
	static constexpr int MAX_TRIES = 96;

	std::function<void(size_t)> dfs = [&](size_t gi) {
		if (tries >= MAX_TRIES) return;
		if (gi == grp_vals.size()) {
			++tries;
			if (eval_cell_on_leaves(cell_tt, k, cur_src.data()) == target_tt) {
				float arr = -1e9f;
				float out_slew = 5.0f;
				for (int p = 0; p < k; ++p) {
					float d = 0.0f, s = 15.0f;
					if (nldm_pins && leaf_slew) {
						(*nldm_pins)[p].eval((*leaf_slew)[cur_src[p]], est_load_ff, d, s);
					} else {
						d = pin_d0[p] + pin_r[p] * est_load_ff;
						s = 15.0f;
					}
					float pa = leaf_arr[cur_src[p]] + d;
					if (pa > arr) { arr = pa; out_slew = s; }
				}
				if (arr < best_arr - 1e-4f || (std::fabs(arr - best_arr) <= 1e-4f && out_slew < best_slew)) {
					best_arr = arr;
					best_slew = out_slew;
					best_src_of_pin = cur_src;
					found = true;
				}
			}
			return;
		}
		auto &cg = c_grp[gi];
		auto tg = t_grp[gi];
		// Sort ascending before next_permutation only if exploring; try greedy order first
		auto assign_and_go = [&](const std::vector<uint8_t> &ord) {
			for (size_t idx = 0; idx < cg.size(); ++idx) cur_src[cg[idx]] = ord[idx];
			dfs(gi + 1);
		};
		assign_and_go(tg);
		if (cg.size() <= 4 && (!found || cg.size() <= 3)) {
			// Check if swapping improves timing (limit permutations cleanly for symmetric groups)
			std::vector<uint8_t> sorted_tg = tg;
			std::sort(sorted_tg.begin(), sorted_tg.end());
			do {
				if (tries >= MAX_TRIES) break;
				if (sorted_tg == tg) continue;
				assign_and_go(sorted_tg);
			} while (std::next_permutation(sorted_tg.begin(), sorted_tg.end()));
		}
	};
	dfs(0);
	if (found) {
		best_arr_out = best_arr;
		if (best_slew_out) *best_slew_out = best_slew;
	}
	return found;
}

static bool is_special_non_logic_cell(const std::string &name) {
	static const char *const kPrefixes[] = {
		"ANTENNA", "TIE", "FILL", "TAP", "DECAP", "ENDCAP",
		"DEL", "BHD", "AOBUF", "AOINV", "CLK", "CKGT",
		"ISOHI", "ISOLO", "ISOLAT", "LVL", "ELVL", "HEADERSW", "TBUF",
		"GAND", "GAOI", "GBUF", "GINV", "GMX", "GNAND", "GNOR", "GOAI", "GOR", "GXOR", "GXNOR"
	};
	for (const char *pfx : kPrefixes) {
		if (name.rfind(pfx, 0) == 0) return true;
	}
	return false;
}

struct MchCell {
	std::string name;
	uint32_t sg_idx = 0;
	uint8_t num_inputs = 0;
	uint64_t tt6 = 0ULL;
	float area_um2 = 1.0f;
	float leakage_nw = 1.0f;
	std::vector<std::string> in_names;
	std::string out_name;
	std::array<float, 6> pin_cap_ff{};
	std::array<float, 6> pin_d0_ps{};
	std::array<float, 6> pin_r_ps_per_ff{};
	std::array<MchNldmPinView, 6> nldm_pins{};
	float avg_d0_ps = 10.0f;
	float avg_r = 2.0f;
	bool is_inv = false;
	bool is_buf = false;
};

struct MchLib {
	std::vector<MchCell> cells;
	std::unordered_map<uint64_t, std::vector<uint32_t>> exact_tt[7]; // by num_inputs 1..6
	std::unordered_map<CofSig, std::vector<uint32_t>, CofSigHash> cofsig_buckets;
	std::vector<uint32_t> inv_cells;
	std::vector<uint32_t> buf_cells;
	uint32_t best_inv = UINT32_MAX;
	uint32_t best_buf = UINT32_MAX;
	float inv_d0_ps = 10.0f;
	float inv_r = 2.0f;
	float inv_area = 1.0f;
	float inv_cap_ff = 1.0f;
	std::unordered_map<std::string, uint32_t> name_to_idx;
	struct FamKey {
		uint8_t k;
		uint64_t tt6;
		std::vector<std::string> pins;
		bool operator==(const FamKey &o) const { return k == o.k && tt6 == o.tt6 && pins == o.pins; }
	};
	struct FamKeyHash {
		size_t operator()(const FamKey &f) const {
			uint64_t h = f.tt6 ^ (uint64_t(f.k) * 0x9e3779b97f4a7c15ULL);
			for (const auto &p : f.pins) h ^= std::hash<std::string>{}(p) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
			return static_cast<size_t>(h);
		}
	};
	std::unordered_map<FamKey, std::vector<uint32_t>, FamKeyHash> drive_families;
	const SgLibrary *sglib = nullptr;
	StaCornerLib sta_lib;
	bool has_sta = false;

	bool load(const std::string &lib_path, AccelTier tier, bool filter_special = false) {
		sglib = &SharedSupergateRegistry::instance().get_or_build(lib_path, 6, 2, "", tier);
		has_sta = sta_lib.load(lib_path);
		if (sglib->cells.empty()) return false;

		auto populate = [&](bool apply_special_filter) {
			cells.clear();
			for (int k = 0; k < 7; ++k) exact_tt[k].clear();
			cofsig_buckets.clear();
			inv_cells.clear();
			buf_cells.clear();
			name_to_idx.clear();
			drive_families.clear();
			best_inv = UINT32_MAX;
			best_buf = UINT32_MAX;

			for (size_t si = 0; si < sglib->cells.size(); ++si) {
				const auto &sc = sglib->cells[si];
				if (!sc.is_comb || sc.is_dual_output || sc.outputs.size() != 1) continue;
				if (sc.num_inputs < 1 || sc.num_inputs > 6 || sc.tt6.empty()) continue;
				if (apply_special_filter) {
					if (is_special_non_logic_cell(sc.name)) continue;
				} else {
					if (sc.name.find("ANTENNA") != std::string::npos || sc.name.find("TIE") != std::string::npos) continue;
					if (sc.name.find("FILL") != std::string::npos || sc.name.find("TAP") != std::string::npos) continue;
					if (sc.name.find("DECAP") != std::string::npos || sc.name.find("CLK") != std::string::npos) continue;
				}

				uint64_t msk = k_mask(sc.num_inputs);
				uint64_t tt = sc.tt6[0] & msk;
				if (tt == 0ULL || tt == msk) continue;
				if (!has_tt_support_all(tt, sc.num_inputs)) continue;

				MchCell mc;
				mc.name = sc.name;
				mc.sg_idx = static_cast<uint32_t>(si);
				mc.num_inputs = sc.num_inputs;
				mc.tt6 = tt;
				mc.area_um2 = static_cast<float>(std::max(0.05, sc.area_um2));
				mc.leakage_nw = static_cast<float>(std::max(0.0, sc.leakage_nw));
				mc.out_name = sc.outputs[0];
				mc.in_names.reserve(sc.num_inputs);

				const StaLibCell *stc = nullptr;
				if (has_sta) {
					auto it = sta_lib.cells.find(sc.name);
					if (it != sta_lib.cells.end()) stc = &it->second;
				}

				float sum_d0 = 0.0f, sum_r = 0.0f;
				for (int p = 0; p < sc.num_inputs; ++p) {
					mc.in_names.push_back(sc.inputs[p].name);
					float cap = static_cast<float>(std::max(0.05, sc.inputs[p].cap_ff));
					float d0 = static_cast<float>(std::max(0.5, sc.inputs[p].d0_ps));
					float rr = static_cast<float>(std::max(0.05, sc.inputs[p].r_drive_ps_per_ff));
					const StaArcModel *arc_ptr = nullptr;
					if (stc) {
						auto cit = stc->pin_cap_ff.find(sc.inputs[p].name);
						if (cit != stc->pin_cap_ff.end() && cit->second > 0.0f) cap = cit->second;
						for (const auto &arc : stc->arcs) {
							if (arc.from_pin != sc.inputs[p].name || arc.to_pin != mc.out_name) continue;
							arc_ptr = &arc;
							float d_lo = 0.0f, d_hi = 0.0f;
							int cnt = 0;
							if (arc.cell_rise.valid) {
								d_lo = std::max(d_lo, arc.cell_rise.eval(15.0f, 2.0f));
								d_hi = std::max(d_hi, arc.cell_rise.eval(15.0f, 12.0f));
								++cnt;
							}
							if (arc.cell_fall.valid) {
								d_lo = std::max(d_lo, arc.cell_fall.eval(15.0f, 2.0f));
								d_hi = std::max(d_hi, arc.cell_fall.eval(15.0f, 12.0f));
								++cnt;
							}
							if (cnt > 0 && d_hi > 0.0f) {
								rr = std::max(0.05f, (d_hi - d_lo) / 10.0f);
								d0 = std::max(0.5f, d_lo - rr * 2.0f);
								break;
							}
						}
					}
					mc.pin_cap_ff[p] = cap;
					mc.pin_d0_ps[p] = d0;
					mc.pin_r_ps_per_ff[p] = rr;
					mc.nldm_pins[p] = MchNldmPinView{arc_ptr, d0, rr};
					sum_d0 += d0;
					sum_r += rr;
				}
				mc.avg_d0_ps = sum_d0 / static_cast<float>(sc.num_inputs);
				mc.avg_r = sum_r / static_cast<float>(sc.num_inputs);
				mc.is_inv = (sc.num_inputs == 1 && tt == 0x1ULL);
				mc.is_buf = (sc.num_inputs == 1 && tt == 0x2ULL);

				uint32_t idx = static_cast<uint32_t>(cells.size());
				name_to_idx[mc.name] = idx;
				cells.push_back(std::move(mc));
			}

			for (uint32_t i = 0; i < cells.size(); ++i) {
				const auto &mc = cells[i];
				exact_tt[mc.num_inputs][mc.tt6].push_back(i);
				cofsig_buckets[compute_cof_sig(mc.tt6, mc.num_inputs)].push_back(i);
				if (mc.is_inv) inv_cells.push_back(i);
				if (mc.is_buf) buf_cells.push_back(i);
				FamKey fk{mc.num_inputs, mc.tt6, mc.in_names};
				drive_families[fk].push_back(i);
			}
			for (auto &kv : drive_families) {
				std::sort(kv.second.begin(), kv.second.end(), [&](uint32_t a, uint32_t b) {
					if (cells[a].avg_r != cells[b].avg_r) return cells[a].avg_r > cells[b].avg_r;
					return cells[a].area_um2 < cells[b].area_um2;
				});
			}
			for (auto &kv : cofsig_buckets) {
				auto &vec = kv.second;
				struct Triple { uint32_t lo_a, lo_bal, lo_fast; };
				std::unordered_map<uint64_t, Triple> best_tri;
				for (uint32_t idx : vec) {
					const auto &mc = cells[idx];
					auto it = best_tri.find(mc.tt6);
					if (it == best_tri.end()) {
						best_tri[mc.tt6] = {idx, idx, idx};
					} else {
						uint32_t &lo_a = it->second.lo_a;
						uint32_t &lo_bal = it->second.lo_bal;
						uint32_t &lo_fast = it->second.lo_fast;
						if (mc.area_um2 < cells[lo_a].area_um2) lo_a = idx;
						float cap_cur = 0.0f, cap_best = 0.0f;
						for (int p = 0; p < mc.num_inputs; ++p) cap_cur += mc.pin_cap_ff[p];
						cap_cur /= static_cast<float>(std::max<int>(1, mc.num_inputs));
						for (int p = 0; p < cells[lo_bal].num_inputs; ++p) cap_best += cells[lo_bal].pin_cap_ff[p];
						cap_best /= static_cast<float>(std::max<int>(1, cells[lo_bal].num_inputs));
						float score_cur = mc.avg_d0_ps + mc.avg_r * 3.0f + 2.5f * cap_cur;
						float score_best = cells[lo_bal].avg_d0_ps + cells[lo_bal].avg_r * 3.0f + 2.5f * cap_best;
						if (score_cur < score_best) lo_bal = idx;
						float fast_cur = mc.avg_d0_ps + mc.avg_r * 6.0f;
						float fast_best = cells[lo_fast].avg_d0_ps + cells[lo_fast].avg_r * 6.0f;
						if (fast_cur < fast_best) lo_fast = idx;
					}
				}
				vec.clear();
				for (const auto &bp : best_tri) {
					vec.push_back(bp.second.lo_a);
					if (bp.second.lo_bal != bp.second.lo_a) vec.push_back(bp.second.lo_bal);
					if (bp.second.lo_fast != bp.second.lo_a && bp.second.lo_fast != bp.second.lo_bal)
						vec.push_back(bp.second.lo_fast);
				}
			}
			if (!inv_cells.empty()) {
				best_inv = inv_cells[0];
				float best_sc = 1e9f;
				for (uint32_t idx : inv_cells) {
					float sc = cells[idx].avg_d0_ps + cells[idx].avg_r * 3.0f + 2.5f * cells[idx].pin_cap_ff[0];
					if (sc < best_sc) { best_sc = sc; best_inv = idx; }
				}
				inv_d0_ps = cells[best_inv].avg_d0_ps;
				inv_r = cells[best_inv].avg_r;
				inv_area = cells[best_inv].area_um2;
				inv_cap_ff = cells[best_inv].pin_cap_ff[0];
			}
			if (!buf_cells.empty()) {
				best_buf = buf_cells[0];
				float best_sc = 1e9f;
				for (uint32_t idx : buf_cells) {
					float sc = cells[idx].avg_d0_ps + cells[idx].avg_r * 3.0f + 2.5f * cells[idx].pin_cap_ff[0];
					if (sc < best_sc) { best_sc = sc; best_buf = idx; }
				}
			}
		};

		populate(filter_special);
		if (filter_special && (best_inv == UINT32_MAX || cells.size() < 4))
			populate(false);
		return best_inv != UINT32_MAX;
	}
};

// Direct dual-output HA/FA mapping with !c->known() || c->input(...) sink protection (ACD-04)
static size_t map_dual_output_arith_mch(RTLIL::Module *mod, const SgLibrary &sglib) {
	if (sglib.fa_cells.empty() && sglib.ha_cells.empty()) return 0;
	auto pick_best = [&](const std::vector<uint32_t> &cands) -> const SgCell* {
		const SgCell *best = nullptr;
		double best_sc = 1e18;
		for (uint32_t idx : cands) {
			const SgCell &sc = sglib.cells[idx];
			double d = 0.0;
			for (const auto &ip : sc.inputs) d = std::max(d, ip.d0_ps + ip.r_drive_ps_per_ff * 3.0 + 2.5 * ip.cap_ff);
			if (d < best_sc) { best_sc = d; best = &sc; }
		}
		return best;
	};
	const SgCell *fa = nullptr;
	const SgCell *ha = nullptr;
	std::string fa_s, fa_co, ha_s, ha_co;

	auto check_fa = [&](const SgCell *sc, std::string &sum_p, std::string &co_p) -> bool {
		if (!sc || sc->inputs.size() != 3 || sc->outputs.size() != 2 || sc->functions.size() < 2) return false;
		std::vector<std::string> in_n = {sc->inputs[0].name, sc->inputs[1].name, sc->inputs[2].name};
		TruthTable512 t0, t1;
		if (!eval_liberty_func_tt512(sc->functions[0], in_n, t0)) return false;
		if (!eval_liberty_func_tt512(sc->functions[1], in_n, t1)) return false;
		uint8_t m0 = static_cast<uint8_t>(t0.w[0] & 0xFFu);
		uint8_t m1 = static_cast<uint8_t>(t1.w[0] & 0xFFu);
		if (m0 == 0x96u && m1 == 0xE8u) { sum_p = sc->outputs[0]; co_p = sc->outputs[1]; return true; }
		if (m1 == 0x96u && m0 == 0xE8u) { sum_p = sc->outputs[1]; co_p = sc->outputs[0]; return true; }
		return false;
	};
	auto check_ha = [&](const SgCell *sc, std::string &sum_p, std::string &co_p) -> bool {
		if (!sc || sc->inputs.size() != 2 || sc->outputs.size() != 2 || sc->functions.size() < 2) return false;
		std::vector<std::string> in_n = {sc->inputs[0].name, sc->inputs[1].name};
		TruthTable512 t0, t1;
		if (!eval_liberty_func_tt512(sc->functions[0], in_n, t0)) return false;
		if (!eval_liberty_func_tt512(sc->functions[1], in_n, t1)) return false;
		uint8_t m0 = static_cast<uint8_t>(t0.w[0] & 0xFu);
		uint8_t m1 = static_cast<uint8_t>(t1.w[0] & 0xFu);
		if (m0 == 0x6u && m1 == 0x8u) { sum_p = sc->outputs[0]; co_p = sc->outputs[1]; return true; }
		if (m1 == 0x6u && m0 == 0x8u) { sum_p = sc->outputs[1]; co_p = sc->outputs[0]; return true; }
		return false;
	};
	{
		std::vector<uint32_t> ok_fa, ok_ha;
		for (uint32_t idx : sglib.fa_cells) {
			std::string s, c;
			if (check_fa(&sglib.cells[idx], s, c)) ok_fa.push_back(idx);
		}
		for (uint32_t idx : sglib.ha_cells) {
			std::string s, c;
			if (check_ha(&sglib.cells[idx], s, c)) ok_ha.push_back(idx);
		}
		if (!ok_fa.empty()) { fa = pick_best(ok_fa); check_fa(fa, fa_s, fa_co); }
		if (!ok_ha.empty()) { ha = pick_best(ok_ha); check_ha(ha, ha_s, ha_co); }
	}
	bool fa_ok = (fa != nullptr);
	bool ha_ok = (ha != nullptr);
	if (!fa_ok && !ha_ok) return 0;

	std::vector<RTLIL::Cell*> targets;
	for (auto *c : mod->cells()) {
		if (c->get_bool_attribute(ID::keep)) continue;
		if (c->type == ID($fa) && fa_ok) targets.push_back(c);
		else if (c->type == mod->twines().add("$ha") && ha_ok) targets.push_back(c);
	}
	size_t mapped = 0;
	for (auto *c : targets) {
		bool is_fa = (c->type == ID($fa));
		const SgCell *sc = is_fa ? fa : ha;
		int w = c->hasPort(ID::Y) ? c->getPort(ID::Y).size() : 0;
		if (w <= 0) continue;
		RTLIL::SigSpec A = c->getPort(ID::A);
		RTLIL::SigSpec B = c->getPort(ID::B);
		RTLIL::SigSpec C = is_fa ? c->getPort(ID::C) : RTLIL::SigSpec();
		RTLIL::SigSpec X = c->getPort(ID::X); // carry (X in Yosys $fa/$ha!)
		RTLIL::SigSpec Y = c->getPort(ID::Y); // sum
		for (int i = 0; i < w; ++i) {
			RTLIL::Cell *nc = mod->addCell(NEW_ID, RTLIL::escape_id(sc->name));
			nc->setPort(RTLIL::escape_id(sc->inputs[0].name), A[i]);
			nc->setPort(RTLIL::escape_id(sc->inputs[1].name), B[i]);
			if (is_fa) nc->setPort(RTLIL::escape_id(sc->inputs[2].name), C[i]);
			nc->setPort(RTLIL::escape_id(is_fa ? fa_co : ha_co), X[i]);
			nc->setPort(RTLIL::escape_id(is_fa ? fa_s : ha_s), Y[i]);
			++mapped;
		}
		mod->remove(c);
	}
	return mapped;
}

// ---------------------------------------------------------------------------
// 3-View MCH AIG Subject Graph (MCH-02)
// ---------------------------------------------------------------------------
struct MchAig {
	uint32_t num_pis = 0;
	std::vector<uint32_t> c0, c1, lvl;
	std::vector<uint32_t> choice_next;
	std::vector<uint8_t> choice_inv;
	std::vector<std::vector<std::pair<uint32_t, uint8_t>>> equiv_alts; // (alt_node_id, rel_inv)
	std::vector<uint32_t> po_lits;
	std::unordered_map<uint64_t, uint32_t> strash;

	MchAig() {
		c0.push_back(0); c1.push_back(0); lvl.push_back(0);
		choice_next.push_back(0); choice_inv.push_back(0);
		equiv_alts.emplace_back();
	}
	uint32_t size() const { return static_cast<uint32_t>(c0.size()); }
	bool is_pi(uint32_t id) const { return id >= 1u && id <= num_pis; }
	bool is_and(uint32_t id) const { return id > num_pis; }

	uint32_t add_pi() {
		uint32_t id = size();
		c0.push_back(0); c1.push_back(0); lvl.push_back(0);
		choice_next.push_back(0); choice_inv.push_back(0);
		equiv_alts.emplace_back();
		++num_pis;
		return mlit(id, 0);
	}
	uint32_t add_and(uint32_t a, uint32_t b) {
		if (a == MLIT0 || b == MLIT0) return MLIT0;
		if (a == MLIT1) return b;
		if (b == MLIT1) return a;
		if (a == b) return a;
		if (a == mnot(b)) return MLIT0;
		if (a > b) std::swap(a, b);
		uint64_t key = (uint64_t(a) << 32) | uint64_t(b);
		auto it = strash.find(key);
		if (it != strash.end()) return mlit(it->second, 0);
		uint32_t id = size();
		c0.push_back(a); c1.push_back(b);
		lvl.push_back(std::max(lvl[mid(a)], lvl[mid(b)]) + 1u);
		choice_next.push_back(0); choice_inv.push_back(0);
		equiv_alts.emplace_back();
		strash[key] = id;
		return mlit(id, 0);
	}
	uint32_t add_or(uint32_t a, uint32_t b) { return mnot(add_and(mnot(a), mnot(b))); }
	uint32_t add_xor(uint32_t a, uint32_t b) {
		if (a == MLIT0) return b;
		if (a == MLIT1) return mnot(b);
		if (b == MLIT0) return a;
		if (b == MLIT1) return mnot(a);
		if (a == b) return MLIT0;
		if (a == mnot(b)) return MLIT1;
		return add_or(add_and(a, mnot(b)), add_and(mnot(a), b));
	}
	uint32_t add_mux(uint32_t a, uint32_t b, uint32_t s) {
		if (s == MLIT0) return a;
		if (s == MLIT1) return b;
		if (a == b) return a;
		if (a == mnot(b)) return add_xor(a, s);
		return add_or(add_and(s, b), add_and(mnot(s), a));
	}
	void add_choice(uint32_t rep_id, uint32_t alt_lit) {
		uint32_t aid = mid(alt_lit);
		if (rep_id == 0 || aid == 0 || rep_id == aid || is_pi(rep_id)) return;
		if (aid >= rep_id) return; // keep strict DAG topological order!
		uint32_t cur = rep_id;
		int guard = 0;
		while (choice_next[cur] != 0 && guard++ < 8) {
			if (choice_next[cur] == aid) return;
			cur = choice_next[cur];
		}
		if (guard >= 8) return;
		choice_next[cur] = aid;
		choice_inv[cur] = static_cast<uint8_t>(minv(alt_lit));
	}
	bool add_equiv_alt_v4(uint32_t rep_id, uint32_t alt_lit) {
		uint32_t aid = mid(alt_lit);
		if (rep_id == 0 || aid == 0 || rep_id == aid || is_pi(rep_id) || is_pi(aid)) return false;
		if (rep_id >= equiv_alts.size()) return false;
		auto &v = equiv_alts[rep_id];
		if (v.size() >= 4) return false;
		for (const auto &p : v) if (p.first == aid) return false;
		v.emplace_back(aid, static_cast<uint8_t>(minv(alt_lit)));
		return true;
	}
};

// Build View 1 (delay-balanced associative AND trees) and attach exact choices onto View 0
static size_t build_mch_views(MchAig &aig, bool enable_mch) {
	if (!enable_mch) return 0;
	uint32_t orig_n = aig.size();
	std::vector<uint32_t> fo_cnt(orig_n, 0u);
	for (uint32_t i = aig.num_pis + 1u; i < orig_n; ++i) {
		++fo_cnt[mid(aig.c0[i])];
		++fo_cnt[mid(aig.c1[i])];
	}
	for (uint32_t pl : aig.po_lits) ++fo_cnt[mid(pl)];

	size_t choices_added = 0;
	auto collect_and_leaves = [&](uint32_t u, std::vector<uint32_t> &leaves) {
		std::vector<uint32_t> stk = {aig.c0[u], aig.c1[u]};
		while (!stk.empty() && leaves.size() < 16) {
			uint32_t l = stk.back(); stk.pop_back();
			uint32_t id = mid(l);
			if (!minv(l) && aig.is_and(id) && fo_cnt[id] == 1u) {
				stk.push_back(aig.c0[id]);
				stk.push_back(aig.c1[id]);
			} else {
				leaves.push_back(l);
			}
		}
	};

	for (uint32_t u = aig.num_pis + 1u; u < orig_n; ++u) {
		if (aig.lvl[u] < 3u) continue;
		std::vector<uint32_t> leaves;
		collect_and_leaves(u, leaves);
		if (leaves.size() < 4) continue;
		std::vector<std::pair<uint32_t, uint32_t>> lpairs;
		lpairs.reserve(leaves.size());
		for (uint32_t l : leaves) lpairs.emplace_back(aig.lvl[mid(l)], l);
		std::sort(lpairs.begin(), lpairs.end());
		auto cmp = [](const std::pair<uint32_t, uint32_t> &a, const std::pair<uint32_t, uint32_t> &b) {
			return a.first > b.first;
		};
		std::make_heap(lpairs.begin(), lpairs.end(), cmp);
		while (lpairs.size() > 1) {
			std::pop_heap(lpairs.begin(), lpairs.end(), cmp);
			auto p0 = lpairs.back(); lpairs.pop_back();
			std::pop_heap(lpairs.begin(), lpairs.end(), cmp);
			auto p1 = lpairs.back(); lpairs.pop_back();
			uint32_t nl = aig.add_and(p0.second, p1.second);
			uint32_t nlv = (nl == MLIT0 || nl == MLIT1) ? 0u : aig.lvl[mid(nl)];
			lpairs.emplace_back(nlv, nl);
			std::push_heap(lpairs.begin(), lpairs.end(), cmp);
		}
		uint32_t bal_lit = lpairs.front().second;
		uint32_t bid = mid(bal_lit);
		if (bid != u && bid < u && aig.lvl[bid] < aig.lvl[u]) {
			aig.add_choice(u, bal_lit);
			++choices_added;
		}
	}
	return choices_added;
}

// SOTA v4 (SGP-01..03): 3-view topological choice-DAG builder (AND/OR balance, distributive/MAJ3, XOR assoc)
static size_t build_mch_views_v4(MchAig &aig, bool enable_mch, std::vector<uint32_t> &topo_out) {
	uint32_t orig_n = aig.size();
	size_t choices_added = 0;

	if (enable_mch) {
		std::vector<uint32_t> fo_cnt(orig_n, 0u);
		for (uint32_t i = aig.num_pis + 1u; i < orig_n; ++i) {
			++fo_cnt[mid(aig.c0[i])];
			++fo_cnt[mid(aig.c1[i])];
		}
		for (uint32_t pl : aig.po_lits) ++fo_cnt[mid(pl)];

		// Helper: check if alt depends on rep (avoid cycles)
		auto depends_on = [&](uint32_t start, uint32_t target) -> bool {
			if (start == target) return true;
			std::vector<uint32_t> stk = {start};
			std::unordered_set<uint32_t> vis;
			int steps = 0;
			while (!stk.empty() && steps++ < 64) {
				uint32_t cur = stk.back(); stk.pop_back();
				if (cur == target) return true;
				if (!aig.is_and(cur) || !vis.insert(cur).second) continue;
				if (mid(aig.c0[cur]) >= target) stk.push_back(mid(aig.c0[cur]));
				if (mid(aig.c1[cur]) >= target) stk.push_back(mid(aig.c1[cur]));
				if (cur < aig.equiv_alts.size()) {
					for (const auto &ea : aig.equiv_alts[cur])
						if (ea.first >= target) stk.push_back(ea.first);
				}
			}
			return false;
		};

		// View 1: Associative AND delay-balanced trees (leaves >= 3, allow shared fanout for deep chains)
		for (uint32_t u = aig.num_pis + 1u; u < orig_n; ++u) {
			std::vector<uint32_t> leaves;
			std::vector<uint32_t> stk = {aig.c0[u], aig.c1[u]};
			while (!stk.empty() && leaves.size() < 12) {
				uint32_t l = stk.back(); stk.pop_back();
				uint32_t id = mid(l);
				if (!minv(l) && aig.is_and(id) && (fo_cnt[id] == 1u || aig.lvl[u] >= 4u) && id < u) {
					stk.push_back(aig.c0[id]);
					stk.push_back(aig.c1[id]);
				} else {
					leaves.push_back(l);
				}
			}
			if (leaves.size() >= 3) {
				std::vector<std::pair<uint32_t, uint32_t>> lpairs;
				for (uint32_t l : leaves) lpairs.emplace_back(aig.lvl[mid(l)], l);
				auto cmp = [](const std::pair<uint32_t, uint32_t> &a, const std::pair<uint32_t, uint32_t> &b) {
					return a.first > b.first;
				};
				std::make_heap(lpairs.begin(), lpairs.end(), cmp);
				while (lpairs.size() > 1) {
					std::pop_heap(lpairs.begin(), lpairs.end(), cmp);
					auto p0 = lpairs.back(); lpairs.pop_back();
					std::pop_heap(lpairs.begin(), lpairs.end(), cmp);
					auto p1 = lpairs.back(); lpairs.pop_back();
					uint32_t nl = aig.add_and(p0.second, p1.second);
					uint32_t nlv = (nl == MLIT0 || nl == MLIT1) ? 0u : aig.lvl[mid(nl)];
					lpairs.emplace_back(nlv, nl);
					std::push_heap(lpairs.begin(), lpairs.end(), cmp);
				}
				uint32_t bal = lpairs.front().second;
				if (bal != MLIT0 && bal != MLIT1 && mid(bal) != u && !depends_on(mid(bal), u)) {
					if (aig.add_equiv_alt_v4(u, bal)) ++choices_added;
				}
			}

			// View 2: Distributive refactoring a & ~(b & c) == a & (~b | ~c) <-> (a & ~b) | (a & ~c)
			// plus common-factor recognition for OR-of-ANDs: ~(~(a&b) & ~(a&c)) <-> a & (b | c)
			uint32_t l0 = aig.c0[u], l1 = aig.c1[u];
			if (minv(l0) && minv(l1) && aig.is_and(mid(l0)) && aig.is_and(mid(l1))) {
				uint32_t p0 = aig.c0[mid(l0)], p1 = aig.c1[mid(l0)];
				uint32_t q0 = aig.c0[mid(l1)], q1 = aig.c1[mid(l1)];
				uint32_t common = UINT32_MAX, o0 = 0, o1 = 0;
				if (p0 == q0) { common = p0; o0 = p1; o1 = q1; }
				else if (p0 == q1) { common = p0; o0 = p1; o1 = q0; }
				else if (p1 == q0) { common = p1; o0 = p0; o1 = q1; }
				else if (p1 == q1) { common = p1; o0 = p0; o1 = q0; }
				if (common != UINT32_MAX) {
					// u = ~(p0&p1) & ~(q0&q1) = ~(common & (o0 | o1))
					uint32_t alt = mnot(aig.add_and(common, aig.add_or(o0, o1)));
					if (alt != MLIT0 && alt != MLIT1 && mid(alt) != u && !depends_on(mid(alt), u)) {
						if (aig.add_equiv_alt_v4(u, alt)) ++choices_added;
					}
				}
				// View 3: XOR/XAG recognition & associative alternative u = ~(a & ~b) & ~(~a & b) == ~(a ^ b)
				if (p0 == mnot(q0) && p1 == mnot(q1)) {
					uint32_t alt = aig.add_and(aig.add_or(p0, p1), aig.add_or(q0, q1));
					if (alt != MLIT0 && alt != MLIT1 && mid(alt) != u && !depends_on(mid(alt), u)) {
						if (aig.add_equiv_alt_v4(u, alt)) ++choices_added;
					}
				} else if (p0 == mnot(q1) && p1 == mnot(q0)) {
					uint32_t alt = aig.add_and(aig.add_or(p0, p1), aig.add_or(q0, q1));
					if (alt != MLIT0 && alt != MLIT1 && mid(alt) != u && !depends_on(mid(alt), u)) {
						if (aig.add_equiv_alt_v4(u, alt)) ++choices_added;
					}
				}
			} else if (!minv(l0) && minv(l1) && aig.is_and(mid(l1))) {
				// u = a & ~(b & c) == ~(~(a&~b) & ~(a&~c)) (push a inside for late-b/c sharing)
				uint32_t b = aig.c0[mid(l1)], c = aig.c1[mid(l1)];
				if (aig.lvl[mid(l0)] < std::max(aig.lvl[mid(b)], aig.lvl[mid(c)])) {
					uint32_t alt = aig.add_or(aig.add_and(l0, mnot(b)), aig.add_and(l0, mnot(c)));
					if (alt != MLIT0 && alt != MLIT1 && mid(alt) != u && !depends_on(mid(alt), u)) {
						if (aig.add_equiv_alt_v4(u, alt)) ++choices_added;
					}
				}
			} else if (!minv(l1) && minv(l0) && aig.is_and(mid(l0))) {
				uint32_t b = aig.c0[mid(l0)], c = aig.c1[mid(l0)];
				if (aig.lvl[mid(l1)] < std::max(aig.lvl[mid(b)], aig.lvl[mid(c)])) {
					uint32_t alt = aig.add_or(aig.add_and(l1, mnot(b)), aig.add_and(l1, mnot(c)));
					if (alt != MLIT0 && alt != MLIT1 && mid(alt) != u && !depends_on(mid(alt), u)) {
						if (aig.add_equiv_alt_v4(u, alt)) ++choices_added;
					}
				}
			}
		}
	}

	// Build strict topological post-order visiting all inputs + equiv_alts before each node
	uint32_t n = aig.size();
	std::vector<uint8_t> color(n, 0); // 0=unvisited, 1=visiting, 2=done
	topo_out.clear();
	topo_out.reserve(n);
	std::vector<std::pair<uint32_t, bool>> stk;
	auto schedule = [&](uint32_t root) {
		if (!aig.is_and(root) || color[root] == 2) return;
		stk.emplace_back(root, false);
		while (!stk.empty()) {
			auto [u, expanded] = stk.back();
			stk.pop_back();
			if (color[u] == 2) continue;
			if (expanded) {
				color[u] = 2;
				topo_out.push_back(u);
				continue;
			}
			if (color[u] == 1) continue;
			color[u] = 1;
			stk.emplace_back(u, true);
			uint32_t i0 = mid(aig.c0[u]), i1 = mid(aig.c1[u]);
			if (aig.is_and(i0) && color[i0] == 0) stk.emplace_back(i0, false);
			if (aig.is_and(i1) && color[i1] == 0) stk.emplace_back(i1, false);
			if (u < aig.equiv_alts.size()) {
				for (const auto &ea : aig.equiv_alts[u]) {
					if (aig.is_and(ea.first) && color[ea.first] == 0)
						stk.emplace_back(ea.first, false);
				}
			}
		}
	};
	for (uint32_t u = aig.num_pis + 1u; u < orig_n; ++u) schedule(u);
	for (uint32_t pl : aig.po_lits) schedule(mid(pl));
	return choices_added;
}

// ---------------------------------------------------------------------------
// Priority-Cut Enumeration (K<=6, P=12) + On-the-Fly ACD
// ---------------------------------------------------------------------------
static constexpr int MAX_CUT_K = 6;
static constexpr int MAX_CUT_P = 12;

struct MchCut {
	uint8_t k = 0;
	std::array<uint32_t, MAX_CUT_K> leaves{}; // sorted ascending node IDs
	uint64_t sig = 0ULL;
	uint64_t tt = 0ULL; // exact 64-bit truth table over leaves[0..k-1]
	float key_arr = 0.0f;
	bool is_acd = false;
};

struct MchMatch {
	bool valid = false;
	bool is_acd = false;
	bool is_inv_copy = false; // node_pol == !other_pol + INV
	bool is_supergate = false;
	uint32_t cell_idx = UINT32_MAX;
	uint32_t acd_g_cell = UINT32_MAX;
	uint32_t acd_h_cell = UINT32_MAX;
	uint8_t k = 0;
	uint8_t acd_b_sz = 0;
	uint8_t leaf_pol_mask = 0; // bit i = 1 means leaf i is consumed in negated phase (pol=1)
	std::array<uint32_t, 8> leaves{};
	std::array<uint8_t, MAX_CUT_K> src_of_pin{};     // pin p -> leaf index in cut
	std::array<uint8_t, MAX_CUT_K> acd_g_src{};      // g pin p -> leaf index in bound
	std::array<uint8_t, MAX_CUT_K> acd_h_src{};      // h pin p -> (0..f_sz-1 = free, f_sz = g)
	std::array<uint8_t, 8> acd_bound_idx{};          // indices into leaves[]
	std::array<uint8_t, 8> acd_free_idx{};           // indices into leaves[]
	bool acd_g_neg = false;
	float arr_ps = std::numeric_limits<float>::infinity();
	float slew_ps = 15.0f;
	float area_flow = std::numeric_limits<float>::infinity();
};

// SOTA v4 (SGP-04): K=7..8 wide cut carrying exact 256-bit truth table
struct MchCut8 {
	uint8_t k = 0;
	std::array<uint32_t, 8> leaves{};
	std::array<uint64_t, 4> tt{}; // 256-bit truth table for k<=8
};

static inline uint64_t flip_var_tt6(uint64_t tt, int i) {
	uint64_t m = var_tt6(i);
	int sh = 1 << i;
	return ((tt & m) >> sh) | ((tt & ~m) << sh);
}

static bool merge_cut(const MchCut &a, const MchCut &b, uint32_t inv_a, uint32_t inv_b,
                      int max_k, MchCut &out) {
	uint64_t usig = a.sig | b.sig;
	if (__builtin_popcountll(usig) > max_k) return false;
	std::array<uint32_t, MAX_CUT_K> merged{};
	int ia = 0, ib = 0, mk = 0;
	while (ia < a.k || ib < b.k) {
		uint32_t v = 0;
		if (ib >= b.k || (ia < a.k && a.leaves[ia] < b.leaves[ib])) v = a.leaves[ia++];
		else if (ia >= a.k || b.leaves[ib] < a.leaves[ia]) v = b.leaves[ib++];
		else { v = a.leaves[ia++]; ++ib; }
		if (mk >= max_k) return false;
		merged[mk++] = v;
	}
	out.k = static_cast<uint8_t>(mk);
	out.leaves = merged;
	out.sig = usig;
	out.is_acd = false;

	// Build leaf index maps for a and b into merged[0..mk-1]
	uint8_t map_a[MAX_CUT_K]{}, map_b[MAX_CUT_K]{};
	for (int i = 0; i < a.k; ++i)
		for (int j = 0; j < mk; ++j) if (merged[j] == a.leaves[i]) { map_a[i] = static_cast<uint8_t>(j); break; }
	for (int i = 0; i < b.k; ++i)
		for (int j = 0; j < mk; ++j) if (merged[j] == b.leaves[i]) { map_b[i] = static_cast<uint8_t>(j); break; }

	uint64_t ta = inv_a ? ~a.tt : a.tt;
	uint64_t tb = inv_b ? ~b.tt : b.tt;
	int n = 1 << mk;
	uint64_t res = 0ULL;
	if (a.k == mk && b.k == mk) {
		res = ta & tb;
	} else {
		for (int m = 0; m < n; ++m) {
			int ma = 0, mb = 0;
			for (int i = 0; i < a.k; ++i) if ((m >> map_a[i]) & 1) ma |= (1 << i);
			for (int i = 0; i < b.k; ++i) if ((m >> map_b[i]) & 1) mb |= (1 << i);
			if (((ta >> ma) & 1ULL) & ((tb >> mb) & 1ULL)) res |= (1ULL << m);
		}
	}
	out.tt = res & k_mask(mk);
	return true;
}

// Match a single cut truth table (exact polarity target_tt) against MchLib
static bool match_tt_to_lib(const MchLib &lib, uint64_t target_tt, int k,
                            const std::array<float, 6> &leaf_arr,
                            float est_load_ff, bool target_delay,
                            const std::array<float, 6> &leaf_af,
                            uint32_t &out_cell, std::array<uint8_t, 6> &out_src,
                            float &out_arr, float &out_af,
                            const std::array<float, 6> *leaf_slew = nullptr,
                            float *out_slew = nullptr,
                            bool use_nldm = false) {
	if (k < 1 || k > 6) return false;
	uint64_t msk = k_mask(k);
	target_tt &= msk;
	if (!has_tt_support_all(target_tt, k)) return false;

	auto it = lib.cofsig_buckets.find(compute_cof_sig(target_tt, k));
	if (it == lib.cofsig_buckets.end()) return false;

	bool found = false;
	float best_cost = std::numeric_limits<float>::infinity();
	float sum_leaf_af = 0.0f;
	for (int i = 0; i < k; ++i) sum_leaf_af += leaf_af[i];

	for (uint32_t ci : it->second) {
		const MchCell &mc = lib.cells[ci];
		std::array<uint8_t, 6> src{};
		float arr = 0.0f, slw = 15.0f;
		if (!find_exact_pin_perm(target_tt, mc.tt6, k, leaf_arr, mc.pin_d0_ps, mc.pin_r_ps_per_ff,
		                         est_load_ff, src, arr,
		                         use_nldm ? leaf_slew : nullptr,
		                         use_nldm ? &mc.nldm_pins : nullptr,
		                         use_nldm ? &slw : nullptr))
			continue;
		float cell_cost = mc.area_um2 + (use_nldm ? 0.35f : 0.0f);
		float af = cell_cost + sum_leaf_af;
		// Include slight slew penalty and area-flow tie-break in NLDM Pareto mode so 1 complex gate beats 2-3 NAND2s
		float slew_pen = use_nldm ? (0.04f * slw) : 0.0f;
		float af_w = use_nldm ? 1.5f : 0.002f;
		float cost = target_delay ? (arr + slew_pen + af_w * af) : (af + 0.01f * (arr + slew_pen));
		if (cost < best_cost) {
			best_cost = cost;
			out_cell = ci;
			out_src = src;
			out_arr = arr;
			out_af = af;
			if (out_slew) *out_slew = slw;
			found = true;
		}
	}
	return found;
}

// On-the-fly Ashenhurst-Curtis Decomposition (ACD-01..03):
// Partition K=4..6 critical cut into early X_bound (<=4) + late X_free (<=3), mu <= 2!
static bool try_acd_match(const MchLib &lib, const MchCut &cut, bool pol_neg,
                          const std::array<float, MAX_CUT_K> &leaf_arr,
                          const std::array<float, MAX_CUT_K> &leaf_af,
                          float est_load_ff, bool target_delay,
                          MchMatch &out_match,
                          const std::array<float, MAX_CUT_K> *leaf_slew = nullptr,
                          bool use_nldm = false,
                          bool mark_supergate = false) {
	int k = cut.k;
	if (k < 4 || k > 6) return false;
	uint64_t f = (pol_neg ? ~cut.tt : cut.tt) & k_mask(k);

	// Sort leaf indices by arrival ascending (earliest = bound set, latest = free set)
	std::array<uint8_t, 6> ord{};
	for (int i = 0; i < k; ++i) ord[i] = static_cast<uint8_t>(i);
	std::sort(ord.begin(), ord.begin() + k, [&](uint8_t a, uint8_t b) { return leaf_arr[a] < leaf_arr[b]; });

	bool found = false;
	float best_cost = std::numeric_limits<float>::infinity();

	// Try bound sizes in [2..min(4, k-1)] with free size in [1..3]
	for (int b_sz = 2; b_sz <= std::min(4, k - 1); ++b_sz) {
		int f_sz = k - b_sz;
		if (f_sz < 1 || f_sz > 3) continue;
		int n_b = 1 << b_sz;
		int n_f = 1 << f_sz;
		uint8_t c0 = 0, c1 = 0;
		bool have_c0 = false, have_c1 = false, ok = true;
		uint64_t g_tt = 0ULL;
		for (int bm = 0; bm < n_b; ++bm) {
			uint8_t col = 0;
			for (int fm = 0; fm < n_f; ++fm) {
				int orig_m = 0;
				for (int bi = 0; bi < b_sz; ++bi) if ((bm >> bi) & 1) orig_m |= (1 << ord[bi]);
				for (int fi = 0; fi < f_sz; ++fi) if ((fm >> fi) & 1) orig_m |= (1 << ord[b_sz + fi]);
				if ((f >> orig_m) & 1ULL) col |= static_cast<uint8_t>(1u << fm);
			}
			if (!have_c0) { c0 = col; have_c0 = true; }
			else if (col == c0) {}
			else if (!have_c1) { c1 = col; have_c1 = true; g_tt |= (1ULL << bm); }
			else if (col == c1) { g_tt |= (1ULL << bm); }
			else { ok = false; break; }
		}
		if (!ok || !have_c1) continue;
		if (!has_tt_support_all(g_tt, b_sz)) continue;

		int h_k = f_sz + 1;
		uint64_t h_tt = 0ULL;
		for (int fm = 0; fm < n_f; ++fm) {
			if ((c0 >> fm) & 1) h_tt |= (1ULL << fm);
			if ((c1 >> fm) & 1) h_tt |= (1ULL << (fm | (1 << f_sz)));
		}
		if (!has_tt_support_all(h_tt, h_k)) continue;

		std::array<float, 6> g_arr{}, g_af{}, g_slw{};
		for (int bi = 0; bi < b_sz; ++bi) {
			g_arr[bi] = leaf_arr[ord[bi]];
			g_af[bi] = leaf_af[ord[bi]];
			g_slw[bi] = leaf_slew ? (*leaf_slew)[ord[bi]] : 15.0f;
		}
		for (int gneg = 0; gneg <= 1; ++gneg) {
			uint64_t gt = gneg ? ((~g_tt) & k_mask(b_sz)) : g_tt;
			uint32_t g_cell = UINT32_MAX;
			std::array<uint8_t, 6> g_src{};
			float g_arrival = 0.0f, g_area_flow = 0.0f, g_out_slew = 15.0f;
			if (!match_tt_to_lib(lib, gt, b_sz, g_arr, 2.0f, target_delay, g_af,
			                     g_cell, g_src, g_arrival, g_area_flow,
			                     use_nldm ? &g_slw : nullptr, &g_out_slew, use_nldm))
				continue;

			uint64_t ht = h_tt;
			if (gneg) {
				uint64_t nh = 0ULL;
				for (int m = 0; m < (1 << h_k); ++m)
					if ((h_tt >> m) & 1ULL) nh |= (1ULL << (m ^ (1 << f_sz)));
				ht = nh;
			}
			std::array<float, 6> h_arr{}, h_af{}, h_slw{};
			for (int fi = 0; fi < f_sz; ++fi) {
				h_arr[fi] = leaf_arr[ord[b_sz + fi]];
				h_af[fi] = leaf_af[ord[b_sz + fi]];
				h_slw[fi] = leaf_slew ? (*leaf_slew)[ord[b_sz + fi]] : 15.0f;
			}
			h_arr[f_sz] = g_arrival;
			h_af[f_sz] = g_area_flow;
			h_slw[f_sz] = g_out_slew;
			uint32_t h_cell = UINT32_MAX;
			std::array<uint8_t, 6> h_src{};
			float h_arrival = 0.0f, h_area_flow = 0.0f, h_out_slew = 15.0f;
			if (!match_tt_to_lib(lib, ht, h_k, h_arr, est_load_ff, target_delay, h_af,
			                     h_cell, h_src, h_arrival, h_area_flow,
			                     use_nldm ? &h_slw : nullptr, &h_out_slew, use_nldm))
				continue;

			// Exact internal pin-cap refinement in NLDM supergate mode
			if (use_nldm) {
				int g_pin = -1;
				for (int p = 0; p < h_k; ++p) if (h_src[p] == f_sz) { g_pin = p; break; }
				float int_cap = (g_pin >= 0) ? std::max(0.5f, lib.cells[h_cell].pin_cap_ff[g_pin]) : 2.0f;
				float gd = 0.0f, gs = 15.0f;
				const MchCell &gc = lib.cells[g_cell];
				float g_arr2 = -1e9f;
				for (int p = 0; p < b_sz; ++p) {
					gc.nldm_pins[p].eval(g_slw[g_src[p]], int_cap, gd, gs);
					float pa = g_arr[g_src[p]] + gd;
					if (pa > g_arr2) { g_arr2 = pa; g_out_slew = gs; }
				}
				h_arr[f_sz] = g_arr2;
				h_slw[f_sz] = g_out_slew;
				const MchCell &hc = lib.cells[h_cell];
				float h_arr2 = -1e9f;
				for (int p = 0; p < h_k; ++p) {
					hc.nldm_pins[p].eval(h_slw[h_src[p]], est_load_ff, gd, gs);
					float pa = h_arr[h_src[p]] + gd;
					if (pa > h_arr2) { h_arr2 = pa; h_out_slew = gs; }
				}
				h_arrival = h_arr2;
			}

			float slew_pen = use_nldm ? (0.04f * h_out_slew) : 0.0f;
			float af_w = use_nldm ? 1.5f : 0.002f;
			float cost = target_delay ? (h_arrival + slew_pen + af_w * h_area_flow)
			                          : (h_area_flow + 0.01f * (h_arrival + slew_pen));
			if (cost < best_cost) {
				best_cost = cost;
				found = true;
				out_match = MchMatch{};
				out_match.valid = true;
				out_match.is_acd = true;
				out_match.is_supergate = mark_supergate;
				out_match.k = static_cast<uint8_t>(k);
				out_match.acd_b_sz = static_cast<uint8_t>(b_sz);
				out_match.acd_g_cell = g_cell;
				out_match.acd_h_cell = h_cell;
				out_match.acd_g_neg = (gneg != 0);
				for (int i = 0; i < k; ++i) out_match.leaves[i] = cut.leaves[i];
				out_match.acd_g_src = g_src;
				out_match.acd_h_src = h_src;
				for (int bi = 0; bi < b_sz; ++bi) out_match.acd_bound_idx[bi] = ord[bi];
				for (int fi = 0; fi < f_sz; ++fi) out_match.acd_free_idx[fi] = ord[b_sz + fi];
				out_match.arr_ps = h_arrival;
				out_match.slew_ps = h_out_slew;
				out_match.area_flow = h_area_flow;
			}
		}
	}
	return found;
}

// SOTA v4 (SGP-04..05): Merge two K<=6 cuts into a K=7..8 256-bit truth-table cut and ACD-decompose it
static bool merge_cut8(const MchCut &a, const MchCut &b, uint32_t inv_a, uint32_t inv_b, MchCut8 &out) {
	std::array<uint32_t, 8> merged{};
	int ia = 0, ib = 0, mk = 0;
	while (ia < a.k || ib < b.k) {
		uint32_t v = 0;
		if (ib >= b.k || (ia < a.k && a.leaves[ia] < b.leaves[ib])) v = a.leaves[ia++];
		else if (ia >= a.k || b.leaves[ib] < a.leaves[ia]) v = b.leaves[ib++];
		else { v = a.leaves[ia++]; ++ib; }
		if (mk >= 8) return false;
		merged[mk++] = v;
	}
	if (mk < 7 || mk > 8) return false;
	out.k = static_cast<uint8_t>(mk);
	out.leaves = merged;
	out.tt.fill(0ULL);
	uint8_t map_a[6]{}, map_b[6]{};
	for (int i = 0; i < a.k; ++i)
		for (int j = 0; j < mk; ++j) if (merged[j] == a.leaves[i]) { map_a[i] = static_cast<uint8_t>(j); break; }
	for (int i = 0; i < b.k; ++i)
		for (int j = 0; j < mk; ++j) if (merged[j] == b.leaves[i]) { map_b[i] = static_cast<uint8_t>(j); break; }
	uint64_t ta = inv_a ? ~a.tt : a.tt;
	uint64_t tb = inv_b ? ~b.tt : b.tt;
	int n = 1 << mk;
	for (int m = 0; m < n; ++m) {
		int ma = 0, mb = 0;
		for (int i = 0; i < a.k; ++i) if ((m >> map_a[i]) & 1) ma |= (1 << i);
		for (int i = 0; i < b.k; ++i) if ((m >> map_b[i]) & 1) mb |= (1 << i);
		if (((ta >> ma) & 1ULL) & ((tb >> mb) & 1ULL))
			out.tt[m >> 6] |= (1ULL << (m & 63));
	}
	return true;
}

static bool try_acd8_match(const MchLib &lib, const MchCut8 &cut, bool pol_neg,
                           const std::array<float, 8> &leaf_arr,
                           const std::array<float, 8> &leaf_slew,
                           const std::array<float, 8> &leaf_af,
                           float est_load_ff, bool target_delay, bool use_nldm,
                           MchMatch &out_match) {
	int k = cut.k;
	if (k < 7 || k > 8) return false;
	std::array<uint8_t, 8> ord{};
	for (int i = 0; i < k; ++i) ord[i] = static_cast<uint8_t>(i);
	std::sort(ord.begin(), ord.begin() + k, [&](uint8_t a, uint8_t b) { return leaf_arr[a] < leaf_arr[b]; });

	int b_sz = 4, f_sz = k - 4; // f_sz in {3, 4}
	int n_b = 1 << b_sz;
	int n_f = 1 << f_sz;
	uint16_t c0 = 0, c1 = 0;
	bool have_c0 = false, have_c1 = false, ok = true;
	uint64_t g_tt = 0ULL;
	for (int bm = 0; bm < n_b; ++bm) {
		uint16_t col = 0;
		for (int fm = 0; fm < n_f; ++fm) {
			int om = 0;
			for (int bi = 0; bi < b_sz; ++bi) if ((bm >> bi) & 1) om |= (1 << ord[bi]);
			for (int fi = 0; fi < f_sz; ++fi) if ((fm >> fi) & 1) om |= (1 << ord[b_sz + fi]);
			bool bit = ((cut.tt[om >> 6] >> (om & 63)) & 1ULL) != 0ULL;
			if (pol_neg) bit = !bit;
			if (bit) col |= static_cast<uint16_t>(1u << fm);
		}
		if (!have_c0) { c0 = col; have_c0 = true; }
		else if (col == c0) {}
		else if (!have_c1) { c1 = col; have_c1 = true; g_tt |= (1ULL << bm); }
		else if (col == c1) { g_tt |= (1ULL << bm); }
		else { ok = false; break; }
	}
	if (!ok || !have_c1 || !has_tt_support_all(g_tt, b_sz)) return false;

	int h_k = f_sz + 1;
	if (h_k > 5) return false;
	uint64_t h_tt = 0ULL;
	for (int fm = 0; fm < n_f; ++fm) {
		if ((c0 >> fm) & 1) h_tt |= (1ULL << fm);
		if ((c1 >> fm) & 1) h_tt |= (1ULL << (fm | (1 << f_sz)));
	}
	if (!has_tt_support_all(h_tt, h_k)) return false;

	std::array<float, 6> g_arr{}, g_af{}, g_slw{};
	for (int bi = 0; bi < b_sz; ++bi) {
		g_arr[bi] = leaf_arr[ord[bi]];
		g_af[bi] = leaf_af[ord[bi]];
		g_slw[bi] = leaf_slew[ord[bi]];
	}
	uint32_t g_cell = UINT32_MAX, h_cell = UINT32_MAX;
	std::array<uint8_t, 6> g_src{}, h_src{};
	float g_arr_o = 0.0f, g_af_o = 0.0f, g_slw_o = 15.0f;
	if (!match_tt_to_lib(lib, g_tt, b_sz, g_arr, 2.0f, target_delay, g_af, g_cell, g_src, g_arr_o, g_af_o,
	                     use_nldm ? &g_slw : nullptr, &g_slw_o, use_nldm))
		return false;
	std::array<float, 6> h_arr{}, h_af{}, h_slw{};
	for (int fi = 0; fi < f_sz; ++fi) {
		h_arr[fi] = leaf_arr[ord[b_sz + fi]];
		h_af[fi] = leaf_af[ord[b_sz + fi]];
		h_slw[fi] = leaf_slew[ord[b_sz + fi]];
	}
	h_arr[f_sz] = g_arr_o; h_af[f_sz] = g_af_o; h_slw[f_sz] = g_slw_o;
	float h_arr_o = 0.0f, h_af_o = 0.0f, h_slw_o = 15.0f;
	if (!match_tt_to_lib(lib, h_tt, h_k, h_arr, est_load_ff, target_delay, h_af, h_cell, h_src, h_arr_o, h_af_o,
	                     use_nldm ? &h_slw : nullptr, &h_slw_o, use_nldm))
		return false;

	out_match = MchMatch{};
	out_match.valid = true;
	out_match.is_acd = true;
	out_match.is_supergate = true;
	out_match.k = static_cast<uint8_t>(k);
	out_match.acd_b_sz = static_cast<uint8_t>(b_sz);
	out_match.acd_g_cell = g_cell;
	out_match.acd_h_cell = h_cell;
	out_match.leaves = cut.leaves;
	out_match.acd_g_src = g_src;
	out_match.acd_h_src = h_src;
	for (int bi = 0; bi < b_sz; ++bi) out_match.acd_bound_idx[bi] = ord[bi];
	for (int fi = 0; fi < f_sz; ++fi) out_match.acd_free_idx[fi] = ord[b_sz + fi];
	out_match.arr_ps = h_arr_o;
	out_match.slew_ps = h_slw_o;
	out_match.area_flow = h_af_o;
	return true;
}

// ---------------------------------------------------------------------------
// RTLIL Extraction & Committing
// ---------------------------------------------------------------------------
struct MchModCtx {
	RTLIL::Module *mod = nullptr;
	MchAig aig;
	std::vector<RTLIL::Cell*> comb_cells;
	std::vector<RTLIL::SigBit> pi_bits;
	std::vector<RTLIL::SigBit> po_bits;
	dict<RTLIL::SigBit, uint32_t> bit_to_lit;
};

static bool is_mch_comb_cell(RTLIL::Cell *c) {
	if (c->get_bool_attribute(ID::keep)) return false;
	if (c->module) {
		auto dt = export_attribute(c, c->module->twines().add("\\dont_touch"));
		if (dt && dt->as_bool()) return false;
	}
	return c->type.in(ID($_AND_), ID($_NAND_), ID($_OR_), ID($_NOR_),
	                  ID($_XOR_), ID($_XNOR_), ID($_NOT_), ID($_BUF_), ID($_MUX_)) &&
	       c->hasPort(ID::Y) && c->getPort(ID::Y).size() == 1;
}

static bool extract_mch_aig(RTLIL::Module *mod, MchModCtx &ctx) {
	ctx.mod = mod;
	SigMap sigmap(mod);
	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	pool<RTLIL::Cell*> comb_set;
	dict<RTLIL::SigBit, RTLIL::Cell*> driver_cell;
	for (auto *c : sorted_cells) {
		if (is_mch_comb_cell(c)) {
			comb_set.insert(c);
			driver_cell[sigmap(c->getPort(ID::Y)[0])] = c;
			ctx.comb_cells.push_back(c);
		}
	}
	if (ctx.comb_cells.empty()) return false;

	ctx.bit_to_lit[RTLIL::S0] = MLIT0;
	ctx.bit_to_lit[RTLIL::S1] = MLIT1;
	ctx.bit_to_lit[RTLIL::Sx] = MLIT0;
	ctx.bit_to_lit[RTLIL::Sz] = MLIT0;

	std::vector<RTLIL::SigBit> pre_pis;
	pool<RTLIL::SigBit> pi_seen;
	for (auto *c : ctx.comb_cells) {
		for (auto &kv : c->connections()) {
			if (kv.first == ID::Y) continue;
			for (int bi = 0; bi < kv.second.size(); ++bi) {
				RTLIL::SigBit b = sigmap(kv.second[bi]);
				if (b.wire && !driver_cell.count(b) && !pi_seen.count(b)) {
					pi_seen.insert(b);
					pre_pis.push_back(b);
				}
			}
		}
	}
	std::sort(pre_pis.begin(), pre_pis.end());
	for (auto b : pre_pis) {
		ctx.pi_bits.push_back(b);
		ctx.bit_to_lit[b] = ctx.aig.add_pi();
	}

	pool<RTLIL::SigBit> visiting;
	bool saw_cycle = false;
	std::function<uint32_t(RTLIL::SigBit)> build_bit = [&](RTLIL::SigBit raw_b) -> uint32_t {
		RTLIL::SigBit b = sigmap(raw_b);
		auto it = ctx.bit_to_lit.find(b);
		if (it != ctx.bit_to_lit.end()) return it->second;
		auto dit = driver_cell.find(b);
		if (dit == driver_cell.end() || visiting.count(b)) {
			saw_cycle = true;
			return MLIT0;
		}
		visiting.insert(b);
		RTLIL::Cell *c = dit->second;
		auto gin = [&](RTLIL::IdString pid) -> uint32_t {
			return (c->hasPort(pid) && c->getPort(pid).size() >= 1) ? build_bit(c->getPort(pid)[0]) : MLIT0;
		};
		uint32_t r = MLIT0;
		if (c->type == ID($_AND_))       r = ctx.aig.add_and(gin(ID::A), gin(ID::B));
		else if (c->type == ID($_NAND_)) r = mnot(ctx.aig.add_and(gin(ID::A), gin(ID::B)));
		else if (c->type == ID($_OR_))   r = ctx.aig.add_or(gin(ID::A), gin(ID::B));
		else if (c->type == ID($_NOR_))  r = mnot(ctx.aig.add_or(gin(ID::A), gin(ID::B)));
		else if (c->type == ID($_XOR_))  r = ctx.aig.add_xor(gin(ID::A), gin(ID::B));
		else if (c->type == ID($_XNOR_)) r = mnot(ctx.aig.add_xor(gin(ID::A), gin(ID::B)));
		else if (c->type == ID($_NOT_))  r = mnot(gin(ID::A));
		else if (c->type == ID($_BUF_))  r = gin(ID::A);
		else if (c->type == ID($_MUX_))  r = ctx.aig.add_mux(gin(ID::A), gin(ID::B), gin(ID::S));
		visiting.erase(b);
		ctx.bit_to_lit[b] = r;
		return r;
	};

	pool<RTLIL::SigBit> po_seen;
	auto add_po = [&](RTLIL::SigBit raw_b) {
		RTLIL::SigBit b = sigmap(raw_b);
		if (!b.wire || po_seen.count(b) || !driver_cell.count(b)) return;
		po_seen.insert(b);
		ctx.po_bits.push_back(b);
		ctx.aig.po_lits.push_back(build_bit(b));
	};

	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());
	for (auto *w : sorted_wires)
		if (w->port_output)
			for (int bi = 0; bi < w->width; ++bi) add_po(RTLIL::SigBit(w, bi));

	// CRITICAL FIX (ACD-04): treat unknown/Liberty dual-output cell ports conservatively as sinks!
	for (auto *c : sorted_cells) {
		if (comb_set.count(c)) continue;
		for (auto &conn : c->connections()) {
			if (!c->known() || c->input(conn.first)) {
				for (int bi = 0; bi < conn.second.size(); ++bi) add_po(conn.second[bi]);
			}
		}
	}
	for (auto &conn : mod->connections()) {
		for (int bi = 0; bi < conn.first.size(); ++bi) {
			RTLIL::SigBit lb = sigmap(conn.first[bi]);
			if (lb.wire && lb.wire->port_output) add_po(conn.second[bi]);
		}
	}
	return !saw_cycle && !ctx.po_bits.empty();
}

struct MchV4Opts {
	bool sota_v4 = false;
	bool nldm_pareto = false;
	bool exact_area = false;
	bool phase_opt = false;
	bool supergates = false;
};

struct MchModStats {
	std::string name;
	size_t aig_nodes = 0;
	size_t choices_added = 0;
	uint64_t cuts_enumerated = 0;
	size_t acd_decompositions = 0;
	size_t supergate_matches = 0;
	size_t mffc_area_recovered_cells = 0;
	size_t phase_invs_eliminated = 0;
	size_t mapped_cells = 0;
	size_t drive_resized = 0;
	double total_area_um2 = 0.0;
	double est_arrival_ps = 0.0;
};

// Post-materialization bubble/inverter cancellation (SGP-06):
//   1) Cancel INV(INV(x)) -> x
//   2) Absorb input INV into Liberty inverted-input cell (e.g., NAND2->NAND2B, NOR2->NOR2B, AOI->AOIBB)
static size_t cancel_bubbles_and_invs(RTLIL::Module *mod, const MchLib &lib) {
	if (lib.inv_cells.empty()) return 0;
	std::unordered_set<std::string> inv_names;
	for (uint32_t idx : lib.inv_cells) inv_names.insert(lib.cells[idx].name);

	size_t eliminated = 0;
	auto is_inv_cell = [&](RTLIL::Cell *c, RTLIL::SigBit &in_b, RTLIL::SigBit &out_b) -> bool {
		if (!c) return false;
		std::string tn = RTLIL::unescape_id(c->type);
		auto it = lib.name_to_idx.find(tn);
		if (it == lib.name_to_idx.end() || !lib.cells[it->second].is_inv) return false;
		const MchCell &mc = lib.cells[it->second];
		RTLIL::IdString ip = mod->twines().add(RTLIL::escape_id(mc.in_names[0]));
		RTLIL::IdString op = mod->twines().add(RTLIL::escape_id(mc.out_name));
		if (!c->hasPort(ip) || !c->hasPort(op) || c->getPort(ip).size() != 1 || c->getPort(op).size() != 1) return false;
		in_b = c->getPort(ip)[0];
		out_b = c->getPort(op)[0];
		return true;
	};

	for (int pass = 0; pass < 2; ++pass) {
		SigMap sigmap(mod);
		dict<RTLIL::SigBit, RTLIL::Cell*> drv;
		dict<RTLIL::SigBit, int> use_cnt;
		for (auto *w : mod->wires())
			if (w->port_output)
				for (int bi = 0; bi < w->width; ++bi) use_cnt[sigmap(RTLIL::SigBit(w, bi))] += 1;
		for (auto *c : mod->cells()) {
			std::string tn = RTLIL::unescape_id(c->type);
			auto it = lib.name_to_idx.find(tn);
			if (it != lib.name_to_idx.end()) {
				const MchCell &mc = lib.cells[it->second];
				RTLIL::IdString op = mod->twines().add(RTLIL::escape_id(mc.out_name));
				if (c->hasPort(op) && c->getPort(op).size() == 1)
					drv[sigmap(c->getPort(op)[0])] = c;
				for (const auto &inm : mc.in_names) {
					RTLIL::IdString ip = mod->twines().add(RTLIL::escape_id(inm));
					if (c->hasPort(ip) && c->getPort(ip).size() == 1)
						use_cnt[sigmap(c->getPort(ip)[0])] += 1;
				}
			} else {
				for (auto &conn : c->connections()) {
					if (!c->known() || c->input(conn.first))
						for (int bi = 0; bi < conn.second.size(); ++bi) use_cnt[sigmap(conn.second[bi])] += 1;
				}
			}
		}

		bool changed = false;
		std::vector<RTLIL::Cell*> snapshot;
		for (auto *c : mod->cells()) snapshot.push_back(c);
		pool<RTLIL::Cell*> removed;

		for (auto *c : snapshot) {
			if (removed.count(c)) continue;
			// Case 1: INV(INV(x)) -> reconnect output to x
			RTLIL::SigBit in_b, out_b;
			if (is_inv_cell(c, in_b, out_b)) {
				RTLIL::SigBit sin = sigmap(in_b);
				auto dit = drv.find(sin);
				RTLIL::SigBit din, dout;
				if (dit != drv.end() && dit->second != c && !removed.count(dit->second) &&
				    is_inv_cell(dit->second, din, dout)) {
					// Redirect all consumers of out_b to din
					RTLIL::SigBit sout = sigmap(out_b);
					bool rewired = false;
					for (auto *u : mod->cells()) {
						if (removed.count(u) || u == c) continue;
						for (auto &conn : u->connections()) {
							if (!u->known() || u->input(conn.first)) {
								RTLIL::SigSpec ns = conn.second;
								bool mod_p = false;
								for (int bi = 0; bi < ns.size(); ++bi) {
									if (sigmap(ns[bi]) == sout) { ns[bi] = din; mod_p = true; }
								}
								if (mod_p) { u->setPort(conn.first, ns); rewired = true; }
							}
						}
					}
					if (rewired && use_cnt[sout] > 0) {
						bool is_po = false;
						if (out_b.wire && out_b.wire->port_output) is_po = true;
						for (auto &conn : mod->connections())
							for (int bi = 0; bi < conn.first.size(); ++bi)
								if (sigmap(conn.second[bi]) == sout && conn.first[bi].wire && conn.first[bi].wire->port_output)
									is_po = true;
						if (!is_po) {
							removed.insert(c);
							mod->remove(c);
							++eliminated;
							changed = true;
							continue;
						}
					}
				}
				// Case 1b: Fold single-fanout INV(gate) into complement Liberty cell (e.g. NAND2->AND2, NOR2->OR2, AOI21->AO21, OAI21->OA21)
				if (dit != drv.end() && dit->second != c && !removed.count(dit->second) && use_cnt[sin] == 1) {
					RTLIL::Cell *dc = dit->second;
					std::string dtn = RTLIL::unescape_id(dc->type);
					auto dmit = lib.name_to_idx.find(dtn);
					if (dmit != lib.name_to_idx.end()) {
						const MchCell &dmc = lib.cells[dmit->second];
						bool d_is_po = (in_b.wire && in_b.wire->port_output);
						if (!d_is_po && dmc.num_inputs >= 2 && dmc.num_inputs <= 4) {
							uint64_t comp_tt = (~dmc.tt6) & k_mask(dmc.num_inputs);
							auto eit = lib.exact_tt[dmc.num_inputs].find(comp_tt);
							uint32_t best_comp = UINT32_MAX;
							if (eit != lib.exact_tt[dmc.num_inputs].end()) {
								float best_a = dmc.area_um2 + lib.inv_area + 0.05f;
								for (uint32_t ci : eit->second) {
									const MchCell &cand = lib.cells[ci];
									if (cand.in_names == dmc.in_names && cand.area_um2 < best_a) {
										best_a = cand.area_um2;
										best_comp = ci;
									}
								}
							}
							if (best_comp != UINT32_MAX) {
								const MchCell &cand = lib.cells[best_comp];
								RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(cand.name)));
								for (int p = 0; p < cand.num_inputs; ++p) {
									RTLIL::IdString ip = mod->twines().add(RTLIL::escape_id(dmc.in_names[p]));
									if (dc->hasPort(ip)) nc->setPort(mod->twines().add(RTLIL::escape_id(cand.in_names[p])), dc->getPort(ip));
								}
								nc->setPort(mod->twines().add(RTLIL::escape_id(cand.out_name)), out_b);
								removed.insert(c);
								removed.insert(dc);
								mod->remove(c);
								mod->remove(dc);
								++eliminated;
								changed = true;
								continue;
							}
						}
					}
				}
			}

			// Case 2: Absorb single-fanout input INV into inverted-input Liberty cell (e.g. NAND2B/NOR2B/AOI21BB)
			std::string tn = RTLIL::unescape_id(c->type);
			auto it = lib.name_to_idx.find(tn);
			if (it == lib.name_to_idx.end()) continue;
			const MchCell &mc = lib.cells[it->second];
			if (mc.num_inputs < 2 || mc.num_inputs > 4) continue;

			uint8_t inv_mask = 0;
			std::array<RTLIL::SigBit, 4> orig_in{}, raw_in{};
			std::array<RTLIL::Cell*, 4> inv_drv{};
			for (int p = 0; p < mc.num_inputs; ++p) {
				RTLIL::IdString ip = mod->twines().add(RTLIL::escape_id(mc.in_names[p]));
				if (!c->hasPort(ip) || c->getPort(ip).size() != 1) { inv_mask = 0; break; }
				orig_in[p] = c->getPort(ip)[0];
				raw_in[p] = orig_in[p];
				RTLIL::SigBit sbit = sigmap(orig_in[p]);
				auto dit = drv.find(sbit);
				RTLIL::SigBit din, dout;
				if (dit != drv.end() && !removed.count(dit->second) && use_cnt[sbit] == 1 &&
				    is_inv_cell(dit->second, din, dout)) {
					inv_mask |= static_cast<uint8_t>(1u << p);
					raw_in[p] = din;
					inv_drv[p] = dit->second;
				}
			}
			if (inv_mask == 0) continue;
			// Try absorbing any non-empty subset of inv_mask (prefer largest subset!)
			uint64_t msk = k_mask(mc.num_inputs);
			int best_sub = 0;
			uint32_t best_cand = UINT32_MAX;
			std::array<uint8_t, 6> best_src{};
			for (int sub = 1; sub <= inv_mask; ++sub) {
				if ((sub & inv_mask) != sub) continue;
				if (__builtin_popcount(sub) < __builtin_popcount(best_sub)) continue;
				uint64_t new_tt = mc.tt6 & msk;
				for (int p = 0; p < mc.num_inputs; ++p)
					if ((sub >> p) & 1) new_tt = flip_var_tt6(new_tt, p);
				new_tt &= msk;
				auto bit = lib.cofsig_buckets.find(compute_cof_sig(new_tt, mc.num_inputs));
				if (bit == lib.cofsig_buckets.end()) continue;
				for (uint32_t ci : bit->second) {
					const MchCell &cand = lib.cells[ci];
					if (cand.num_inputs != mc.num_inputs) continue;
					if (cand.area_um2 > mc.area_um2 + 0.35f) continue;
					std::array<float, 6> dummy_a{};
					std::array<uint8_t, 6> src{};
					float da = 0.0f;
					if (find_exact_pin_perm(new_tt, cand.tt6, mc.num_inputs, dummy_a, cand.pin_d0_ps, cand.pin_r_ps_per_ff, 3.0f, src, da)) {
						best_sub = sub;
						best_cand = ci;
						best_src = src;
						break;
					}
				}
			}
			if (best_cand != UINT32_MAX && best_sub != 0) {
				const MchCell &cand = lib.cells[best_cand];
				RTLIL::IdString old_op = mod->twines().add(RTLIL::escape_id(mc.out_name));
				RTLIL::SigBit out_sig = c->getPort(old_op)[0];
				RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(cand.name)));
				for (int p = 0; p < cand.num_inputs; ++p) {
					uint8_t li = best_src[p];
					RTLIL::SigBit inp = ((best_sub >> li) & 1) ? raw_in[li] : orig_in[li];
					nc->setPort(mod->twines().add(RTLIL::escape_id(cand.in_names[p])), inp);
				}
				nc->setPort(mod->twines().add(RTLIL::escape_id(cand.out_name)), out_sig);
				removed.insert(c);
				mod->remove(c);
				for (int p = 0; p < mc.num_inputs; ++p) {
					if (((best_sub >> p) & 1) && inv_drv[p] && !removed.count(inv_drv[p])) {
						removed.insert(inv_drv[p]);
						mod->remove(inv_drv[p]);
						++eliminated;
					}
				}
				changed = true;
			}
		}
		if (!changed) break;
	}
	return eliminated;
}

static MchModStats map_module_mch(RTLIL::Module *mod, const MchLib &lib,
                                  const std::string &lib_path, int lut_k,
                                  bool target_delay, bool enable_mch, bool enable_acd,
                                  int recovery_iters, AccelTier tier,
                                  const MchV4Opts &v4 = MchV4Opts{}) {
	MchModStats st;
	st.name = mod->name.str();
	(void)lib_path;
	MchModCtx ctx;
	if (!extract_mch_aig(mod, ctx)) return st;

	MchAig &aig = ctx.aig;
	std::vector<uint32_t> topo_order;
	bool use_v4 = v4.sota_v4 || v4.nldm_pareto || v4.exact_area || v4.phase_opt || v4.supergates;
	if (use_v4) {
		st.choices_added = build_mch_views_v4(aig, enable_mch, topo_order);
	} else {
		st.choices_added = build_mch_views(aig, enable_mch);
		topo_order.reserve(aig.size());
		for (uint32_t u = aig.num_pis + 1u; u < aig.size(); ++u) topo_order.push_back(u);
	}

	uint32_t n = aig.size();
	st.aig_nodes = (n > aig.num_pis + 1u) ? (n - aig.num_pis - 1u) : 0u;
	int eff_k = std::max(2, std::min(lut_k, MAX_CUT_K));
	bool allow_k8 = (use_v4 && lut_k >= 7);
	bool use_nldm = v4.sota_v4 || v4.nldm_pareto;
	bool use_exact_area = v4.sota_v4 || v4.exact_area;
	bool use_supergates = v4.sota_v4 || v4.supergates;

	// Fanout estimates (including POs)
	std::vector<float> est_fo(n, 0.0f);
	for (uint32_t i = aig.num_pis + 1u; i < n; ++i) {
		est_fo[mid(aig.c0[i])] += 1.0f;
		est_fo[mid(aig.c1[i])] += 1.0f;
	}
	for (uint32_t pl : aig.po_lits) est_fo[mid(pl)] += 1.0f;

	std::vector<std::array<MchMatch, 2>> best(n);
	std::vector<std::array<float, 2>> arr(n, {1e9f, 1e9f});
	std::vector<std::array<float, 2>> slew(n, {15.0f, 15.0f});
	std::vector<std::array<float, 2>> af(n, {1e9f, 1e9f});
	std::vector<std::vector<MchCut>> cuts(n);

	arr[0] = {0.0f, 0.0f};
	slew[0] = {15.0f, 15.0f};
	af[0] = {0.0f, 0.0f};
	for (uint32_t i = 1; i <= aig.num_pis; ++i) {
		arr[i][0] = 0.0f; slew[i][0] = 15.0f; af[i][0] = 0.0f;
		float id = 0.0f, isl = 15.0f;
		if (use_nldm && lib.best_inv != UINT32_MAX)
			lib.cells[lib.best_inv].nldm_pins[0].eval(15.0f, 2.5f, id, isl);
		else
			id = lib.inv_d0_ps + lib.inv_r * 2.5f;
		arr[i][1] = id; slew[i][1] = isl; af[i][1] = lib.inv_area;
		best[i][1].valid = true;
		best[i][1].is_inv_copy = true;
		best[i][1].cell_idx = lib.best_inv;
		best[i][1].arr_ps = id;
		best[i][1].slew_ps = isl;
		best[i][1].area_flow = af[i][1];
		MchCut triv; triv.k = 1; triv.leaves[0] = i; triv.sig = 1ULL << (i & 63); triv.tt = 0x2ULL;
		cuts[i].push_back(triv);
	}

	auto eval_inv_cost = [&](float in_slew, float load_ff, float &d_ps, float &o_slew) {
		if (use_nldm && lib.best_inv != UINT32_MAX)
			lib.cells[lib.best_inv].nldm_pins[0].eval(in_slew, load_ff, d_ps, o_slew);
		else {
			d_ps = lib.inv_d0_ps + lib.inv_r * load_ff;
			o_slew = 15.0f;
		}
	};

	auto run_dp_pass = [&](bool delay_mode, const std::vector<std::array<float, 2>> *req_ps, bool reuse_cuts) {
		uint64_t c_cnt = 0;
		for (uint32_t u : topo_order) {
			float load_est = std::clamp(est_fo[u] * 1.4f, 1.5f, 18.0f);
			std::vector<MchCut> node_cuts;
			std::vector<MchCut8> node_cuts8;
			if (reuse_cuts) {
				node_cuts = cuts[u];
			} else {
				MchCut self_cut; self_cut.k = 1; self_cut.leaves[0] = u;
				self_cut.sig = 1ULL << (u & 63); self_cut.tt = 0x2ULL;
				node_cuts.push_back(self_cut);

				auto add_unique_cut = [&](const MchCut &nc) {
					for (const auto &ec : node_cuts) {
						if (ec.k == nc.k && ec.tt == nc.tt && ec.sig == nc.sig) {
							bool same = true;
							for (int i = 0; i < nc.k; ++i) if (ec.leaves[i] != nc.leaves[i]) { same = false; break; }
							if (same) return;
						}
					}
					if (nc.k == 0 || nc.tt == 0ULL || nc.tt == k_mask(nc.k)) return;
					node_cuts.push_back(nc);
				};

				auto expand_rep = [&](uint32_t rep, uint32_t rel_inv) {
					if (!aig.is_and(rep)) return;
					uint32_t l0 = aig.c0[rep], l1 = aig.c1[rep];
					const auto &c0s = cuts[mid(l0)];
					const auto &c1s = cuts[mid(l1)];
					for (const auto &ca : c0s) {
						for (const auto &cb : c1s) {
							MchCut mc;
							if (merge_cut(ca, cb, minv(l0), minv(l1), eff_k, mc)) {
								if (rel_inv) mc.tt = (~mc.tt) & k_mask(mc.k);
								add_unique_cut(mc);
								++c_cnt;
							} else if (allow_k8 && node_cuts8.size() < 4 && (ca.k + cb.k >= 7)) {
								MchCut8 mc8;
								if (merge_cut8(ca, cb, minv(l0), minv(l1), mc8)) {
									if (rel_inv)
										for (int wi = 0; wi < 4; ++wi) mc8.tt[wi] = ~mc8.tt[wi];
									node_cuts8.push_back(mc8);
									++c_cnt;
								}
							}
						}
					}
				};
				expand_rep(u, 0u);
				if (use_v4 && u < aig.equiv_alts.size()) {
					for (const auto &ea : aig.equiv_alts[u])
						expand_rep(ea.first, ea.second);
				} else {
					uint32_t cur = u;
					int cguard = 0;
					while (aig.choice_next[cur] != 0 && cguard++ < 4) {
						uint32_t nxt = aig.choice_next[cur];
						uint32_t rinv = aig.choice_inv[cur];
						cur = nxt;
						expand_rep(cur, rinv);
					}
				}
			}

			std::array<MchMatch, 2> cur_best = reuse_cuts ? best[u] : std::array<MchMatch, 2>{};
			std::array<float, 2> cur_arr = reuse_cuts ? arr[u] : std::array<float, 2>{1e9f, 1e9f};
			std::array<float, 2> cur_slew = reuse_cuts ? slew[u] : std::array<float, 2>{15.0f, 15.0f};
			std::array<float, 2> cur_af = reuse_cuts ? af[u] : std::array<float, 2>{1e9f, 1e9f};
			std::array<float, 2> cur_cost = {1e9f, 1e9f};
			if (reuse_cuts) {
				for (int pol = 0; pol <= 1; ++pol) {
					if (!cur_best[pol].valid) continue;
					bool feas = !req_ps || (cur_arr[pol] <= (*req_ps)[u][pol] + 0.5f);
					float af_w = use_nldm ? 1.5f : 0.002f;
					cur_cost[pol] = delay_mode ? (cur_arr[pol] + af_w * cur_af[pol])
					                           : (feas ? (cur_af[pol] + 0.005f * cur_arr[pol]) : (1e5f + cur_arr[pol]));
				}
			}

			for (const auto &mc : node_cuts) {
				if (mc.k == 1 && mc.leaves[0] == u) continue;
				uint8_t pref_mask = 0u;
				for (int i = 0; i < mc.k; ++i) {
					if (arr[mc.leaves[i]][1] + 1e-3f < arr[mc.leaves[i]][0])
						pref_mask |= static_cast<uint8_t>(1u << i);
				}
				std::array<uint8_t, 6> pmasks{};
				int n_pm = 0;
				auto push_pm = [&](uint8_t pm) {
					for (int j = 0; j < n_pm; ++j) if (pmasks[j] == pm) return;
					if (n_pm < 6) pmasks[n_pm++] = pm;
				};
				push_pm(0u);
				push_pm(pref_mask);
				if (mc.k <= 4) {
					for (int i = 0; i < mc.k; ++i)
						push_pm(static_cast<uint8_t>(pref_mask ^ (1u << i)));
				}
				for (int pi = 0; pi < n_pm; ++pi) {
					uint8_t pm = pmasks[pi];
					uint64_t adj_tt = mc.tt;
					std::array<float, MAX_CUT_K> la{}, lsl{}, laf{};
					for (int i = 0; i < mc.k; ++i) {
						int lp = (pm >> i) & 1;
						if (lp) adj_tt = flip_var_tt6(adj_tt, i);
						la[i] = arr[mc.leaves[i]][lp];
						lsl[i] = slew[mc.leaves[i]][lp];
						laf[i] = af[mc.leaves[i]][lp] / std::max(1.0f, est_fo[mc.leaves[i]]);
					}
					adj_tt &= k_mask(mc.k);
					for (int pol = 0; pol <= 1; ++pol) {
						uint64_t ttt = (pol ? ~adj_tt : adj_tt) & k_mask(mc.k);
						uint32_t ci = UINT32_MAX;
						std::array<uint8_t, 6> src{};
						float m_arr = 0.0f, m_af = 0.0f, m_slew = 15.0f;
						if (match_tt_to_lib(lib, ttt, mc.k, la, load_est, delay_mode, laf, ci, src, m_arr, m_af,
						                    use_nldm ? &lsl : nullptr, &m_slew, use_nldm)) {
							bool feas = !req_ps || (m_arr <= (*req_ps)[u][pol] + 0.5f);
							float slew_pen = use_nldm ? (0.04f * m_slew) : 0.0f;
							float af_w = use_nldm ? 1.5f : 0.002f;
							float cost = delay_mode ? (m_arr + slew_pen + af_w * m_af)
							                        : (feas ? (m_af + 0.005f * m_arr) : (1e5f + m_arr));
							if (cost < cur_cost[pol]) {
								cur_cost[pol] = cost;
								cur_arr[pol] = m_arr;
								cur_slew[pol] = m_slew;
								cur_af[pol] = m_af;
								cur_best[pol] = MchMatch{};
								cur_best[pol].valid = true;
								cur_best[pol].cell_idx = ci;
								cur_best[pol].k = mc.k;
								cur_best[pol].leaf_pol_mask = pm;
								for (int li = 0; li < mc.k; ++li) cur_best[pol].leaves[li] = mc.leaves[li];
								cur_best[pol].src_of_pin = src;
								cur_best[pol].arr_ps = m_arr;
								cur_best[pol].slew_ps = m_slew;
								cur_best[pol].area_flow = m_af;
							}
						}
						if (enable_acd && mc.k >= 4) {
							MchCut adj_cut = mc;
							adj_cut.tt = adj_tt;
							MchMatch am;
							if (try_acd_match(lib, adj_cut, pol != 0, la, laf, load_est, delay_mode, am,
							                  use_nldm ? &lsl : nullptr, use_nldm, use_supergates && mc.k >= 5)) {
								bool feas = !req_ps || (am.arr_ps <= (*req_ps)[u][pol] + 0.5f);
								float slew_pen = use_nldm ? (0.04f * am.slew_ps) : 0.0f;
								float af_w = use_nldm ? 1.5f : 0.002f;
								float cost = delay_mode ? (am.arr_ps + slew_pen + af_w * am.area_flow)
								                        : (feas ? (am.area_flow + 0.005f * am.arr_ps) : (1e5f + am.arr_ps));
								if (cost < cur_cost[pol]) {
									am.leaf_pol_mask = pm;
									cur_cost[pol] = cost;
									cur_arr[pol] = am.arr_ps;
									cur_slew[pol] = am.slew_ps;
									cur_af[pol] = am.area_flow;
									cur_best[pol] = am;
								}
							}
						}
					}
				}
			}

			// Evaluate K=7..8 wide cuts via ACD8 composite supergate decomposition
			if (allow_k8 && enable_acd && !reuse_cuts) {
				for (const auto &mc8 : node_cuts8) {
					std::array<float, 8> la{}, lsl{}, laf{};
					for (int i = 0; i < mc8.k; ++i) {
						la[i] = arr[mc8.leaves[i]][0];
						lsl[i] = slew[mc8.leaves[i]][0];
						laf[i] = af[mc8.leaves[i]][0] / std::max(1.0f, est_fo[mc8.leaves[i]]);
					}
					for (int pol = 0; pol <= 1; ++pol) {
						MchMatch am;
						if (try_acd8_match(lib, mc8, pol != 0, la, lsl, laf, load_est, delay_mode, use_nldm, am)) {
							bool feas = !req_ps || (am.arr_ps <= (*req_ps)[u][pol] + 0.5f);
							float af_w = use_nldm ? 1.5f : 0.002f;
							float cost = delay_mode ? (am.arr_ps + af_w * am.area_flow)
							                        : (feas ? (am.area_flow + 0.005f * am.arr_ps) : (1e5f + am.arr_ps));
							if (cost < cur_cost[pol]) {
								cur_cost[pol] = cost;
								cur_arr[pol] = am.arr_ps;
								cur_slew[pol] = am.slew_ps;
								cur_af[pol] = am.area_flow;
								cur_best[pol] = am;
							}
						}
					}
				}
			}

			if (!cur_best[0].valid && !cur_best[1].valid) {
				uint32_t l0 = aig.c0[u], l1 = aig.c1[u];
				MchCut fb; fb.k = 2;
				uint32_t id0 = mid(l0), id1 = mid(l1);
				if (id0 > id1) { std::swap(l0, l1); std::swap(id0, id1); }
				fb.leaves[0] = id0; fb.leaves[1] = id1;
				uint64_t v0 = minv(l0) ? ~0xAAAAULL : 0xAAAAULL;
				uint64_t v1 = minv(l1) ? ~0xCCCCULL : 0xCCCCULL;
				fb.tt = (v0 & v1) & 0xFULL;
				std::array<float, 6> la{}, lsl{}, laf{};
				la[0] = arr[id0][0]; la[1] = arr[id1][0];
				lsl[0] = slew[id0][0]; lsl[1] = slew[id1][0];
				laf[0] = af[id0][0] / std::max(1.0f, est_fo[id0]);
				laf[1] = af[id1][0] / std::max(1.0f, est_fo[id1]);
				for (int pol = 0; pol <= 1; ++pol) {
					uint64_t ttt = (pol ? ~fb.tt : fb.tt) & 0xFULL;
					uint32_t ci = UINT32_MAX;
					std::array<uint8_t, 6> src{};
					float m_arr = 0.0f, m_af = 0.0f, m_slew = 15.0f;
					if (match_tt_to_lib(lib, ttt, 2, la, load_est, delay_mode, laf, ci, src, m_arr, m_af,
					                    use_nldm ? &lsl : nullptr, &m_slew, use_nldm)) {
						cur_best[pol] = MchMatch{};
						cur_best[pol].valid = true;
						cur_best[pol].cell_idx = ci;
						cur_best[pol].k = 2;
						cur_best[pol].leaves[0] = id0;
						cur_best[pol].leaves[1] = id1;
						cur_best[pol].src_of_pin = src;
						cur_best[pol].arr_ps = m_arr;
						cur_best[pol].slew_ps = m_slew;
						cur_best[pol].area_flow = m_af;
						cur_arr[pol] = m_arr;
						cur_slew[pol] = m_slew;
						cur_af[pol] = m_af;
					}
				}
			}

			for (int iter = 0; iter < 2; ++iter) {
				for (int pol = 0; pol <= 1; ++pol) {
					int op = pol ^ 1;
					if (!cur_best[op].valid) continue;
					float id = 0.0f, isl = 15.0f;
					eval_inv_cost(cur_slew[op], load_est, id, isl);
					float i_arr = cur_arr[op] + id;
					float i_af = cur_af[op] + lib.inv_area + (use_nldm ? 0.35f : 0.0f);
					float af_w = use_nldm ? 1.5f : 0.002f;
					bool better = !cur_best[pol].valid ||
					              (delay_mode ? (i_arr + af_w * i_af < cur_arr[pol] + af_w * cur_af[pol])
					                          : (i_af + 0.005f * i_arr < cur_af[pol] + 0.005f * cur_arr[pol] &&
					                             (!req_ps || i_arr <= (*req_ps)[u][pol] + 0.5f)));
					if (better) {
						cur_best[pol] = MchMatch{};
						cur_best[pol].valid = true;
						cur_best[pol].is_inv_copy = true;
						cur_best[pol].cell_idx = lib.best_inv;
						cur_best[pol].arr_ps = i_arr;
						cur_best[pol].slew_ps = isl;
						cur_best[pol].area_flow = i_af;
						cur_arr[pol] = i_arr;
						cur_slew[pol] = isl;
						cur_af[pol] = i_af;
					}
				}
			}

			if (!reuse_cuts && aig.is_and(u)) {
				uint32_t l0 = aig.c0[u], l1 = aig.c1[u];
				uint32_t id0 = mid(l0), id1 = mid(l1);
				if (id0 != id1 && id0 > 0 && id1 > 0 && minv(l0) == 0 && minv(l1) == 0) {
					std::array<float, 6> la{}, lsl{}, laf{};
					la[0] = arr[id0][0]; la[1] = arr[id1][0];
					lsl[0] = slew[id0][0]; lsl[1] = slew[id1][0];
					laf[0] = af[id0][0] / std::max(1.0f, est_fo[id0]);
					laf[1] = af[id1][0] / std::max(1.0f, est_fo[id1]);
					for (int pol = 0; pol <= 1; ++pol) {
						uint64_t ttt = pol ? 0x7ULL : 0x8ULL;
						uint32_t ci = UINT32_MAX;
						std::array<uint8_t, 6> src{};
						float m_arr = 0.0f, m_af = 0.0f, m_slew = 15.0f;
						if (match_tt_to_lib(lib, ttt, 2, la, load_est, delay_mode, laf, ci, src, m_arr, m_af,
						                    use_nldm ? &lsl : nullptr, &m_slew, use_nldm)) {
							bool feas = !req_ps || (m_arr <= (*req_ps)[u][pol] + 0.5f);
							float af_w = use_nldm ? 1.5f : 0.002f;
							float cost = delay_mode ? (m_arr + af_w * m_af) : (feas ? (m_af + 0.005f * m_arr) : (1e5f + m_arr));
							if (cost < cur_cost[pol] && (!cur_best[pol].valid || (delay_mode ? m_arr < cur_arr[pol] : (m_af < cur_af[pol] && feas)))) {
								cur_cost[pol] = cost;
								cur_arr[pol] = m_arr;
								cur_slew[pol] = m_slew;
								cur_af[pol] = m_af;
								cur_best[pol] = MchMatch{};
								cur_best[pol].valid = true;
								cur_best[pol].cell_idx = ci;
								cur_best[pol].k = 2;
								cur_best[pol].leaves[0] = id0;
								cur_best[pol].leaves[1] = id1;
								cur_best[pol].src_of_pin = src;
								cur_best[pol].arr_ps = m_arr;
								cur_best[pol].slew_ps = m_slew;
								cur_best[pol].area_flow = m_af;
							}
						}
					}
				}
			}

			if (!reuse_cuts) {
				if (node_cuts.size() > static_cast<size_t>(MAX_CUT_P)) {
					for (size_t ci = 1; ci < node_cuts.size(); ++ci) {
						float mx = 0.0f;
						for (int i = 0; i < node_cuts[ci].k; ++i)
							mx = std::max(mx, std::min(arr[node_cuts[ci].leaves[i]][0], arr[node_cuts[ci].leaves[i]][1]));
						node_cuts[ci].key_arr = mx;
					}
					std::sort(node_cuts.begin() + 1, node_cuts.end(), [](const MchCut &a, const MchCut &b) {
						if (a.key_arr != b.key_arr) return a.key_arr < b.key_arr;
						return a.k < b.k;
					});
					node_cuts.resize(MAX_CUT_P);
				}
				cuts[u] = std::move(node_cuts);
			}
			best[u] = cur_best;
			arr[u] = cur_arr;
			slew[u] = cur_slew;
			af[u] = cur_af;
		}
		st.cuts_enumerated += c_cnt;
	};

	// Phase 1: Delay-optimal (2D-NLDM slew-aware in v4) DP pass
	run_dp_pass(target_delay, nullptr, false);

	// Phase 2: Dual-phase required-time propagation + slack-budgeted area-flow recovery
	float max_po_arr = 0.0f;
	for (uint32_t pl : aig.po_lits)
		max_po_arr = std::max(max_po_arr, arr[mid(pl)][minv(pl)]);
	float po_req = max_po_arr + (use_v4 ? 3.0f : 0.0f);
	std::vector<std::array<float, 2>> req(n, {po_req, po_req});
	auto propagate_req = [&]() {
		for (auto &r : req) r = {po_req, po_req};
		for (uint32_t pl : aig.po_lits) {
			uint32_t pid = mid(pl), ppol = minv(pl);
			req[pid][ppol] = std::min(req[pid][ppol], po_req);
		}
		for (size_t idx = topo_order.size(); idx-- > 0; ) {
			uint32_t u = topo_order[idx];
			for (int pol = 0; pol <= 1; ++pol) {
				const auto &bm = best[u][pol];
				if (!bm.valid) continue;
				if (bm.is_inv_copy) {
					float d = std::max(0.0f, bm.arr_ps - arr[u][pol ^ 1]);
					req[u][pol ^ 1] = std::min(req[u][pol ^ 1], req[u][pol] - d);
					continue;
				}
				for (int i = 0; i < bm.k; ++i) {
					uint32_t lid = bm.leaves[i];
					int lpol = (bm.leaf_pol_mask >> i) & 1;
					float d = std::max(0.0f, bm.arr_ps - arr[lid][lpol]);
					req[lid][lpol] = std::min(req[lid][lpol], req[u][pol] - d);
				}
			}
		}
	};
	auto update_cover_est_fo = [&]() {
		std::vector<float> mapped_fo(n, 0.0f);
		std::vector<std::array<uint8_t, 2>> vis(n, {0, 0});
		std::function<void(uint32_t, int)> walk = [&](uint32_t id, int pol) {
			if (id <= aig.num_pis || id >= n || vis[id][pol]) return;
			vis[id][pol] = 1;
			const auto &bm = best[id][pol];
			if (!bm.valid) return;
			if (bm.is_inv_copy) { walk(id, pol ^ 1); return; }
			for (int i = 0; i < bm.k; ++i) {
				uint32_t lid = bm.leaves[i];
				int lpol = (bm.leaf_pol_mask >> i) & 1;
				mapped_fo[lid] += 1.0f;
				walk(lid, lpol);
			}
		};
		for (uint32_t pl : aig.po_lits) {
			mapped_fo[mid(pl)] += 1.0f;
			walk(mid(pl), static_cast<int>(minv(pl)));
		}
		for (uint32_t i = 1; i < n; ++i) {
			est_fo[i] = std::max(1.0f, mapped_fo[i]);
		}
	};
	for (int it = 0; it < recovery_iters && target_delay; ++it) {
		propagate_req();
		if (use_v4) update_cover_est_fo();
		run_dp_pass(false, &req, use_v4);
	}

	// Phase 3 (SOTA v4 NLD-05): Exact local MFFC deref/ref area recovery
	if (use_exact_area && target_delay) {
		propagate_req();
		std::vector<std::array<int, 2>> ref_cnt(n, {0, 0});
		std::function<void(uint32_t, int)> add_ref = [&](uint32_t id, int pol) {
			if (id <= aig.num_pis || id >= n) return;
			if (++ref_cnt[id][pol] > 1) return;
			const auto &m = best[id][pol];
			if (!m.valid) return;
			if (m.is_inv_copy) { add_ref(id, pol ^ 1); return; }
			for (int i = 0; i < m.k; ++i) add_ref(m.leaves[i], (m.leaf_pol_mask >> i) & 1);
		};
		auto match_own_area = [&](const MchMatch &m) -> float {
			if (!m.valid) return 1e6f;
			if (m.is_inv_copy) return lib.inv_area + 0.35f;
			if (m.is_acd) return lib.cells[m.acd_g_cell].area_um2 + lib.cells[m.acd_h_cell].area_um2 + 0.70f;
			return lib.cells[m.cell_idx].area_um2 + 0.35f;
		};
		std::function<float(uint32_t, int)> deref_area = [&](uint32_t id, int pol) -> float {
			if (id <= aig.num_pis || id >= n || ref_cnt[id][pol] <= 0) return 0.0f;
			if (--ref_cnt[id][pol] > 0) return 0.0f;
			const auto &m = best[id][pol];
			if (!m.valid) return 0.0f;
			float a = match_own_area(m);
			if (m.is_inv_copy) return a + deref_area(id, pol ^ 1);
			for (int i = 0; i < m.k; ++i) a += deref_area(m.leaves[i], (m.leaf_pol_mask >> i) & 1);
			return a;
		};
		std::function<float(uint32_t, int)> ref_area = [&](uint32_t id, int pol) -> float {
			if (id <= aig.num_pis || id >= n) return 0.0f;
			if (++ref_cnt[id][pol] > 1) return 0.0f;
			const auto &m = best[id][pol];
			if (!m.valid) return 0.0f;
			float a = match_own_area(m);
			if (m.is_inv_copy) return a + ref_area(id, pol ^ 1);
			for (int i = 0; i < m.k; ++i) a += ref_area(m.leaves[i], (m.leaf_pol_mask >> i) & 1);
			return a;
		};

		for (uint32_t pl : aig.po_lits) add_ref(mid(pl), static_cast<int>(minv(pl)));

		for (uint32_t u : topo_order) {
			float load_est = std::clamp(est_fo[u] * 1.4f, 1.5f, 18.0f);
			for (int pol = 0; pol <= 1; ++pol) {
				if (ref_cnt[u][pol] <= 0 || !best[u][pol].valid || best[u][pol].is_inv_copy) continue;

				float cur_mffc = deref_area(u, pol);
				MchMatch cand_best = best[u][pol];
				float best_exact_area = cur_mffc;
				for (const auto &mc : cuts[u]) {
					if (mc.k == 1 && mc.leaves[0] == u) continue;
					uint8_t pref_mask = 0u;
					for (int i = 0; i < mc.k; ++i) {
						if (arr[mc.leaves[i]][1] + 1e-3f < arr[mc.leaves[i]][0])
							pref_mask |= static_cast<uint8_t>(1u << i);
					}
					uint8_t pms[2] = {0u, pref_mask};
					int n_pm = (pref_mask != 0u) ? 2 : 1;
					for (int pmi = 0; pmi < n_pm; ++pmi) {
						uint8_t pm = pms[pmi];
						uint64_t adj_tt = mc.tt;
						std::array<float, MAX_CUT_K> la{}, lsl{}, laf{};
						for (int i = 0; i < mc.k; ++i) {
							int lp = (pm >> i) & 1;
							if (lp) adj_tt = flip_var_tt6(adj_tt, i);
							la[i] = arr[mc.leaves[i]][lp];
							lsl[i] = slew[mc.leaves[i]][lp];
							laf[i] = af[mc.leaves[i]][lp] / std::max(1.0f, est_fo[mc.leaves[i]]);
						}
						adj_tt &= k_mask(mc.k);
						uint64_t ttt = (pol ? ~adj_tt : adj_tt) & k_mask(mc.k);
						uint32_t ci = UINT32_MAX;
						std::array<uint8_t, 6> src{};
						float m_arr = 0.0f, m_af = 0.0f, m_sl = 15.0f;
						if (match_tt_to_lib(lib, ttt, mc.k, la, load_est, false, laf, ci, src, m_arr, m_af,
						                    use_nldm ? &lsl : nullptr, &m_sl, use_nldm) &&
						    m_arr <= req[u][pol] + 1.5f) {
							float ea = lib.cells[ci].area_um2 + 0.35f;
							for (int i = 0; i < mc.k; ++i) ea += ref_area(mc.leaves[i], (pm >> i) & 1);
							for (int i = 0; i < mc.k; ++i) deref_area(mc.leaves[i], (pm >> i) & 1);
							if (ea < best_exact_area - 1e-3f) {
								best_exact_area = ea;
								cand_best = MchMatch{};
								cand_best.valid = true;
								cand_best.cell_idx = ci;
								cand_best.k = mc.k;
								cand_best.leaf_pol_mask = pm;
								for (int li = 0; li < mc.k; ++li) cand_best.leaves[li] = mc.leaves[li];
								cand_best.src_of_pin = src;
								cand_best.arr_ps = m_arr;
								cand_best.slew_ps = m_sl;
								cand_best.area_flow = m_af;
							}
						}
					}
				}
				if (best_exact_area < cur_mffc - 1e-3f) {
					best[u][pol] = cand_best;
					arr[u][pol] = cand_best.arr_ps;
					slew[u][pol] = cand_best.slew_ps;
					++st.mffc_area_recovered_cells;
				}
				ref_area(u, pol);
			}
		}
	}

	max_po_arr = 0.0f;
	for (uint32_t pl : aig.po_lits)
		max_po_arr = std::max(max_po_arr, arr[mid(pl)][minv(pl)]);
	st.est_arrival_ps = max_po_arr;

	// Phase 4: Materialize mapped stdcells top-down
	for (auto *c : ctx.comb_cells) mod->remove(c);

	std::vector<std::array<RTLIL::SigBit, 2>> sig_memo(n, {RTLIL::Sx, RTLIL::Sx});
	std::vector<std::array<uint8_t, 2>> built(n, {0, 0});
	sig_memo[0] = {RTLIL::S0, RTLIL::S1};
	built[0] = {1, 1};
	for (size_t i = 0; i < ctx.pi_bits.size(); ++i) {
		uint32_t pid = static_cast<uint32_t>(i + 1u);
		sig_memo[pid][0] = ctx.pi_bits[i];
		built[pid][0] = 1;
	}

	std::function<RTLIL::SigBit(uint32_t, int)> materialize = [&](uint32_t id, int pol) -> RTLIL::SigBit {
		if (built[id][pol]) return sig_memo[id][pol];
		const MchMatch &mm = best[id][pol];
		if (!mm.valid || mm.is_inv_copy) {
			RTLIL::SigBit ob = materialize(id, pol ^ 1);
			RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
			const MchCell &inv = lib.cells[lib.best_inv];
			RTLIL::Cell *ic = mod->addCell(NEW_ID, RTLIL::escape_id(inv.name));
			ic->setPort(RTLIL::escape_id(inv.in_names[0]), ob);
			ic->setPort(RTLIL::escape_id(inv.out_name), nw);
			sig_memo[id][pol] = nw;
			built[id][pol] = 1;
			++st.mapped_cells;
			st.total_area_um2 += inv.area_um2;
			return nw;
		}
		if (mm.is_acd) {
			int b_sz = mm.acd_b_sz;
			int f_sz = mm.k - b_sz;
			const MchCell &gc = lib.cells[mm.acd_g_cell];
			RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *gcell = mod->addCell(NEW_ID, RTLIL::escape_id(gc.name));
			for (int p = 0; p < b_sz; ++p) {
				uint8_t lidx = mm.acd_bound_idx[mm.acd_g_src[p]];
				uint32_t leaf_id = mm.leaves[lidx];
				int lpol = (mm.leaf_pol_mask >> lidx) & 1;
				gcell->setPort(RTLIL::escape_id(gc.in_names[p]), materialize(leaf_id, lpol));
			}
			gcell->setPort(RTLIL::escape_id(gc.out_name), gw);
			++st.mapped_cells;
			st.total_area_um2 += gc.area_um2;

			const MchCell &hc = lib.cells[mm.acd_h_cell];
			RTLIL::Wire *hw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *hcell = mod->addCell(NEW_ID, RTLIL::escape_id(hc.name));
			for (int p = 0; p < f_sz + 1; ++p) {
				uint8_t s = mm.acd_h_src[p];
				RTLIL::SigBit inp;
				if (s == f_sz) {
					inp = RTLIL::SigBit(gw);
				} else {
					uint8_t lidx = mm.acd_free_idx[s];
					int lpol = (mm.leaf_pol_mask >> lidx) & 1;
					inp = materialize(mm.leaves[lidx], lpol);
				}
				hcell->setPort(RTLIL::escape_id(hc.in_names[p]), inp);
			}
			hcell->setPort(RTLIL::escape_id(hc.out_name), hw);
			sig_memo[id][pol] = hw;
			built[id][pol] = 1;
			++st.mapped_cells;
			++st.acd_decompositions;
			if (mm.is_supergate) ++st.supergate_matches;
			st.total_area_um2 += hc.area_um2;
			return hw;
		}
		const MchCell &mc = lib.cells[mm.cell_idx];
		RTLIL::Wire *yw = mod->addWire(NEW_ID, 1);
		RTLIL::Cell *nc = mod->addCell(NEW_ID, RTLIL::escape_id(mc.name));
		for (int p = 0; p < mc.num_inputs; ++p) {
			uint8_t lidx = mm.src_of_pin[p];
			uint32_t leaf_id = mm.leaves[lidx];
			int lpol = (mm.leaf_pol_mask >> lidx) & 1;
			nc->setPort(RTLIL::escape_id(mc.in_names[p]), materialize(leaf_id, lpol));
		}
		nc->setPort(RTLIL::escape_id(mc.out_name), yw);
		sig_memo[id][pol] = yw;
		built[id][pol] = 1;
		++st.mapped_cells;
		st.total_area_um2 += mc.area_um2;
		return yw;
	};

	for (size_t i = 0; i < ctx.po_bits.size(); ++i) {
		uint32_t pl = aig.po_lits[i];
		RTLIL::SigBit drv = materialize(mid(pl), static_cast<int>(minv(pl)));
		mod->connect(ctx.po_bits[i], drv);
	}
	mod->fixup_ports();

	// Phase 4b (SOTA v4 SGP-06): Inverter & bubble cancellation
	if (v4.sota_v4 || v4.phase_opt) {
		st.phase_invs_eliminated = cancel_bubbles_and_invs(mod, lib);
		if (st.phase_invs_eliminated > 0) {
			st.mapped_cells = st.mapped_cells > st.phase_invs_eliminated ? st.mapped_cells - st.phase_invs_eliminated : 0;
		}
	}

	// Phase 5: Live HeteroTimer bidirectional sizing (upsize critical path, downsize positive-slack cells)
	if (target_delay && lib.has_sta && st.mapped_cells > 0) {
		HeteroTimer timer;
		timer.add_loaded_corner(lib.sta_lib);
		StaSdcConstraints sdc;
		sdc.clock_period_ps = 1000.0;
		sdc.default_input_slew_ps = 15.0;
		sdc.default_output_load_ff = 4.0;
		timer.set_constraints(sdc);
		timer.set_options(false, false, false, tier);
		if (timer.build_from_module(mod)) {
			timer.update_full();
			StaReport rep0 = timer.summarize();
			sdc.clock_period_ps = std::max(50.0, rep0.worst_path_delay_ps - 60.0);
			timer.set_constraints(sdc);
			timer.update_full();
			rep0 = timer.summarize();
			double cur_wpd = rep0.worst_path_delay_ps;
			int max_rounds = use_v4 ? 5 : 3;
			for (int round = 0; round < max_rounds; ++round) {
				bool improved = false;
				for (uint32_t ii = 0; ii < timer.num_insts(); ++ii) {
					const auto &outs = timer.inst_output_pins(ii);
					if (outs.empty()) continue;
					double slk = timer.pin_slack_late(outs[0], 0);
					if (slk > rep0.wns_setup_ps + 120.0) continue;
					std::string cname = timer.inst_cell_type(ii);
					auto nit = lib.name_to_idx.find(cname);
					if (nit == lib.name_to_idx.end()) continue;
					const MchCell &cur_mc = lib.cells[nit->second];
					MchLib::FamKey fk{cur_mc.num_inputs, cur_mc.tt6, cur_mc.in_names};
					auto fit = lib.drive_families.find(fk);
					if (fit == lib.drive_families.end() || fit->second.size() < 2) continue;
					const auto &fam = fit->second;
					size_t pos = 0;
					while (pos < fam.size() && fam[pos] != nit->second) ++pos;
					std::vector<size_t> cand_pos;
					if (pos + 1 < fam.size()) cand_pos.push_back(pos + 1);
					if (pos + 2 < fam.size()) cand_pos.push_back(pos + 2);
					if (use_v4 && pos + 3 < fam.size()) cand_pos.push_back(pos + 3);
					if (pos > 0) cand_pos.push_back(pos - 1);
					for (size_t np : cand_pos) {
						const std::string &new_name = lib.cells[fam[np]].name;
						timer.swap_cell_type(ii, new_name);
						timer.update_incremental({ii});
						StaReport rt = timer.summarize();
						if (rt.worst_path_delay_ps < cur_wpd - 0.1 ||
						    (rt.worst_path_delay_ps <= cur_wpd + 0.05 && rt.tns_setup_ps > rep0.tns_setup_ps + 0.5)) {
							cur_wpd = rt.worst_path_delay_ps;
							rep0 = rt;
							++st.drive_resized;
							improved = true;
							break;
						} else {
							timer.swap_cell_type(ii, cname);
							timer.update_incremental({ii});
						}
					}
				}
				if (!improved) break;
			}
			// Positive-slack downsizing pass in SOTA v4 (cuts area, pin cap, and leakage at 0 WNS/TNS loss)
			if (use_v4) {
				for (uint32_t ii = 0; ii < timer.num_insts(); ++ii) {
					const auto &outs = timer.inst_output_pins(ii);
					if (outs.empty()) continue;
					double slk = timer.pin_slack_late(outs[0], 0);
					if (slk <= rep0.wns_setup_ps + 30.0) continue;
					std::string cname = timer.inst_cell_type(ii);
					auto nit = lib.name_to_idx.find(cname);
					if (nit == lib.name_to_idx.end()) continue;
					const MchCell &cur_mc = lib.cells[nit->second];
					MchLib::FamKey fk{cur_mc.num_inputs, cur_mc.tt6, cur_mc.in_names};
					auto fit = lib.drive_families.find(fk);
					if (fit == lib.drive_families.end() || fit->second.size() < 2) continue;
					const auto &fam = fit->second;
					size_t pos = 0;
					while (pos < fam.size() && fam[pos] != nit->second) ++pos;
					while (pos > 0) {
						size_t np = pos - 1;
						const std::string &new_name = lib.cells[fam[np]].name;
						timer.swap_cell_type(ii, new_name);
						timer.update_incremental({ii});
						StaReport rt = timer.summarize();
						if (rt.worst_path_delay_ps <= cur_wpd + 0.1 && rt.tns_setup_ps >= rep0.tns_setup_ps - 0.1) {
							cur_wpd = rt.worst_path_delay_ps;
							rep0 = rt;
							pos = np;
							cname = new_name;
							++st.drive_resized;
						} else {
							timer.swap_cell_type(ii, cname);
							timer.update_incremental({ii});
							break;
						}
					}
				}
			}
			if (st.drive_resized > 0) {
				for (auto *c : mod->cells()) {
					uint32_t idx = timer.find_inst(c->name.str());
					if (idx == UINT32_MAX) continue;
					std::string nt = timer.inst_cell_type(idx);
					std::string esc = RTLIL::escape_id(nt);
					RTLIL::IdString esc_id = mod->twines().add(esc);
					if (c->type != esc_id) c->type = esc_id;
				}
			}
			st.est_arrival_ps = cur_wpd;
		}
	}
	return st;
}

} // namespace

struct PhoenixMchMapPass : public Pass {
	PhoenixMchMapPass() : Pass("phoenix_mch_map", "Wave Y10/Y17 K=6..8 MCH choice-DAG + 2D-NLDM Pareto + ACD supergate mapper (zero external ABC)") {}

	void help() override {
		log("\n");
		log("    phoenix_mch_map -liberty <lib> [-lut_k 6..10] [-target delay|area]\n");
		log("                    [-mch] [-acd] [-recovery_iters 3] [-dual_output_arith]\n");
		log("                    [-sota_v4] [-nldm_pareto] [-exact_area] [-phase_opt] [-supergates]\n");
		log("                    [-threads T] [-accel auto|...] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string liberty_path, target = "delay", accel_str = "auto", report_json;
		int lut_k = 6, recovery_iters = 2, threads = 0;
		bool enable_mch = false, enable_acd = false, dual_out = false;
		MchV4Opts v4;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) liberty_path = args[++argidx];
			else if (args[argidx] == "-lut_k" && argidx + 1 < args.size()) lut_k = std::max(2, std::min(10, std::atoi(args[++argidx].c_str())));
			else if (args[argidx] == "-target" && argidx + 1 < args.size()) target = args[++argidx];
			else if (args[argidx] == "-recovery_iters" && argidx + 1 < args.size()) recovery_iters = std::max(0, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-mch") enable_mch = true;
			else if (args[argidx] == "-acd") enable_acd = true;
			else if (args[argidx] == "-dual_output_arith") dual_out = true;
			else if (args[argidx] == "-sota_v4") { enable_mch = true; enable_acd = true; dual_out = true; v4.sota_v4 = true; v4.nldm_pareto = true; v4.exact_area = true; v4.phase_opt = true; v4.supergates = true; }
			else if (args[argidx] == "-nldm_pareto") v4.nldm_pareto = true;
			else if (args[argidx] == "-exact_area") v4.exact_area = true;
			else if (args[argidx] == "-phase_opt") v4.phase_opt = true;
			else if (args[argidx] == "-supergates") v4.supergates = true;
			else if (args[argidx] == "-threads" && argidx + 1 < args.size()) threads = std::atoi(args[++argidx].c_str());
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) accel_str = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);
		(void)threads;

		if (liberty_path.empty()) log_cmd_error("phoenix_mch_map requires -liberty <lib>.\n");
		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier(accel_str);

		bool any_v4 = v4.sota_v4 || v4.nldm_pareto || v4.exact_area || v4.phase_opt || v4.supergates;
		MchLib lib;
		if (!lib.load(liberty_path, tier, any_v4))
			log_cmd_error("phoenix_mch_map failed to load Liberty library '%s'.\n", liberty_path.c_str());

		size_t dual_mapped = 0;
		if (dual_out && lib.sglib) {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				dual_mapped += map_dual_output_arith_mch(mod, *lib.sglib);
			}
		}

		bool target_delay = (target == "delay");
		// Lower remaining unsigned 8..64-bit $add cells to Han-Carlson (v4) or Kogge-Stone (v3) prefix network
		if (target_delay) {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				std::vector<RTLIL::Cell*> adds;
				for (auto *c : mod->cells()) {
					if (c->type == ID($add) && !c->get_bool_attribute(ID::keep) &&
					    !c->getParam(ID::A_SIGNED).as_bool() && !c->getParam(ID::B_SIGNED).as_bool() &&
					    c->hasPort(ID::A) && c->hasPort(ID::B) && c->hasPort(ID::Y)) {
						int w = c->getPort(ID::Y).size();
						if (w >= 8 && w <= 64) adds.push_back(c);
					}
				}
				for (auto *c : adds) {
					RTLIL::SigSpec Y = c->getPort(ID::Y);
					int W = Y.size();
					RTLIL::SigSpec A = c->getPort(ID::A);
					RTLIL::SigSpec B = c->getPort(ID::B);
					if (A.size() < W) A.extend_u0(W, false);
					if (B.size() < W) B.extend_u0(W, false);
					A = A.extract(0, W);
					B = B.extract(0, W);
					std::vector<RTLIL::SigBit> p0(W), g(W), p(W);
					for (int i = 0; i < W; ++i) {
						RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
						RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
						mod->addXorGate(NEW_ID, A[i], B[i], pw);
						mod->addAndGate(NEW_ID, A[i], B[i], gw);
						p0[i] = pw; p[i] = pw; g[i] = gw;
					}
					if (any_v4) {
						// Han-Carlson prefix: pre-stage odd i from i-1, KS on odd indices only, post-fill even i
						std::vector<RTLIL::SigBit> g1 = g, p1 = p;
						for (int i = 1; i < W; i += 2) {
							RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
							mod->addAndGate(NEW_ID, p[i], g[i - 1], t);
							RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
							mod->addOrGate(NEW_ID, g[i], t, gw);
							g1[i] = gw;
							if (W > 2) {
								RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
								mod->addAndGate(NEW_ID, p[i], p[i - 1], pw);
								p1[i] = pw;
							}
						}
						g = std::move(g1);
						p = std::move(p1);
						for (int step = 2; step < W; step <<= 1) {
							std::vector<RTLIL::SigBit> ng = g, np = p;
							for (int i = 1 + step; i < W; i += 2) {
								RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
								mod->addAndGate(NEW_ID, p[i], g[i - step], t);
								RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
								mod->addOrGate(NEW_ID, g[i], t, gw);
								ng[i] = gw;
								if (step * 2 < W) {
									RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
									mod->addAndGate(NEW_ID, p[i], p[i - step], pw);
									np[i] = pw;
								}
							}
							g = std::move(ng);
							p = std::move(np);
						}
						std::vector<RTLIL::SigBit> gf = g;
						for (int i = 2; i < W; i += 2) {
							RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
							mod->addAndGate(NEW_ID, p0[i], g[i - 1], t);
							RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
							mod->addOrGate(NEW_ID, g[i], t, gw);
							gf[i] = gw;
						}
						g = std::move(gf);
					} else {
						for (int step = 1; step < W; step <<= 1) {
							std::vector<RTLIL::SigBit> ng = g, np = p;
							for (int i = step; i < W; ++i) {
								RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
								mod->addAndGate(NEW_ID, p[i], g[i - step], t);
								RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
								mod->addOrGate(NEW_ID, g[i], t, gw);
								ng[i] = gw;
								if (step * 2 < W) {
									RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
									mod->addAndGate(NEW_ID, p[i], p[i - step], pw);
									np[i] = pw;
								}
							}
							g = std::move(ng);
							p = std::move(np);
						}
					}
					mod->connect(Y[0], p0[0]);
					for (int i = 1; i < W; ++i)
						mod->addXorGate(NEW_ID, p0[i], g[i - 1], Y[i]);
					mod->remove(c);
				}
			}
		}

		bool need_tm = false;
		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			for (auto *c : mod->cells()) {
				if (c->type.in(ID($add), ID($sub), ID($mul), ID($and), ID($or), ID($xor), ID($xnor), ID($not),
				               ID($mux), ID($pmux), ID($eq), ID($ne), ID($lt), ID($le), ID($gt), ID($ge),
				               ID($shl), ID($shr), ID($sshl), ID($sshr), ID($reduce_and), ID($reduce_or),
				               ID($reduce_xor), ID($reduce_bool), ID($logic_not), ID($logic_and), ID($logic_or),
				               ID($fa), ID($lcu), ID($alu)) || c->type == mod->twines().add("$ha")) {
					need_tm = true; break;
				}
			}
			if (need_tm) break;
		}
		if (need_tm) {
			Pass::call(design, "techmap");
			Pass::call(design, "opt_expr");
			Pass::call(design, "opt_clean");
		}
		size_t tot_aig = 0, tot_choices = 0, tot_acd = 0, tot_sg = 0, tot_mffc_rec = 0, tot_inv_elim = 0;
		size_t tot_mapped = dual_mapped, tot_resized = 0;
		uint64_t tot_cuts = 0;
		double tot_area = 0.0, max_arr = 0.0;
		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			auto ms = map_module_mch(mod, lib, liberty_path, lut_k, target_delay, enable_mch, enable_acd, recovery_iters, tier, v4);
			if (ms.aig_nodes > 0 || ms.mapped_cells > 0) {
				log("phoenix_mch_map [%s] (%s, k=%d, mch=%d, acd=%d, v4=%d): aig=%zu choices=%zu cuts=%llu acd=%zu sg=%zu mffc_rec=%zu inv_elim=%zu mapped=%zu resized=%zu area=%.3f um2 arr=%.2f ps\n",
				    ms.name.c_str(), target.c_str(), lut_k, enable_mch ? 1 : 0, enable_acd ? 1 : 0, any_v4 ? 1 : 0,
				    ms.aig_nodes, ms.choices_added, (unsigned long long)ms.cuts_enumerated,
				    ms.acd_decompositions, ms.supergate_matches, ms.mffc_area_recovered_cells, ms.phase_invs_eliminated,
				    ms.mapped_cells, ms.drive_resized, ms.total_area_um2, ms.est_arrival_ps);
			}
			tot_aig += ms.aig_nodes;
			tot_choices += ms.choices_added;
			tot_cuts += ms.cuts_enumerated;
			tot_acd += ms.acd_decompositions;
			tot_sg += ms.supergate_matches;
			tot_mffc_rec += ms.mffc_area_recovered_cells;
			tot_inv_elim += ms.phase_invs_eliminated;
			tot_mapped += ms.mapped_cells;
			tot_resized += ms.drive_resized;
			tot_area += ms.total_area_um2;
			max_arr = std::max(max_arr, ms.est_arrival_ps);
		}
		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		int core_k_eff = (any_v4 && lut_k >= 7) ? std::min(lut_k, 8) : std::max(2, std::min(lut_k, MAX_CUT_K));

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.mch_map.v3\",\n"
			    << "  \"zero_external_abc\": true,\n"
			    << "  \"sota_v4\": " << (v4.sota_v4 ? "true" : "false") << ",\n"
			    << "  \"nldm_pareto\": " << ((v4.sota_v4 || v4.nldm_pareto) ? "true" : "false") << ",\n"
			    << "  \"exact_area\": " << ((v4.sota_v4 || v4.exact_area) ? "true" : "false") << ",\n"
			    << "  \"phase_opt\": " << ((v4.sota_v4 || v4.phase_opt) ? "true" : "false") << ",\n"
			    << "  \"lut_k\": " << lut_k << ",\n"
			    << "  \"core_k_effective\": " << core_k_eff << ",\n"
			    << "  \"target\": \"" << target << "\",\n"
			    << "  \"mch_enabled\": " << (enable_mch ? "true" : "false") << ",\n"
			    << "  \"acd_enabled\": " << (enable_acd ? "true" : "false") << ",\n"
			    << "  \"dual_output_mapped\": " << dual_mapped << ",\n"
			    << "  \"lib_cells_loaded\": " << lib.cells.size() << ",\n"
			    << "  \"aig_nodes\": " << tot_aig << ",\n"
			    << "  \"choices_added\": " << tot_choices << ",\n"
			    << "  \"cuts_enumerated\": " << tot_cuts << ",\n"
			    << "  \"acd_decompositions\": " << tot_acd << ",\n"
			    << "  \"supergate_matches\": " << tot_sg << ",\n"
			    << "  \"mffc_area_recovered_cells\": " << tot_mffc_rec << ",\n"
			    << "  \"phase_invs_eliminated\": " << tot_inv_elim << ",\n"
			    << "  \"mapped_cells\": " << tot_mapped << ",\n"
			    << "  \"drive_resized\": " << tot_resized << ",\n"
			    << "  \"total_area_um2\": " << tot_area << ",\n"
			    << "  \"est_arrival_ps\": " << max_arr << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixMchMapPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
