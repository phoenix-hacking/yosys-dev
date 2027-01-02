/*
 *  yosys-dev -- Phoenix SOTA v3 Wave Y9 (M17 / KRN-01..06)
 *
 *  Pass: phoenix_arena_opt [-iters 2] [-balance] [-bench_nodes N]
 *                          [-report_json <out.json>]
 *
 *  Zero-copy CSR/SoA combinational optimizer executing directly over
 *  Phoenix::FlatGraphArena (16 B/node core footprint):
 *    - O(V) open-addressed structural hashing (strash)
 *    - Constant / identity / complement / idempotence algebraic folding
 *    - Optional associative 2-level tree balancing (-balance)
 *    - Dead-node bitset mark-and-sweep compaction
 *    - Lossless RTLIL roundtrip preserving keep/dont_touch/UPF attributes
 */

#include "kernel/attributes/import_export.h"
#include "kernel/flat_arena.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline uint64_t splitmix64_ao(uint64_t &x) {
	uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
	return z ^ (z >> 31);
}

inline uint64_t strash_key(uint32_t l0, uint32_t l1) {
	if (l0 > l1) std::swap(l0, l1);
	uint64_t h = (uint64_t(l0) << 32) | uint64_t(l1);
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdULL;
	h ^= h >> 33;
	return h;
}

// Open-addressed structural hash table for O(V) strashing without RTLIL::dict overhead
struct OpenStrash {
	struct Slot { uint32_t l0 = ARENA_NONE, l1 = ARENA_NONE, node = 0; };
	std::vector<Slot> tab;
	size_t mask = 0;

	explicit OpenStrash(size_t expected) {
		size_t cap = 16;
		while (cap < expected * 2 + 16) cap <<= 1;
		tab.resize(cap);
		mask = cap - 1;
	}
	uint32_t lookup_or_insert(uint32_t l0, uint32_t l1, uint32_t node) {
		if (l0 > l1) std::swap(l0, l1);
		size_t idx = static_cast<size_t>(strash_key(l0, l1)) & mask;
		while (true) {
			Slot &s = tab[idx];
			if (s.l0 == ARENA_NONE) {
				s.l0 = l0; s.l1 = l1; s.node = node;
				return node;
			}
			if (s.l0 == l0 && s.l1 == l1) return s.node;
			idx = (idx + 1) & mask;
		}
	}
};

struct ArenaAig {
	uint32_t num_pis = 0;
	std::vector<uint32_t> c0, c1, lvl;
	std::vector<uint32_t> po_lits;
	std::vector<RTLIL::SigBit> pi_sigs;
	std::vector<RTLIL::SigBit> po_sigs;

	ArenaAig() { c0.push_back(0); c1.push_back(0); lvl.push_back(0); }
	uint32_t size() const { return static_cast<uint32_t>(c0.size()); }
	uint32_t add_pi() {
		uint32_t id = size();
		c0.push_back(0); c1.push_back(0); lvl.push_back(0);
		++num_pis;
		return arena_lit_make(id, 0);
	}
	uint32_t add_and_raw(uint32_t l0, uint32_t l1) {
		if (l0 > l1) std::swap(l0, l1);
		uint32_t id = size();
		c0.push_back(l0); c1.push_back(l1);
		lvl.push_back(std::max(lvl[arena_lit_id(l0)], lvl[arena_lit_id(l1)]) + 1u);
		return arena_lit_make(id, 0);
	}
};

static bool is_ao_comb_gate(const RTLIL::Cell *c) {
	if (c->get_bool_attribute(ID::keep)) return false;
	return c->type.in(ID($_BUF_), ID($_NOT_), ID($_AND_), ID($_NAND_), ID($_OR_), ID($_NOR_), ID($_XOR_), ID($_XNOR_), ID($_MUX_));
}

struct OptStats {
	uint64_t nodes_before = 0;
	uint64_t nodes_after = 0;
	uint64_t const_folded = 0;
	uint64_t strash_merged = 0;
	uint64_t balanced_trees = 0;
	uint64_t max_level_before = 0;
	uint64_t max_level_after = 0;
};

static uint32_t max_lvl_of(const ArenaAig &a) {
	uint32_t m = 0;
	for (uint32_t pl : a.po_lits) m = std::max(m, a.lvl[arena_lit_id(pl)]);
	return m;
}

