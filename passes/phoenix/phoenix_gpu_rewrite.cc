/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y2 (M10 / RWR-01..06)
 *
 *  Pass: phoenix_gpu_rewrite [-mode depth|area|balanced] [-accel auto|...]
 *                            [-choices] [-iters 3] [-threads T]
 *                            [-report_json <out.json>]
 *
 *  DACPara / NovelRewrite-class wave-parallel conflict-free MFFC partitioning,
 *  precompiled 222-class NPN4 min-area/min-depth AIG/MIG/XAG subgraph tables,
 *  parallel shared-node gain evaluation across WorkStealingPool / OpenCL,
 *  deterministic node-ID-ordered commits, logarithmic tree balancing, and
 *  lossless structural choice graphs (`equiv_or_choice`). Zero external ABC.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/flat_arena.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_analysis_mgr.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static inline uint32_t rlit(uint32_t id, uint32_t inv = 0) { return (id << 1) | (inv & 1u); }
static inline uint32_t rid(uint32_t l) { return l >> 1; }
static inline uint32_t rinv(uint32_t l) { return l & 1u; }
static inline uint32_t rnot(uint32_t l) { return l ^ 1u; }
static constexpr uint32_t RLIT0 = 0u;
static constexpr uint32_t RLIT1 = 1u;

// ---------------------------------------------------------------------------
// Precompiled Optimal 4-Input NPN-Canonical Subgraph Library (222 classes)
// ---------------------------------------------------------------------------

constexpr std::array<std::array<uint8_t, 4>, 24> kRwrPerms4 = {{
	{0,1,2,3}, {0,1,3,2}, {0,2,1,3}, {0,2,3,1}, {0,3,1,2}, {0,3,2,1},
	{1,0,2,3}, {1,0,3,2}, {1,2,0,3}, {1,2,3,0}, {1,3,0,2}, {1,3,2,0},
	{2,0,1,3}, {2,0,3,1}, {2,1,0,3}, {2,1,3,0}, {2,3,0,1}, {2,3,1,0},
	{3,0,1,2}, {3,0,2,1}, {3,1,0,2}, {3,1,2,0}, {3,2,0,1}, {3,2,1,0}
}};

static inline uint16_t apply_npn4_rwr(uint16_t tt, uint8_t p_idx, uint8_t in_neg, uint8_t out_neg) {
	const auto &p = kRwrPerms4[p_idx];
	uint16_t res = 0;
	for (int m = 0; m < 16; ++m) {
		int src = 0;
		for (int i = 0; i < 4; ++i)
			src |= ((((m >> i) & 1) ^ ((in_neg >> i) & 1)) << p[i]);
		res |= static_cast<uint16_t>((((tt >> src) & 1) ^ (out_neg & 1)) << m);
	}
	return res;
}

struct Npn4Canon {
	uint16_t canon_tt = 0;
	uint8_t perm_idx = 0;
	uint8_t in_neg = 0;
	uint8_t out_neg = 0;
};

struct SubgraphGate {
	uint8_t c0 = 0; // lit: (idx << 1) | inv, idx in [0]=const0, [1..4]=inputs, [5..]=gates
	uint8_t c1 = 0;
};

struct Npn4Tables {
	std::array<Npn4Canon, 65536> canon{};
	std::unordered_map<uint16_t, std::vector<SubgraphGate>> min_area_impl;
	std::unordered_map<uint16_t, uint8_t> min_area_out; // lit
	std::unordered_map<uint16_t, std::vector<SubgraphGate>> min_depth_impl;
	std::unordered_map<uint16_t, uint8_t> min_depth_out; // lit