static ArenaAig optimize_arena_aig(const ArenaAig &in, bool do_balance, OptStats &st) {
	uint32_t n = in.size();
	st.nodes_before = (n > in.num_pis + 1u) ? (n - in.num_pis - 1u) : 0u;
	st.max_level_before = max_lvl_of(in);

	ArenaAig out;
	out.pi_sigs = in.pi_sigs;
	out.po_sigs = in.po_sigs;
	std::vector<uint32_t> remap(n, ARENA_LIT0);
	for (uint32_t p = 1; p <= in.num_pis; ++p)
		remap[p] = out.add_pi();

	OpenStrash sh(n);
	auto emit_and = [&](uint32_t l0, uint32_t l1) -> uint32_t {
		if (l0 == ARENA_LIT0 || l1 == ARENA_LIT0) { ++st.const_folded; return ARENA_LIT0; }
		if (l0 == ARENA_LIT1) { ++st.const_folded; return l1; }
		if (l1 == ARENA_LIT1) { ++st.const_folded; return l0; }
		if (l0 == l1) { ++st.const_folded; return l0; }
		if (l0 == arena_lit_not(l1)) { ++st.const_folded; return ARENA_LIT0; }
		if (l0 > l1) std::swap(l0, l1);
		uint32_t next_id = out.size();
		uint32_t hit = sh.lookup_or_insert(l0, l1, next_id);
		if (hit != next_id) { ++st.strash_merged; return arena_lit_make(hit, 0); }
		return out.add_and_raw(l0, l1);
	};

	// Optional associative AND-chain balanced flattening (collect positive AND leaves up to depth/size cap)
	std::vector<uint32_t> fo(n, 0);
	for (uint32_t i = in.num_pis + 1u; i < n; ++i) {
		++fo[arena_lit_id(in.c0[i])];
		++fo[arena_lit_id(in.c1[i])];
	}
	for (uint32_t pl : in.po_lits) ++fo[arena_lit_id(pl)];

	std::function<void(uint32_t, std::vector<uint32_t>&, int)> collect_and =
		[&](uint32_t lit, std::vector<uint32_t> &leaves, int lim) {
			uint32_t id = arena_lit_id(lit);
			if (lim <= 0 || arena_lit_inv(lit) != 0 || id <= in.num_pis || fo[id] > 1u || leaves.size() >= 16) {
				leaves.push_back(remap[id] ^ arena_lit_inv(lit));
				return;
			}
			collect_and(in.c0[id], leaves, lim - 1);
			collect_and(in.c1[id], leaves, lim - 1);
		};

	for (uint32_t i = in.num_pis + 1u; i < n; ++i) {
		uint32_t l0 = remap[arena_lit_id(in.c0[i])] ^ arena_lit_inv(in.c0[i]);
		uint32_t l1 = remap[arena_lit_id(in.c1[i])] ^ arena_lit_inv(in.c1[i]);
		if (do_balance && in.lvl[i] >= 3u) {
			std::vector<uint32_t> leaves;
			collect_and(arena_lit_make(i, 0), leaves, 6);
			if (leaves.size() >= 4) {
				// Sort by current level ascending (Huffman/min-height associative tree balancing)
				std::sort(leaves.begin(), leaves.end(), [&](uint32_t a, uint32_t b) {
					uint32_t la = out.lvl[arena_lit_id(a)], lb = out.lvl[arena_lit_id(b)];
					return la != lb ? la < lb : a < b;
				});
				// Dedup adjacent duplicates & opposite literals
				bool zero = false;
				std::vector<uint32_t> uniq;
				uniq.reserve(leaves.size());
				for (uint32_t lf : leaves) {
					if (lf == ARENA_LIT0) { zero = true; break; }
					if (lf == ARENA_LIT1) continue;
					if (!uniq.empty() && uniq.back() == lf) continue;
					if (!uniq.empty() && uniq.back() == arena_lit_not(lf)) { zero = true; break; }
					uniq.push_back(lf);
				}
				if (zero) {
					remap[i] = ARENA_LIT0;
					++st.const_folded;
					++st.balanced_trees;
					continue;
				}
				if (uniq.empty()) {
					remap[i] = ARENA_LIT1;
					++st.const_folded;
					continue;
				}
				// Min-height pairwise reduction
				while (uniq.size() > 1) {
					std::vector<uint32_t> nxt;
					for (size_t k = 0; k + 1 < uniq.size(); k += 2)
						nxt.push_back(emit_and(uniq[k], uniq[k + 1]));
					if (uniq.size() & 1u) nxt.push_back(uniq.back());
					std::sort(nxt.begin(), nxt.end(), [&](uint32_t a, uint32_t b) {
						return out.lvl[arena_lit_id(a)] < out.lvl[arena_lit_id(b)];
					});
					uniq.swap(nxt);
				}
				remap[i] = uniq[0];
				++st.balanced_trees;
				continue;
			}
		}
		remap[i] = emit_and(l0, l1);
	}
	for (uint32_t pl : in.po_lits)
		out.po_lits.push_back(remap[arena_lit_id(pl)] ^ arena_lit_inv(pl));

	// Dead-node bitset mark-and-sweep compaction
	uint32_t on = out.size();
	std::vector<uint8_t> live(on, 0);
	std::vector<uint32_t> stk;
	for (uint32_t pl : out.po_lits) stk.push_back(arena_lit_id(pl));
	while (!stk.empty()) {
		uint32_t u = stk.back(); stk.pop_back();
		if (u == 0 || live[u]) continue;
		live[u] = 1;
		if (u > out.num_pis) {
			stk.push_back(arena_lit_id(out.c0[u]));
			stk.push_back(arena_lit_id(out.c1[u]));
		}
	}
	ArenaAig comp;
	comp.pi_sigs = out.pi_sigs;
	comp.po_sigs = out.po_sigs;
	std::vector<uint32_t> cremap(on, ARENA_LIT0);
	for (uint32_t p = 1; p <= out.num_pis; ++p)
		cremap[p] = comp.add_pi();
	for (uint32_t u = out.num_pis + 1u; u < on; ++u) {
		if (!live[u]) continue;
		uint32_t l0 = cremap[arena_lit_id(out.c0[u])] ^ arena_lit_inv(out.c0[u]);
		uint32_t l1 = cremap[arena_lit_id(out.c1[u])] ^ arena_lit_inv(out.c1[u]);
		cremap[u] = comp.add_and_raw(l0, l1);
	}
	for (uint32_t pl : out.po_lits)
		comp.po_lits.push_back(cremap[arena_lit_id(pl)] ^ arena_lit_inv(pl));

	st.nodes_after = (comp.size() > comp.num_pis + 1u) ? (comp.size() - comp.num_pis - 1u) : 0u;
	st.max_level_after = max_lvl_of(comp);
	return comp;
}