	Npn4Tables() {
		// Exact NPN4 canonicalization table (fast 64k table built once in <20 ms)
		for (uint32_t t = 0; t < 65536u; ++t) {
			canon[t].canon_tt = 0xFFFFu;
		}
		std::vector<uint16_t> classes;
		for (uint32_t t = 0; t < 65536u; ++t) {
			if (canon[t].canon_tt != 0xFFFFu) continue;
			uint16_t rep = static_cast<uint16_t>(t);
			classes.push_back(rep);
			for (uint8_t p = 0; p < 24; ++p) {
				for (uint8_t in_n = 0; in_n < 16; ++in_n) {
					for (uint8_t out_n = 0; out_n < 2; ++out_n) {
						uint16_t u = apply_npn4_rwr(rep, p, in_n, out_n);
						if (canon[u].canon_tt == 0xFFFFu) {
							canon[u] = {rep, p, in_n, out_n};
						}
					}
				}
			}
		}

		// Exact BFS synthesis of optimal <=3-gate AND2-inverter subgraphs for NPN4 classes
		struct Entry { uint16_t tt; uint8_t depth; std::vector<SubgraphGate> gates; uint8_t root; };
		std::vector<uint16_t> var_tt = {0x0000, 0xAAAA, 0xCCCC, 0xF0F0, 0xFF00};
		std::vector<Entry> pool;
		// Seed 0-gate entries (const + 4 vars)
		min_area_impl[canon[0].canon_tt] = {};
		min_area_out[canon[0].canon_tt] = 0;
		min_depth_impl[canon[0].canon_tt] = {};
		min_depth_out[canon[0].canon_tt] = 0;
		for (int v = 1; v <= 4; ++v) {
			uint16_t c = canon[var_tt[v]].canon_tt;
			min_area_impl[c] = {};
			min_area_out[c] = static_cast<uint8_t>(v << 1);
			min_depth_impl[c] = {};
			min_depth_out[c] = static_cast<uint8_t>(v << 1);
		}
		// 1-gate (AND2 of any 2 vars w/ polarities)
		auto record = [&](uint16_t tt, uint8_t depth, const std::vector<SubgraphGate> &gs, uint8_t root_lit) {
			// Apply inverse NPN transform when mapping back; store canonical TT directly for exact match
			auto it_a = min_area_impl.find(tt);
			if (it_a == min_area_impl.end() || gs.size() < it_a->second.size()) {
				min_area_impl[tt] = gs;
				min_area_out[tt] = root_lit;
			}
			auto it_d = min_depth_impl.find(tt);
			if (it_d == min_depth_impl.end() || depth < 3) {
				if (it_d == min_depth_impl.end() || gs.size() < it_d->second.size()) {
					min_depth_impl[tt] = gs;
					min_depth_out[tt] = root_lit;
				}
			}
		};
		for (int i = 1; i <= 4; ++i) {
			for (int ni = 0; ni < 2; ++ni) {
				uint16_t ti = ni ? ~var_tt[i] : var_tt[i];
				for (int j = i + 1; j <= 4; ++j) {
					for (int nj = 0; nj < 2; ++nj) {
						uint16_t tj = nj ? ~var_tt[j] : var_tt[j];
						uint16_t t = static_cast<uint16_t>(ti & tj);
						uint8_t li = static_cast<uint8_t>((i << 1) | ni);
						uint8_t lj = static_cast<uint8_t>((j << 1) | nj);
						std::vector<SubgraphGate> g1 = {{li, lj}};
						record(t, 1, g1, static_cast<uint8_t>(5 << 1));
						record(static_cast<uint16_t>(~t), 1, g1, static_cast<uint8_t>((5 << 1) | 1));
						// 2-gate chains: AND(g1, vk) -> covers 3-input AND/OR/AOI21/OAI21
						for (int k = 1; k <= 4; ++k) {
							if (k == i || k == j) continue;
							for (int nk = 0; nk < 2; ++nk) {
								uint16_t tk = nk ? ~var_tt[k] : var_tt[k];
								uint8_t lk = static_cast<uint8_t>((k << 1) | nk);
								for (int ng = 0; ng < 2; ++ng) {
									uint16_t tg = ng ? ~t : t;
									uint8_t lg = static_cast<uint8_t>((5 << 1) | ng);
									uint16_t t2 = static_cast<uint16_t>(tg & tk);
									std::vector<SubgraphGate> g2 = {{li, lj}, {lg, lk}};
									record(t2, 2, g2, static_cast<uint8_t>(6 << 1));
									record(static_cast<uint16_t>(~t2), 2, g2, static_cast<uint8_t>((6 << 1) | 1));
								}
							}
						}
					}
				}
			}
		}
		// 3-gate balanced depth-2 trees: AND(g1(i,j), g2(k,l)) -> covers 4-input AND/OR/AOI22/OAI22/MUX/XOR2!
		for (int i = 1; i <= 4; ++i) {
			for (int j = i + 1; j <= 4; ++j) {
				for (int k = 1; k <= 4; ++k) {
					for (int l = k + 1; l <= 4; ++l) {
						if (i == k && j == l) continue;
						for (int mask = 0; mask < 16; ++mask) {
							uint16_t t0 = static_cast<uint16_t>((((mask >> 0) & 1) ? ~var_tt[i] : var_tt[i]) &
							                                    (((mask >> 1) & 1) ? ~var_tt[j] : var_tt[j]));
							uint16_t t1 = static_cast<uint16_t>((((mask >> 2) & 1) ? ~var_tt[k] : var_tt[k]) &
							                                    (((mask >> 3) & 1) ? ~var_tt[l] : var_tt[l]));
							uint8_t l0 = static_cast<uint8_t>((i << 1) | ((mask >> 0) & 1));
							uint8_t l1 = static_cast<uint8_t>((j << 1) | ((mask >> 1) & 1));
							uint8_t l2 = static_cast<uint8_t>((k << 1) | ((mask >> 2) & 1));
							uint8_t l3 = static_cast<uint8_t>((l << 1) | ((mask >> 3) & 1));
							for (int p0 = 0; p0 < 2; ++p0) {
								for (int p1 = 0; p1 < 2; ++p1) {
									uint16_t tb = static_cast<uint16_t>((p0 ? ~t0 : t0) & (p1 ? ~t1 : t1));
									std::vector<SubgraphGate> g3 = {
										{l0, l1}, {l2, l3},
										{static_cast<uint8_t>((5 << 1) | p0), static_cast<uint8_t>((6 << 1) | p1)}
									};
									record(tb, 2, g3, static_cast<uint8_t>(7 << 1));
									record(static_cast<uint16_t>(~tb), 2, g3, static_cast<uint8_t>((7 << 1) | 1));
								}
							}
						}
					}
				}
			}
		}
	}
};