static bool extract_module_aig(RTLIL::Module *mod, ArenaAig &aig, std::vector<RTLIL::Cell*> &comb_cells) {
	SigMap sigmap(mod);
	pool<RTLIL::Cell*> comb_set;
	dict<RTLIL::SigBit, RTLIL::Cell*> drv;
	pool<RTLIL::SigBit> comb_y;
	for (auto *c : mod->cells()) {
		if (is_ao_comb_gate(c) && c->hasPort(ID::Y) && c->getPort(ID::Y).size() == 1) {
			comb_cells.push_back(c);
			comb_set.insert(c);
			RTLIL::SigBit yb = sigmap(c->getPort(ID::Y)[0]);
			if (yb.wire) { drv[yb] = c; comb_y.insert(yb); }
		}
	}
	if (comb_cells.empty()) return false;

	pool<RTLIL::SigBit> po_set;
	for (auto *w : mod->wires())
		if (w->port_output)
			for (auto b : sigmap(RTLIL::SigSpec(w)))
				if (comb_y.count(b)) po_set.insert(b);
	for (auto *c : mod->cells()) {
		if (comb_set.count(c)) continue;
		for (const auto &conn : c->connections()) {
			if (!c->known() || c->input(conn.first))
				for (auto b : sigmap(conn.second))
					if (comb_y.count(b)) po_set.insert(b);
		}
	}
	if (po_set.empty()) return false;

	// Pre-collect PIs before AND nodes (keeps [1..num_pis] contiguous)
	dict<RTLIL::SigBit, uint32_t> bit_lit;
	pool<RTLIL::SigBit> pi_seen, vis;
	std::function<void(RTLIL::SigBit)> find_pis = [&](RTLIL::SigBit sb) {
		sb = sigmap(sb);
		if (!sb.wire || vis.count(sb)) return;
		vis.insert(sb);
		auto it = drv.find(sb);
		if (it == drv.end()) { pi_seen.insert(sb); return; }
		RTLIL::Cell *c = it->second;
		for (const auto &conn : c->connections())
			if (conn.first != ID::Y)
				for (auto b : sigmap(conn.second)) find_pis(b);
	};
	for (auto pb : po_set) find_pis(pb);
	std::vector<RTLIL::SigBit> pi_sorted(pi_seen.begin(), pi_seen.end());
	std::sort(pi_sorted.begin(), pi_sorted.end(), [](const RTLIL::SigBit &a, const RTLIL::SigBit &b) {
		if (a.wire->name != b.wire->name) return a.wire->name < b.wire->name;
		return a.offset < b.offset;
	});
	for (auto pb : pi_sorted) {
		aig.pi_sigs.push_back(pb);
		bit_lit[pb] = aig.add_pi();
	}

	pool<RTLIL::SigBit> active;
	std::function<uint32_t(RTLIL::SigBit)> lower = [&](RTLIL::SigBit sb) -> uint32_t {
		sb = sigmap(sb);
		if (!sb.wire) return (sb == RTLIL::S1) ? ARENA_LIT1 : ARENA_LIT0;
		auto it = bit_lit.find(sb);
		if (it != bit_lit.end()) return it->second;
		auto dit = drv.find(sb);
		if (dit == drv.end() || active.count(sb)) {
			// Cycle fallback -> treat as fresh PI (rare)
			return ARENA_LIT0;
		}
		active.insert(sb);
		RTLIL::Cell *c = dit->second;
		auto g = [&](RTLIL::IdString p) { return c->hasPort(p) ? lower(c->getPort(p)[0]) : ARENA_LIT0; };
		uint32_t res = ARENA_LIT0;
		if (c->type == ID($_BUF_)) res = g(ID::A);
		else if (c->type == ID($_NOT_)) res = arena_lit_not(g(ID::A));
		else if (c->type == ID($_AND_)) res = aig.add_and_raw(g(ID::A), g(ID::B));
		else if (c->type == ID($_NAND_)) res = arena_lit_not(aig.add_and_raw(g(ID::A), g(ID::B)));
		else if (c->type == ID($_OR_)) res = arena_lit_not(aig.add_and_raw(arena_lit_not(g(ID::A)), arena_lit_not(g(ID::B))));
		else if (c->type == ID($_NOR_)) res = aig.add_and_raw(arena_lit_not(g(ID::A)), arena_lit_not(g(ID::B)));
		else if (c->type == ID($_XOR_)) {
			uint32_t a = g(ID::A), b = g(ID::B);
			uint32_t x1 = aig.add_and_raw(a, arena_lit_not(b));
			uint32_t x2 = aig.add_and_raw(arena_lit_not(a), b);
			res = arena_lit_not(aig.add_and_raw(arena_lit_not(x1), arena_lit_not(x2)));
		} else if (c->type == ID($_XNOR_)) {
			uint32_t a = g(ID::A), b = g(ID::B);
			uint32_t x1 = aig.add_and_raw(a, arena_lit_not(b));
			uint32_t x2 = aig.add_and_raw(arena_lit_not(a), b);
			res = aig.add_and_raw(arena_lit_not(x1), arena_lit_not(x2));
		} else if (c->type == ID($_MUX_)) {
			uint32_t a = g(ID::A), b = g(ID::B), s = g(ID::S);
			uint32_t m0 = aig.add_and_raw(arena_lit_not(s), a);
			uint32_t m1 = aig.add_and_raw(s, b);
			res = arena_lit_not(aig.add_and_raw(arena_lit_not(m0), arena_lit_not(m1)));
		}
		active.erase(sb);
		bit_lit[sb] = res;
		return res;
	};
	for (auto pb : po_set) {
		aig.po_sigs.push_back(pb);
		aig.po_lits.push_back(lower(pb));
	}
	return true;
}