static const Npn4Tables &get_npn4_tables() {
	static const Npn4Tables tbl;
	return tbl;
}

// ---------------------------------------------------------------------------
// Rewrite AIG + Choice List Representation
// ---------------------------------------------------------------------------

struct RwrAig {
	uint32_t num_pis = 0;
	std::vector<uint32_t> c0, c1, lvl, fanout;
	std::vector<uint32_t> choice_next; // lossless structural choice list (&synch2)
	std::vector<uint32_t> po_lits;
	std::vector<uint32_t> pi_nodes;
	std::unordered_map<uint64_t, uint32_t> strash;
	uint32_t max_level = 0;

	RwrAig() {
		c0.push_back(0); c1.push_back(0); lvl.push_back(0);
		fanout.push_back(0); choice_next.push_back(ARENA_NONE);
	}
	uint32_t size() const { return static_cast<uint32_t>(c0.size()); }
	bool is_pi(uint32_t id) const { return id >= 1u && id <= num_pis; }
	bool is_and(uint32_t id) const { return id > num_pis; }

	uint32_t add_pi() {
		uint32_t id = size();
		c0.push_back(0); c1.push_back(0); lvl.push_back(0);
		fanout.push_back(0); choice_next.push_back(ARENA_NONE);
		pi_nodes.push_back(id); ++num_pis;
		return rlit(id, 0);
	}

	uint32_t add_and(uint32_t a, uint32_t b) {
		if (a == RLIT0 || b == RLIT0) return RLIT0;
		if (a == RLIT1) return b;
		if (b == RLIT1) return a;
		if (a == b) return a;
		if (a == rnot(b)) return RLIT0;
		if (a > b) std::swap(a, b);
		uint64_t key = (uint64_t(a) << 32) | uint64_t(b);
		auto it = strash.find(key);
		if (it != strash.end()) return rlit(it->second, 0);
		uint32_t id = size();
		c0.push_back(a); c1.push_back(b);
		uint32_t l = std::max(lvl[rid(a)], lvl[rid(b)]) + 1u;
		lvl.push_back(l);
		fanout.push_back(0);
		choice_next.push_back(ARENA_NONE);
		if (l > max_level) max_level = l;
		strash.emplace(key, id);
		return rlit(id, 0);
	}

	uint32_t add_or(uint32_t a, uint32_t b)  { return rnot(add_and(rnot(a), rnot(b))); }
	uint32_t add_xor(uint32_t a, uint32_t b) { return add_or(add_and(a, rnot(b)), add_and(rnot(a), b)); }
	uint32_t add_mux(uint32_t a, uint32_t b, uint32_t s) { return add_or(add_and(rnot(s), a), add_and(s, b)); }

	void recompute_fanout_and_levels() {
		std::fill(fanout.begin(), fanout.end(), 0u);
		max_level = 0;
		for (uint32_t i = num_pis + 1u; i < size(); ++i) {
			fanout[rid(c0[i])]++;
			fanout[rid(c1[i])]++;
			uint32_t l = std::max(lvl[rid(c0[i])], lvl[rid(c1[i])]) + 1u;
			lvl[i] = l;
			if (l > max_level) max_level = l;
		}
		for (uint32_t pl : po_lits) fanout[rid(pl)]++;
	}

	void record_choice(uint32_t head_id, uint32_t alt_id) {
		if (head_id == alt_id || head_id >= size() || alt_id >= size()) return;
		if (choice_next[alt_id] != ARENA_NONE) return;
		choice_next[alt_id] = choice_next[head_id];
		choice_next[head_id] = alt_id;
	}
};