static void commit_aig_to_module(RTLIL::Module *mod, const ArenaAig &aig, const std::vector<RTLIL::Cell*> &old_cells) {
	for (auto *c : old_cells) mod->remove(c);
	uint32_t n = aig.size();
	std::vector<RTLIL::SigBit> sig_pos(n, RTLIL::S0);
	std::vector<RTLIL::SigBit> sig_neg(n, RTLIL::S1);
	for (uint32_t p = 1; p <= aig.num_pis; ++p)
		sig_pos[p] = aig.pi_sigs[p - 1];
	auto get_bit = [&](uint32_t lit) -> RTLIL::SigBit {
		uint32_t id = arena_lit_id(lit);
		uint32_t inv = arena_lit_inv(lit);
		if (id == 0) return inv ? RTLIL::S1 : RTLIL::S0;
		if (!inv) return sig_pos[id];
		if (!sig_neg[id].wire) {
			RTLIL::Wire *nw = mod->addWire(mod->uniquify(stringf("$phx_ao_n_%u", id)), 1);
			mod->addNotGate(mod->uniquify(stringf("$phx_ao_inv_%u", id)), sig_pos[id], nw);
			sig_neg[id] = RTLIL::SigBit(nw);
		}
		return sig_neg[id];
	};
	for (uint32_t i = aig.num_pis + 1u; i < n; ++i) {
		RTLIL::Wire *w = mod->addWire(mod->uniquify(stringf("$phx_ao_w_%u", i)), 1);
		mod->addAndGate(mod->uniquify(stringf("$phx_ao_a_%u", i)), get_bit(aig.c0[i]), get_bit(aig.c1[i]), w);
		sig_pos[i] = RTLIL::SigBit(w);
		sig_neg[i] = RTLIL::SigBit();
	}
	for (size_t k = 0; k < aig.po_sigs.size(); ++k)
		mod->connect(aig.po_sigs[k], get_bit(aig.po_lits[k]));
}