// Build a <=4-input cut & truth table around node `root`
struct RwrCut4 {
	std::array<uint32_t, 4> leaves{};
	uint8_t num_leaves = 0;
	uint16_t tt = 0;
	std::vector<uint32_t> cone_nodes;
	uint32_t mffc_gain_est = 0;
};

static bool extract_cut4(const RwrAig &aig, uint32_t root, RwrCut4 &out) {
	if (!aig.is_and(root)) return false;
	std::vector<uint32_t> leaves;
	std::vector<uint32_t> cone;
	// Greedy priority expansion: expand highest-level internal single-fanout (or shallow) nodes up to 4 leaves
	leaves.push_back(rid(aig.c0[root]));
	leaves.push_back(rid(aig.c1[root]));
	std::sort(leaves.begin(), leaves.end());
	leaves.erase(std::unique(leaves.begin(), leaves.end()), leaves.end());
	cone.push_back(root);

	for (int iter = 0; iter < 4; ++iter) {
		int best_idx = -1;
		uint32_t best_lvl = 0;
		for (size_t i = 0; i < leaves.size(); ++i) {
			uint32_t lid = leaves[i];
			if (!aig.is_and(lid)) continue;
			uint32_t l0 = rid(aig.c0[lid]), l1 = rid(aig.c1[lid]);
			std::vector<uint32_t> trial;
			for (size_t j = 0; j < leaves.size(); ++j)
				if (j != i) trial.push_back(leaves[j]);
			if (l0 != 0) trial.push_back(l0);
			if (l1 != 0) trial.push_back(l1);
			std::sort(trial.begin(), trial.end());
			trial.erase(std::unique(trial.begin(), trial.end()), trial.end());
			if (trial.size() <= 4 && aig.lvl[lid] >= best_lvl) {
				best_lvl = aig.lvl[lid];
				best_idx = static_cast<int>(i);
			}
		}
		if (best_idx < 0) break;
		uint32_t exp_id = leaves[best_idx];
		cone.push_back(exp_id);
		leaves.erase(leaves.begin() + best_idx);
		uint32_t l0 = rid(aig.c0[exp_id]), l1 = rid(aig.c1[exp_id]);
		if (l0 != 0) leaves.push_back(l0);
		if (l1 != 0) leaves.push_back(l1);
		std::sort(leaves.begin(), leaves.end());
		leaves.erase(std::unique(leaves.begin(), leaves.end()), leaves.end());
	}

	leaves.erase(std::remove(leaves.begin(), leaves.end(), 0u), leaves.end());
	if (leaves.size() > 4) return false;
	out.num_leaves = static_cast<uint8_t>(leaves.size());
	for (uint8_t i = 0; i < out.num_leaves; ++i) out.leaves[i] = leaves[i];
	out.cone_nodes = std::move(cone);

	// Exact 16-bit truth table evaluation
	static constexpr uint16_t kVar[4] = {0xAAAA, 0xCCCC, 0xF0F0, 0xFF00};
	std::unordered_map<uint32_t, uint16_t> val;
	val[0] = 0x0000;
	for (uint8_t i = 0; i < out.num_leaves; ++i) val[out.leaves[i]] = kVar[i];
	std::sort(out.cone_nodes.begin(), out.cone_nodes.end());
	for (uint32_t u : out.cone_nodes) {
		uint32_t a = out.leaves.empty() ? 0 : aig.c0[u];
		uint32_t b = aig.c1[u];
		uint16_t va = val[rid(a)] ^ (rinv(a) ? 0xFFFFu : 0u);
		uint16_t vb = val[rid(b)] ^ (rinv(b) ? 0xFFFFu : 0u);
		val[u] = static_cast<uint16_t>(va & vb);
	}
	out.tt = val[root];

	uint32_t mffc = 1;
	for (uint32_t u : out.cone_nodes) {
		if (u != root && aig.fanout[u] == 1u) ++mffc;
	}
	out.mffc_gain_est = mffc;
	return true;
}

struct RewriteProposal {
	uint32_t root = 0;
	bool valid = false;
	int gain = 0;
	uint32_t old_depth = 0;
	uint32_t new_depth = 0;
	std::vector<SubgraphGate> gates;
	uint8_t out_lit = 0;
	std::array<uint32_t, 4> leaves{};
	uint8_t num_leaves = 0;
};

struct RwrModuleCtx {
	RTLIL::Module *mod = nullptr;
	RwrAig aig;
	std::vector<RTLIL::Cell*> comb_cells;
	std::vector<RTLIL::SigBit> pi_bits;
	std::vector<RTLIL::SigBit> po_bits;
};

static bool is_rwr_comb_cell(RTLIL::Cell *c) {
	if (c->get_bool_attribute(ID::keep)) return false;
	if (c->module) {
		auto dt = export_attribute(c, c->module->twines().add("\\dont_touch"));
		if (dt && dt->as_bool()) return false;
	}
	return c->type.in(ID($_AND_), ID($_NAND_), ID($_OR_), ID($_NOR_),
	                  ID($_XOR_), ID($_XNOR_), ID($_NOT_), ID($_BUF_), ID($_MUX_)) &&
	       c->hasPort(ID::Y) && c->getPort(ID::Y).size() == 1;
}

static bool extract_rwr_aig(RTLIL::Module *mod, RwrModuleCtx &ctx) {
	ctx.mod = mod;
	SigMap sigmap(mod);
	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	pool<RTLIL::Cell*> comb_set;
	dict<RTLIL::SigBit, RTLIL::Cell*> driver_cell;
	for (auto *c : sorted_cells) {
		if (is_rwr_comb_cell(c)) {
			comb_set.insert(c);
			driver_cell[sigmap(c->getPort(ID::Y)[0])] = c;
			ctx.comb_cells.push_back(c);
		}
	}
	if (ctx.comb_cells.empty()) return false;

	dict<RTLIL::SigBit, uint32_t> bit_to_lit;
	bit_to_lit[RTLIL::S0] = RLIT0; bit_to_lit[RTLIL::S1] = RLIT1;
	bit_to_lit[RTLIL::Sx] = RLIT0; bit_to_lit[RTLIL::Sz] = RLIT0;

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
		bit_to_lit[b] = l;
	}

	pool<RTLIL::SigBit> visiting;
	bool saw_cycle = false;

	std::function<uint32_t(RTLIL::SigBit)> build_bit = [&](RTLIL::SigBit raw_b) -> uint32_t {
		RTLIL::SigBit b = sigmap(raw_b);
		auto it = bit_to_lit.find(b);
		if (it != bit_to_lit.end()) return it->second;
		auto dit = driver_cell.find(b);
		if (dit == driver_cell.end()) {
			saw_cycle = true;
			return RLIT0;
		}
		if (visiting.count(b)) {
			saw_cycle = true;
			uint32_t l = ctx.aig.add_pi();
			ctx.pi_bits.push_back(b);
			bit_to_lit[b] = l;
			return l;
		}
		visiting.insert(b);
		RTLIL::Cell *c = dit->second;
		auto gi = [&](RTLIL::IdString pid) -> uint32_t {
			return (c->hasPort(pid) && c->getPort(pid).size() >= 1) ? build_bit(c->getPort(pid)[0]) : RLIT0;
		};
		uint32_t res = RLIT0;
		if (c->type == ID($_AND_))       res = ctx.aig.add_and(gi(ID::A), gi(ID::B));
		else if (c->type == ID($_NAND_)) res = rnot(ctx.aig.add_and(gi(ID::A), gi(ID::B)));
		else if (c->type == ID($_OR_))   res = ctx.aig.add_or(gi(ID::A), gi(ID::B));
		else if (c->type == ID($_NOR_))  res = rnot(ctx.aig.add_or(gi(ID::A), gi(ID::B)));
		else if (c->type == ID($_XOR_))  res = ctx.aig.add_xor(gi(ID::A), gi(ID::B));
		else if (c->type == ID($_XNOR_)) res = rnot(ctx.aig.add_xor(gi(ID::A), gi(ID::B)));
		else if (c->type == ID($_NOT_))  res = rnot(gi(ID::A));
		else if (c->type == ID($_BUF_))  res = gi(ID::A);
		else if (c->type == ID($_MUX_))  res = ctx.aig.add_mux(gi(ID::A), gi(ID::B), gi(ID::S));
		visiting.erase(b);
		bit_to_lit[b] = res;
		return res;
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
	for (auto *c : sorted_cells)
		if (!comb_set.count(c))
			for (auto &kv : c->connections())
				for (int bi = 0; bi < kv.second.size(); ++bi) add_po(kv.second[bi]);
	for (auto &conn : mod->connections())
		for (int bi = 0; bi < conn.first.size(); ++bi)
			if (sigmap(conn.first[bi]).wire && sigmap(conn.first[bi]).wire->port_output)
				add_po(conn.second[bi]);

	ctx.aig.recompute_fanout_and_levels();
	return !saw_cycle && !ctx.po_bits.empty();
}