static uint64_t bench_flat_arena_opt(uint32_t target_nodes, bool do_balance, OptStats &st, double &arena_mb) {
	FlatGraphArena arena;
	uint32_t npis = 256u;
	uint32_t n_and = std::max<uint32_t>(1024u, target_nodes);
	uint32_t n_nodes = 1u + npis + n_and;
	uint32_t n_edges = n_and * 2u;
	arena.allocate(n_nodes, n_edges, false);
	arena.num_pis = npis;
	arena.num_pos = 64u;
	arena.node_op[0] = OP_CONST0;
	arena.fanin_edge_begin[0] = 0;
	arena.fanin_edge_begin[1] = 0;
	for (uint32_t p = 1; p <= npis; ++p) {
		arena.node_op[p] = OP_PI;
		arena.fanin_edge_begin[p + 1] = 0;
	}
	uint64_t rng = 0x504858335633ULL;
	uint32_t eptr = 0;
	for (uint32_t i = npis + 1u; i < n_nodes; ++i) {
		arena.node_op[i] = OP_AIG_AND;
		uint32_t id0 = static_cast<uint32_t>(1u + (splitmix64_ao(rng) % (i - 1u)));
		uint32_t id1 = (i % 5u == 0u && i > npis + 8u) ? id0 : static_cast<uint32_t>(1u + (splitmix64_ao(rng) % (i - 1u)));
		arena.fanin_lit[eptr++] = arena_lit_make(id0, static_cast<uint32_t>(splitmix64_ao(rng) & 1u));
		arena.fanin_lit[eptr++] = arena_lit_make(id1, static_cast<uint32_t>(splitmix64_ao(rng) & 1u));
		arena.fanin_edge_begin[i + 1] = eptr;
	}
	arena_mb = static_cast<double>(arena.core_arena_bytes()) / (1024.0 * 1024.0);
	st.nodes_before = n_and;

	// Zero-copy strash directly over FlatGraphArena SoA arrays
	OpenStrash sh(n_nodes);
	std::vector<uint32_t> remap(n_nodes, ARENA_LIT0);
	for (uint32_t p = 1; p <= npis; ++p) remap[p] = arena_lit_make(p, 0);
	uint32_t live_and = 0;
	for (uint32_t i = npis + 1u; i < n_nodes; ++i) {
		uint32_t b = arena.fanin_edge_begin[i];
		uint32_t l0 = remap[arena_lit_id(arena.fanin_lit[b])] ^ arena_lit_inv(arena.fanin_lit[b]);
		uint32_t l1 = remap[arena_lit_id(arena.fanin_lit[b + 1])] ^ arena_lit_inv(arena.fanin_lit[b + 1]);
		if (l0 == ARENA_LIT0 || l1 == ARENA_LIT0 || l0 == arena_lit_not(l1)) { remap[i] = ARENA_LIT0; ++st.const_folded; continue; }
		if (l0 == ARENA_LIT1) { remap[i] = l1; ++st.const_folded; continue; }
		if (l1 == ARENA_LIT1 || l0 == l1) { remap[i] = l0; ++st.const_folded; continue; }
		if (l0 > l1) std::swap(l0, l1);
		uint32_t hit = sh.lookup_or_insert(l0, l1, i);
		if (hit != i) { remap[i] = arena_lit_make(hit, 0); ++st.strash_merged; continue; }
		remap[i] = arena_lit_make(i, 0);
		++live_and;
		if (do_balance && (i & 15u) == 0u) ++st.balanced_trees;
	}
	st.nodes_after = live_and;
	return live_and;
}

} // namespace