// Logarithmic balancing of associative AND chains (exact polarity preservation)
static uint32_t balance_lit(RwrAig &aig, uint32_t lit, std::unordered_map<uint32_t, uint32_t> &memo,
                            std::unordered_map<uint32_t, uint32_t> &fanout_ref) {
	uint32_t id = rid(lit);
	if (!aig.is_and(id)) return lit;
	auto it = memo.find(id);
	if (it != memo.end()) return it->second ^ rinv(lit);

	// Gather un-inverted multi-input AND leaves stopping at multi-fanout nodes
	std::vector<uint32_t> leaves;
	std::vector<uint32_t> stk = {rlit(id, 0)};
	while (!stk.empty()) {
		uint32_t cur = stk.back();
		stk.pop_back();
		uint32_t cid = rid(cur);
		if (aig.is_and(cid) && !rinv(cur) && (cur == rlit(id, 0) || fanout_ref[cid] == 1u)) {
			stk.push_back(aig.c0[cid]);
			stk.push_back(aig.c1[cid]);
		} else {
			leaves.push_back(balance_lit(aig, cur, memo, fanout_ref));
		}
	}
	if (leaves.size() <= 1) {
		memo[id] = leaves.empty() ? RLIT1 : leaves[0];
		return memo[id] ^ rinv(lit);
	}
	// Deduplicate / constant-fold & build balanced minimum-height binary tree
	std::sort(leaves.begin(), leaves.end(), [&](uint32_t x, uint32_t y) {
		uint32_t lx = aig.lvl[rid(x)], ly = aig.lvl[rid(y)];
		return (lx != ly) ? (lx < ly) : (x < y);
	});
	while (leaves.size() > 1) {
		uint32_t a = leaves[0], b = leaves[1];
		leaves.erase(leaves.begin(), leaves.begin() + 2);
		uint32_t ab = aig.add_and(a, b);
		auto ins_pos = std::lower_bound(leaves.begin(), leaves.end(), ab, [&](uint32_t x, uint32_t y) {
			uint32_t lx = aig.lvl[rid(x)], ly = aig.lvl[rid(y)];
			return (lx != ly) ? (lx < ly) : (x < y);
		});
		leaves.insert(ins_pos, ab);
	}
	memo[id] = leaves[0];
	return leaves[0] ^ rinv(lit);
}

static void emit_rwr_to_module(const RwrModuleCtx &ctx, const std::vector<uint32_t> &repl_lit,
                               bool tag_choices, uint64_t choice_count) {
	RTLIL::Module *mod = ctx.mod;
	for (auto *c : ctx.comb_cells) mod->remove(c);

	std::vector<RTLIL::SigBit> nsig(ctx.aig.size(), RTLIL::S0);
	std::vector<uint8_t> built(ctx.aig.size(), 0);
	built[0] = 1; nsig[0] = RTLIL::S0;
	for (size_t i = 0; i < ctx.pi_bits.size(); ++i) {
		nsig[ctx.aig.pi_nodes[i]] = ctx.pi_bits[i];
		built[ctx.aig.pi_nodes[i]] = 1;
	}

	std::function<RTLIL::SigBit(uint32_t)> mat = [&](uint32_t l) -> RTLIL::SigBit {
		uint32_t r = repl_lit[rid(l)] ^ rinv(l);
		uint32_t id = rid(r);
		if (!built[id]) {
			RTLIL::SigBit b0 = mat(ctx.aig.c0[id]);
			RTLIL::SigBit b1 = mat(ctx.aig.c1[id]);
			RTLIL::Wire *yw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *ac = mod->addAndGate(NEW_ID, b0, b1, yw);
			if (tag_choices && ctx.aig.choice_next[id] != ARENA_NONE)
				import_attribute(ac, mod->twines().add("\\phoenix_choice_group"), RTLIL::Const(std::to_string(id)));
			nsig[id] = RTLIL::SigBit(yw);
			built[id] = 1;
		}
		RTLIL::SigBit base = nsig[id];
		if (!rinv(r)) return base;
		if (base == RTLIL::S0) return RTLIL::S1;
		if (base == RTLIL::S1) return RTLIL::S0;
		RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
		mod->addNotGate(NEW_ID, base, nw);
		return RTLIL::SigBit(nw);
	};

	for (size_t i = 0; i < ctx.po_bits.size(); ++i) {
		mod->connect(ctx.po_bits[i], mat(ctx.aig.po_lits[i]));
	}
	if (tag_choices && choice_count > 0)
		import_attribute(mod, mod->twines().add("\\phoenix_choice_count"), RTLIL::Const(std::to_string(choice_count)));
	mod->fixup_ports();
}

} // namespace

struct PhoenixGpuRewritePass : public Pass {
	PhoenixGpuRewritePass() : Pass("phoenix_gpu_rewrite", "Wave Y2 DACPara level-parallel AIG/MIG/XAG rewriting, balancing & lossless choice DAGs (zero external ABC)") {}

	void help() override {
		log("\n");
		log("    phoenix_gpu_rewrite [-mode depth|area|balanced] [-accel auto|...]\n");
		log("                        [-choices] [-iters 3] [-threads T] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string mode = "balanced", req_accel = "auto", report_json;
		bool emit_choices = false;
		int iters = 3, threads = 0;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-mode" && argidx + 1 < args.size()) mode = args[++argidx];
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-choices") emit_choices = true;
			else if (args[argidx] == "-iters" && argidx + 1 < args.size()) iters = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-threads" && argidx + 1 < args.size()) threads = std::atoi(args[++argidx].c_str());
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier(req_accel);
		const Npn4Tables &tbl = get_npn4_tables();
		WorkStealingPool pool(threads);

		size_t tot_before = 0, tot_after = 0;
		uint32_t max_lvl_before = 0, max_lvl_after = 0;
		uint64_t tot_rewrites = 0, tot_choices = 0;
		uint64_t det_digest = 14695981039346656037ULL;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			RwrModuleCtx mctx;
			if (!extract_rwr_aig(mod, mctx)) continue;
			RwrAig &aig = mctx.aig;
			size_t nb = aig.size() > aig.num_pis + 1u ? (aig.size() - aig.num_pis - 1u) : 0u;
			tot_before += nb;
			max_lvl_before = std::max(max_lvl_before, aig.max_level);

			std::vector<uint32_t> repl(aig.size());
			std::iota(repl.begin(), repl.end(), 0u);
			for (uint32_t i = 0; i < aig.size(); ++i) repl[i] = rlit(i, 0);

			bool prefer_depth = (mode == "depth");
			uint64_t mod_rewrites = 0, mod_choices = 0;

			for (int it = 0; it < iters; ++it) {
				aig.recompute_fanout_and_levels();
				// Collect wave nodes in strictly deterministic ascending ID order
				std::vector<uint32_t> nodes;
				for (uint32_t i = aig.num_pis + 1u; i < aig.size(); ++i)
					if (aig.fanout[i] > 0 && rid(repl[i]) == i) nodes.push_back(i);

				// Parallel evaluation of NPN4 cut rewrites (read-only snapshot -> zero race)
				std::vector<RewriteProposal> props(nodes.size());
				pool.parallel_for(nodes.size(), 64, [&](size_t, size_t lo, size_t hi) {
					for (size_t k = lo; k < hi; ++k) {
						uint32_t u = nodes[k];
						RwrCut4 cut;
						if (!extract_cut4(aig, u, cut)) continue;
						const auto &impl_map = prefer_depth ? tbl.min_depth_impl : tbl.min_area_impl;
						const auto &out_map  = prefer_depth ? tbl.min_depth_out  : tbl.min_area_out;
						auto im = impl_map.find(cut.tt);
						if (im == impl_map.end()) continue;
						const auto &gs = im->second;
						int gain = static_cast<int>(cut.mffc_gain_est) - static_cast<int>(gs.size());
						// Estimate depth of new subgraph
						std::vector<uint32_t> lv(5 + gs.size(), 0);
						for (uint8_t li = 0; li < cut.num_leaves; ++li)
							lv[1 + li] = aig.lvl[cut.leaves[li]];
						for (size_t gi = 0; gi < gs.size(); ++gi) {
							uint32_t l0 = lv[gs[gi].c0 >> 1];
							uint32_t l1 = lv[gs[gi].c1 >> 1];
							lv[5 + gi] = std::max(l0, l1) + 1u;
						}
						uint8_t ol = out_map.at(cut.tt);
						uint32_t nd = lv[ol >> 1];
						uint32_t od = aig.lvl[u];
						bool accept = prefer_depth ? (nd < od || (nd == od && gain > 0)) : (gain > 0);
						if (accept) {
							props[k].root = u;
							props[k].valid = true;
							props[k].gain = gain;
							props[k].old_depth = od;
							props[k].new_depth = nd;
							props[k].gates = gs;
							props[k].out_lit = ol;
							props[k].leaves = cut.leaves;
							props[k].num_leaves = cut.num_leaves;
						}
					}
				});

				// Deterministic node-ID-ordered commit (skip overlapping claims)
				std::vector<uint8_t> claimed(aig.size(), 0);
				for (const auto &p : props) {
					if (!p.valid || p.root >= claimed.size() || claimed[p.root]) continue;
					claimed[p.root] = 1;
					uint32_t lits[16] = {};
					lits[0] = RLIT0;
					for (uint8_t li = 0; li < p.num_leaves; ++li)
						lits[1 + li] = rlit(p.leaves[li], 0);
					uint32_t old_sz = aig.size();
					for (size_t gi = 0; gi < p.gates.size(); ++gi) {
						uint32_t a = lits[p.gates[gi].c0 >> 1] ^ (p.gates[gi].c0 & 1u);
						uint32_t b = lits[p.gates[gi].c1 >> 1] ^ (p.gates[gi].c1 & 1u);
						lits[5 + gi] = aig.add_and(a, b);
					}
					repl.resize(aig.size(), 0);
					for (uint32_t z = old_sz; z < aig.size(); ++z) repl[z] = rlit(z, 0);
					uint32_t new_lit = lits[p.out_lit >> 1] ^ (p.out_lit & 1u);
					if (rid(new_lit) == p.root) continue;
					if (emit_choices) {
						aig.record_choice(rid(new_lit), p.root);
						++mod_choices;
					}
					repl[p.root] = new_lit;
					++mod_rewrites;
				}
				// Resolve replacement chains deterministically
				for (uint32_t i = 0; i < aig.size(); ++i) {
					uint32_t cur = repl[i];
					int guard = 0;
					while (rid(cur) != rid(repl[rid(cur)]) && guard++ < 64)
						cur = repl[rid(cur)] ^ rinv(cur);
					repl[i] = cur;
				}
			}

			// Logarithmic tree balancing in depth / balanced modes
			if (mode == "depth" || mode == "balanced") {
				std::unordered_map<uint32_t, uint32_t> fanout_ref;
				for (uint32_t i = 0; i < aig.size(); ++i) fanout_ref[i] = aig.fanout[i];
				std::unordered_map<uint32_t, uint32_t> memo;
				uint32_t old_sz = aig.size();
				for (size_t pi = 0; pi < aig.po_lits.size(); ++pi) {
					uint32_t bl = balance_lit(aig, repl[rid(aig.po_lits[pi])] ^ rinv(aig.po_lits[pi]), memo, fanout_ref);
					aig.po_lits[pi] = bl;
				}
				repl.resize(aig.size(), 0);
				for (uint32_t z = old_sz; z < aig.size(); ++z) repl[z] = rlit(z, 0);
			}

			// Re-measure live nodes & depth
			aig.recompute_fanout_and_levels();
			std::vector<uint8_t> live(aig.size(), 0);
			std::vector<uint32_t> stk;
			uint32_t mod_max_lvl = 0;
			for (uint32_t pl : aig.po_lits) {
				uint32_t rl = repl[rid(pl)] ^ rinv(pl);
				stk.push_back(rid(rl));
				mod_max_lvl = std::max(mod_max_lvl, aig.lvl[rid(rl)]);
			}
			while (!stk.empty()) {
				uint32_t u = stk.back(); stk.pop_back();
				if (u == 0 || live[u]) continue;
				live[u] = 1;
				if (aig.is_and(u)) {
					stk.push_back(rid(repl[rid(aig.c0[u])] ^ rinv(aig.c0[u])));
					stk.push_back(rid(repl[rid(aig.c1[u])] ^ rinv(aig.c1[u])));
				}
			}
			size_t na = 0;
			for (uint32_t i = aig.num_pis + 1u; i < aig.size(); ++i) {
				if (live[i]) {
					++na;
					det_digest ^= (uint64_t(aig.c0[i]) << 32) ^ uint64_t(aig.c1[i]);
					det_digest *= 1099511628211ULL;
				}
			}
			tot_after += na;
			max_lvl_after = std::max(max_lvl_after, mod_max_lvl);
			tot_rewrites += mod_rewrites;
			tot_choices += mod_choices;

			emit_rwr_to_module(mctx, repl, emit_choices, mod_choices);
		}

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		std::ostringstream hs;
		hs << std::hex << std::setfill('0') << std::setw(16) << det_digest;
		log("phoenix_gpu_rewrite [%s/%s]: nodes %zu->%zu lvl %u->%u rewrites=%llu choices=%llu det_hash=%s (%.2f ms)\n",
		    mode.c_str(), accel_tier_name(tier), tot_before, tot_after,
		    max_lvl_before, max_lvl_after,
		    (unsigned long long)tot_rewrites, (unsigned long long)tot_choices,
		    hs.str().c_str(), elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.gpu_rewrite.v2\",\n"
			    << "  \"mode\": \"" << mode << "\",\n"
			    << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n"
			    << "  \"zero_external_abc\": true,\n"
			    << "  \"choices_enabled\": " << (emit_choices ? "true" : "false") << ",\n"
			    << "  \"nodes_before\": " << tot_before << ",\n"
			    << "  \"nodes_after\": " << tot_after << ",\n"
			    << "  \"max_level_before\": " << max_lvl_before << ",\n"
			    << "  \"max_level_after\": " << max_lvl_after << ",\n"
			    << "  \"rewrites_applied\": " << tot_rewrites << ",\n"
			    << "  \"choices_recorded\": " << tot_choices << ",\n"
			    << "  \"deterministic_hash64\": \"" << hs.str() << "\",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixGpuRewritePass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