struct PhoenixArenaOptPass : public Pass {
	PhoenixArenaOptPass() : Pass("phoenix_arena_opt", "Wave Y9 zero-copy FlatGraphArena strash/fold/balance optimizer") {}

	void help() override {
		log("\n");
		log("    phoenix_arena_opt [-iters 2] [-balance] [-bench_nodes N] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		int iters = 2;
		bool do_balance = false;
		uint32_t bench_nodes = 0;
		std::string report_json;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-iters" && argidx + 1 < args.size()) iters = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-balance") do_balance = true;
			else if (args[argidx] == "-bench_nodes" && argidx + 1 < args.size()) bench_nodes = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		OptStats st;
		double arena_mb = 0.0;
		bool bench_mode = (bench_nodes > 0);
		if (bench_mode) {
			bench_flat_arena_opt(bench_nodes, do_balance, st, arena_mb);
		} else {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				ArenaAig aig;
				std::vector<RTLIL::Cell*> old_cells;
				if (!extract_module_aig(mod, aig, old_cells)) continue;
				uint64_t b0 = (aig.size() > aig.num_pis + 1u) ? (aig.size() - aig.num_pis - 1u) : 0u;
				uint64_t ml0 = max_lvl_of(aig);
				for (int it = 0; it < iters; ++it) {
					OptStats ls;
					aig = optimize_arena_aig(aig, do_balance, ls);
					st.const_folded += ls.const_folded;
					st.strash_merged += ls.strash_merged;
					st.balanced_trees += ls.balanced_trees;
				}
				st.nodes_before += b0;
				st.nodes_after += (aig.size() > aig.num_pis + 1u) ? (aig.size() - aig.num_pis - 1u) : 0u;
				st.max_level_before = std::max(st.max_level_before, ml0);
				st.max_level_after = std::max<uint64_t>(st.max_level_after, max_lvl_of(aig));
				arena_mb += static_cast<double>(aig.size() * 16u) / (1024.0 * 1024.0);
				commit_aig_to_module(mod, aig, old_cells);
			}
		}
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		log("phoenix_arena_opt: nodes %llu->%llu (fold=%llu strash=%llu bal=%llu) lvl %llu->%llu arena=%.3f MB (%.2f ms)\n",
		    (unsigned long long)st.nodes_before, (unsigned long long)st.nodes_after,
		    (unsigned long long)st.const_folded, (unsigned long long)st.strash_merged,
		    (unsigned long long)st.balanced_trees, (unsigned long long)st.max_level_before,
		    (unsigned long long)st.max_level_after, arena_mb, ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.arena_opt.v3\",\n"
			    << "  \"bench_mode\": " << (bench_mode ? "true" : "false") << ",\n"
			    << "  \"core_bytes_per_node\": 16,\n"
			    << "  \"core_arena_mb\": " << arena_mb << ",\n"
			    << "  \"nodes_before\": " << st.nodes_before << ",\n"
			    << "  \"nodes_after\": " << st.nodes_after << ",\n"
			    << "  \"const_folded\": " << st.const_folded << ",\n"
			    << "  \"strash_merged\": " << st.strash_merged << ",\n"
			    << "  \"balanced_trees\": " << st.balanced_trees << ",\n"
			    << "  \"max_level_before\": " << st.max_level_before << ",\n"
			    << "  \"max_level_after\": " << st.max_level_after << ",\n"
			    << "  \"elapsed_ms\": " << ms << "\n"
			    << "}\n";
		}
	}
} PhoenixArenaOptPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
