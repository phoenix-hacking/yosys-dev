/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Pass: phoenix_mig_xag [-mode depth|area] [-report_json <path>]
 *
 *  Majority-Inverter Graph (3-input MAJ) + explicit XOR2 (XAG) subject graph
 *  with MIG algebraic axioms (commutativity, majority, relevance, associativity,
 *  complementary associativity, distributivity, inverter propagation), XAG
 *  XOR-cancellation / factoring rules, and K=4 NPN-canonical cut resynthesis.
 *
 *  References:
 *    - Amarù, Gaillardon, & De Micheli, "Majority-Inverter Graph: A New
 *      Paradigm for Logic Optimization," IEEE TCAD 2016
 *    - Riener et al., "Exact DAG-Aware Synthesis of XAGs," DATE 2019
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// Literal encoding: (node_id << 1) | inv
// Node 0 is constant 0 -> lit 0 = 0, lit 1 = 1
static inline uint32_t lit_make(uint32_t id, uint32_t inv = 0) { return (id << 1) | (inv & 1u); }
static inline uint32_t lit_id(uint32_t lit) { return lit >> 1; }
static inline uint32_t lit_inv(uint32_t lit) { return lit & 1u; }
static inline uint32_t lit_not(uint32_t lit) { return lit ^ 1u; }
static constexpr uint32_t LIT0 = 0u;
static constexpr uint32_t LIT1 = 1u;

enum class NodeKind : uint8_t { CONST0 = 0, PI = 1, MAJ = 2, XOR = 3 };

struct MigNode {
	NodeKind kind = NodeKind::CONST0;
	uint32_t c0 = 0;
	uint32_t c1 = 0;
	uint32_t c2 = 0;
};

struct MigKey {
	uint8_t kind;
	uint32_t c0, c1, c2;
	bool operator==(const MigKey &o) const {
		return kind == o.kind && c0 == o.c0 && c1 == o.c1 && c2 == o.c2;
	}
};

struct MigKeyHash {
	size_t operator()(const MigKey &k) const {
		uint64_t h = 1469598103934665603ULL;
		auto mix = [&](uint64_t v) {
			h ^= v;
			h *= 1099511628211ULL;
		};
		mix(k.kind);
		mix(k.c0);
		mix(k.c1);
		mix(k.c2);
		return static_cast<size_t>(h);
	}
};

// ---------------------------------------------------------------------------
// 4-input NPN Canonicalization helpers (exact 16-bit truth tables)
// ---------------------------------------------------------------------------

constexpr std::array<std::array<uint8_t, 4>, 24> kPerms4 = {{
	{0,1,2,3}, {0,1,3,2}, {0,2,1,3}, {0,2,3,1}, {0,3,1,2}, {0,3,2,1},
	{1,0,2,3}, {1,0,3,2}, {1,2,0,3}, {1,2,3,0}, {1,3,0,2}, {1,3,2,0},
	{2,0,1,3}, {2,0,3,1}, {2,1,0,3}, {2,1,3,0}, {2,3,0,1}, {2,3,1,0},
	{3,0,1,2}, {3,0,2,1}, {3,1,0,2}, {3,1,2,0}, {3,2,0,1}, {3,2,1,0}
}};

constexpr uint16_t kVarTT[4] = {0xAAAA, 0xCCCC, 0xF0F0, 0xFF00};

inline uint16_t tt_maj3(uint16_t a, uint16_t b, uint16_t c) {
	return static_cast<uint16_t>((a & b) | (b & c) | (a & c));
}

inline uint16_t apply_npn4(uint16_t tt, uint8_t perm_idx, uint8_t in_neg, uint8_t out_neg) {
	const auto &p = kPerms4[perm_idx];
	uint16_t res = 0;
	for (int m = 0; m < 16; ++m) {
		int src = 0;
		for (int i = 0; i < 4; ++i) {
			int bit = ((m >> i) & 1) ^ ((in_neg >> i) & 1);
			src |= (bit << p[i]);
		}
		int val = ((tt >> src) & 1) ^ (out_neg & 1);
		res |= static_cast<uint16_t>(val << m);
	}
	return res;
}

struct NpnCanon {
	uint16_t canon_tt = 0;
	uint8_t perm_idx = 0;
	uint8_t in_neg = 0;
	uint8_t out_neg = 0;
};

NpnCanon canonicalize_npn4(uint16_t tt, std::unordered_map<uint16_t, NpnCanon> &cache) {
	auto it = cache.find(tt);
	if (it != cache.end()) return it->second;
	NpnCanon best;
	best.canon_tt = 0xFFFF;
	for (uint8_t out_n = 0; out_n < 2; ++out_n) {
		uint16_t base = out_n ? static_cast<uint16_t>(~tt) : tt;
		if (base == 0) {
			best = {0, 0, 0, out_n};
			cache[tt] = best;
			return best;
		}
		for (uint8_t p = 0; p < 24; ++p) {
			for (uint8_t in_n = 0; in_n < 16; ++in_n) {
				uint16_t cand = apply_npn4(tt, p, in_n, out_n);
				if (cand < best.canon_tt) {
					best.canon_tt = cand;
					best.perm_idx = p;
					best.in_neg = in_n;
					best.out_neg = out_n;
				}
			}
		}
	}
	cache[tt] = best;
	return best;
}

struct SubNode {
	NodeKind kind = NodeKind::CONST0;
	// children index in SubGraph: lit encoding (idx << 1) | inv
	// indices 0..3 correspond to canonical inputs v0..v3, index 4+ are internal gates
	uint32_t c0 = 0, c1 = 0, c2 = 0;
};

struct SubGraph {
	std::vector<SubNode> nodes; // internal nodes starting at index 4 (we store only internal nodes at offset -4)
	uint32_t root = LIT0;       // lit encoding where ids 0..3 are inputs, id 4 is CONST0? Use id 0=CONST0, 1..4=vars, 5+=internal!
	int depth = 0;
	int area = 0;
};

// Encoding for SubGraph: id 0 = CONST0, id 1..4 = inputs x0..x3, id >= 5 = nodes[id - 5]
uint16_t eval_subgraph(const SubGraph &sg, const std::array<uint16_t, 4> &in_tt) {
	std::vector<uint16_t> vals(5 + sg.nodes.size(), 0);
	vals[0] = 0x0000;
	for (int i = 0; i < 4; ++i) vals[1 + i] = in_tt[i];
	auto get = [&](uint32_t lit) -> uint16_t {
		uint16_t v = vals[lit_id(lit)];
		return lit_inv(lit) ? static_cast<uint16_t>(~v) : v;
	};
	for (size_t i = 0; i < sg.nodes.size(); ++i) {
		const auto &n = sg.nodes[i];
		if (n.kind == NodeKind::MAJ)
			vals[5 + i] = tt_maj3(get(n.c0), get(n.c1), get(n.c2));
		else if (n.kind == NodeKind::XOR)
			vals[5 + i] = static_cast<uint16_t>(get(n.c0) ^ get(n.c1));
	}
	return get(sg.root);
}

// ---------------------------------------------------------------------------
// Hashed MIG + XAG Graph Manager
// ---------------------------------------------------------------------------

struct MigXagGraph {
	std::vector<MigNode> nodes;
	std::unordered_map<MigKey, uint32_t, MigKeyHash> strash;
	std::vector<uint32_t> pis;
	uint64_t xor_rules_applied = 0;
	uint64_t mig_axioms_applied = 0;
	uint64_t npn_rewrites = 0;

	MigXagGraph() {
		nodes.push_back(MigNode{NodeKind::CONST0, 0, 0, 0}); // id 0 = CONST0
	}

	uint32_t mk_pi() {
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back(MigNode{NodeKind::PI, 0, 0, 0});
		pis.push_back(id);
		return lit_make(id, 0);
	}

	const MigNode &node(uint32_t lit) const { return nodes[lit_id(lit)]; }

	bool is_and(uint32_t lit, uint32_t &a, uint32_t &b) const {
		if (lit_inv(lit)) return false;
		const auto &n = node(lit);
		if (n.kind == NodeKind::MAJ && n.c0 == LIT0) { a = n.c1; b = n.c2; return true; }
		return false;
	}

	bool is_or(uint32_t lit, uint32_t &a, uint32_t &b) const {
		// Note: ~MAJ(0, x, y) = ~x | ~y, and MAJ(1, x, y) = x | y (normalized: ~MAJ(0, ~x, ~y))
		if (lit_inv(lit)) {
			const auto &n = node(lit);
			if (n.kind == NodeKind::MAJ && n.c0 == LIT0) {
				a = lit_not(n.c1);
				b = lit_not(n.c2);
				return true;
			}
			return false;
		}
		const auto &n = node(lit);
		if (n.kind == NodeKind::MAJ && n.c0 == LIT1) { a = n.c1; b = n.c2; return true; }
		return false;
	}

	bool is_xor(uint32_t lit, uint32_t &a, uint32_t &b, uint32_t &inv) const {
		const auto &n = node(lit);
		if (n.kind == NodeKind::XOR) {
			a = n.c0;
			b = n.c1;
			inv = lit_inv(lit);
			return true;
		}
		return false;
	}

	uint32_t mk_maj_raw(uint32_t a, uint32_t b, uint32_t c) {
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back(MigNode{NodeKind::MAJ, a, b, c});
		return lit_make(id, 0);
	}

	uint32_t mk_xor_raw(uint32_t a, uint32_t b) {
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back(MigNode{NodeKind::XOR, a, b, 0});
		return lit_make(id, 0);
	}

	uint32_t mk_and(uint32_t a, uint32_t b) { return mk_maj(LIT0, a, b); }
	uint32_t mk_or(uint32_t a, uint32_t b)  { return mk_maj(LIT1, a, b); }
	uint32_t mk_mux(uint32_t a, uint32_t b, uint32_t s) {
		// MUX(a, b, s) = s ? b : a = (s & b) | (~s & a)
		return mk_or(mk_and(s, b), mk_and(lit_not(s), a));
	}

	uint32_t mk_maj(uint32_t a, uint32_t b, uint32_t c) {
		// Majority & complement absorption rules
		if (a == b || a == c) return a;
		if (b == c) return b;
		if (a == lit_not(b)) return c;
		if (a == lit_not(c)) return b;
		if (b == lit_not(c)) return a;

		// Sort canonically
		if (a > b) std::swap(a, b);
		if (b > c) std::swap(b, c);
		if (a > b) std::swap(a, b);

		// Inverter propagation: MAJ(~a, ~b, ~c) = ~MAJ(a, b, c)
		uint32_t neg_cnt = lit_inv(a) + lit_inv(b) + lit_inv(c);
		uint32_t out_inv = 0;
		if (neg_cnt >= 2) {
			a = lit_not(a);
			b = lit_not(b);
			c = lit_not(c);
			out_inv = 1;
			if (a > b) std::swap(a, b);
			if (b > c) std::swap(b, c);
			if (a > b) std::swap(a, b);
		}

		// Cross-rule: MAJ(x, y, x ^ y) = x | y, MAJ(x, y, ~(x ^ y)) = x & y
		uint32_t lits[3] = {a, b, c};
		for (int i = 0; i < 3; ++i) {
			uint32_t xa = 0, xb = 0, xinv = 0;
			if (is_xor(lits[i], xa, xb, xinv)) {
				uint32_t p = lits[(i + 1) % 3];
				uint32_t q = lits[(i + 2) % 3];
				if (((lit_id(p) == lit_id(xa) && lit_id(q) == lit_id(xb)) ||
				     (lit_id(p) == lit_id(xb) && lit_id(q) == lit_id(xa))) &&
				    lit_id(p) != lit_id(q)) {
					uint32_t xp = lit_make(lit_id(p), 0), yq = lit_make(lit_id(q), 0);
					// Eval exact 2-var truth table (x = xp, y = yq)
					uint8_t tt = 0;
					for (int m = 0; m < 4; ++m) {
						int vx = m & 1, vy = (m >> 1) & 1;
						int vp = vx ^ static_cast<int>(lit_inv(p));
						int vq = vy ^ static_cast<int>(lit_inv(q));
						int vx2 = (vx ^ vy) ^ static_cast<int>(xinv);
						int maj = (vp + vq + vx2 >= 2) ? 1 : 0;
						tt |= static_cast<uint8_t>(maj << m);
					}
					++mig_axioms_applied;
					if (tt == 0x0) return lit_make(0, out_inv);
					if (tt == 0xF) return lit_make(0, out_inv ^ 1);
					if (tt == 0x8) return mk_and(xp, yq) ^ out_inv;
					if (tt == 0x4) return mk_and(xp, lit_not(yq)) ^ out_inv;
					if (tt == 0x2) return mk_and(lit_not(xp), yq) ^ out_inv;
					if (tt == 0x1) return mk_and(lit_not(xp), lit_not(yq)) ^ out_inv;
					if (tt == 0xE) return mk_or(xp, yq) ^ out_inv;
					if (tt == 0xD) return mk_or(xp, lit_not(yq)) ^ out_inv;
					if (tt == 0xB) return mk_or(lit_not(xp), yq) ^ out_inv;
					if (tt == 0x7) return mk_or(lit_not(xp), lit_not(yq)) ^ out_inv;
				}
			}
		}

		// Relevance rule (collapse inner duplicate operand):
		// MAJ(x, y, MAJ(x, u, v)) = MAJ(x, y, MAJ(~y, u, v))
		// MAJ(x, y, MAJ(~x, u, v)) = MAJ(x, y, MAJ(y, u, v))
		for (int i = 0; i < 3; ++i) {
			uint32_t inner = lits[i];
			if (lit_inv(inner) == 0 && node(inner).kind == NodeKind::MAJ) {
				uint32_t p = lits[(i + 1) % 3];
				uint32_t q = lits[(i + 2) % 3];
				const auto &in = node(inner);
				uint32_t ic[3] = {in.c0, in.c1, in.c2};
				for (int j = 0; j < 3; ++j) {
					uint32_t u = ic[(j + 1) % 3];
					uint32_t v = ic[(j + 2) % 3];
					if (ic[j] == p && (u == q || v == q)) {
						++mig_axioms_applied;
						return mk_maj(p, q, u == q ? v : u) ^ out_inv;
					}
					if (ic[j] == lit_not(p) && (u == lit_not(q) || v == lit_not(q))) {
						++mig_axioms_applied;
						return mk_maj(p, q, u == lit_not(q) ? v : u) ^ out_inv;
					}
					if (ic[j] == q && (u == p || v == p)) {
						++mig_axioms_applied;
						return mk_maj(p, q, u == p ? v : u) ^ out_inv;
					}
					if (ic[j] == lit_not(q) && (u == lit_not(p) || v == lit_not(p))) {
						++mig_axioms_applied;
						return mk_maj(p, q, u == lit_not(p) ? v : u) ^ out_inv;
					}
				}
			}
		}

		// Distributivity right-to-left (factoring):
		// MAJ(MAJ(x, y, u), MAJ(x, y, v), z) -> MAJ(x, y, MAJ(u, v, z))
		auto try_factor_pair = [&](uint32_t n1, uint32_t n2, uint32_t z, uint32_t &res) -> bool {
			if (node(n1).kind != NodeKind::MAJ || node(n2).kind != NodeKind::MAJ) return false;
			if (lit_inv(n1) != 0 || lit_inv(n2) != 0) return false;
			uint32_t a1[3] = {node(n1).c0, node(n1).c1, node(n1).c2};
			uint32_t a2[3] = {node(n2).c0, node(n2).c1, node(n2).c2};
			uint32_t shared[2];
			int sc = 0;
			int used2[3] = {0, 0, 0};
			int u1_idx = -1;
			for (int i = 0; i < 3; ++i) {
				bool matched = false;
				for (int j = 0; j < 3; ++j) {
					if (!used2[j] && a1[i] == a2[j]) {
						used2[j] = 1;
						if (sc < 2) shared[sc] = a1[i];
						++sc;
						matched = true;
						break;
					}
				}
				if (!matched) u1_idx = i;
			}
			if (sc == 2 && u1_idx >= 0) {
				int u2_idx = -1;
				for (int j = 0; j < 3; ++j) if (!used2[j]) u2_idx = j;
				if (u2_idx >= 0) {
					res = mk_maj(shared[0], shared[1], mk_maj(a1[u1_idx], a2[u2_idx], z));
					++mig_axioms_applied;
					return true;
				}
			}
			return false;
		};
		uint32_t fac_res = 0;
		if (try_factor_pair(a, b, c, fac_res)) return fac_res ^ out_inv;
		if (try_factor_pair(a, c, b, fac_res)) return fac_res ^ out_inv;
		if (try_factor_pair(b, c, a, fac_res)) return fac_res ^ out_inv;

		MigKey key{static_cast<uint8_t>(NodeKind::MAJ), a, b, c};
		auto it = strash.find(key);
		if (it != strash.end()) return lit_make(it->second, out_inv);
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back(MigNode{NodeKind::MAJ, a, b, c});
		strash[key] = id;
		return lit_make(id, out_inv);
	}

	uint32_t mk_xor(uint32_t a, uint32_t b) {
		if (a == LIT0) return b;
		if (b == LIT0) return a;
		if (a == LIT1) return lit_not(b);
		if (b == LIT1) return lit_not(a);
		if (a == b) { ++xor_rules_applied; return LIT0; }
		if (a == lit_not(b)) { ++xor_rules_applied; return LIT1; }

		// Inverter propagation: ~x ^ y = ~(x ^ y), ~x ^ ~y = x ^ y
		uint32_t out_inv = lit_inv(a) ^ lit_inv(b);
		if (lit_inv(a) || lit_inv(b)) ++xor_rules_applied;
		a = lit_make(lit_id(a), 0);
		b = lit_make(lit_id(b), 0);
		if (a > b) std::swap(a, b);

		// XAG XOR-cancellation rules:
		// 1. x ^ (x ^ y) = y
		uint32_t xa = 0, xb = 0, xi = 0;
		if (is_xor(b, xa, xb, xi)) {
			if (xa == a) { ++xor_rules_applied; return xb ^ out_inv ^ xi; }
			if (xb == a) { ++xor_rules_applied; return xa ^ out_inv ^ xi; }
		}
		if (is_xor(a, xa, xb, xi)) {
			if (xa == b) { ++xor_rules_applied; return xb ^ out_inv ^ xi; }
			if (xb == b) { ++xor_rules_applied; return xa ^ out_inv ^ xi; }
		}

		// 2. x ^ (x & y) = x & ~y, x ^ (~x & y) = x | y
		auto try_xor_and = [&](uint32_t x, uint32_t cand_and, uint32_t &res) -> bool {
			uint32_t p = 0, q = 0;
			if (!is_and(cand_and, p, q)) return false;
			if (p == x) { ++xor_rules_applied; res = mk_and(x, lit_not(q)); return true; }
			if (q == x) { ++xor_rules_applied; res = mk_and(x, lit_not(p)); return true; }
			if (p == lit_not(x)) { ++xor_rules_applied; res = mk_or(x, q); return true; }
			if (q == lit_not(x)) { ++xor_rules_applied; res = mk_or(x, p); return true; }
			return false;
		};
		uint32_t xres = 0;
		if (try_xor_and(a, b, xres) || try_xor_and(b, a, xres)) return xres ^ out_inv;

		// 3. (x & y) ^ (x & z) = x & (y ^ z)
		{
			uint32_t p1 = 0, q1 = 0, p2 = 0, q2 = 0;
			if (is_and(a, p1, q1) && is_and(b, p2, q2)) {
				if (p1 == p2) { ++xor_rules_applied; return mk_and(p1, mk_xor(q1, q2)) ^ out_inv; }
				if (p1 == q2) { ++xor_rules_applied; return mk_and(p1, mk_xor(q1, p2)) ^ out_inv; }
				if (q1 == p2) { ++xor_rules_applied; return mk_and(q1, mk_xor(p1, q2)) ^ out_inv; }
				if (q1 == q2) { ++xor_rules_applied; return mk_and(q1, mk_xor(p1, p2)) ^ out_inv; }
			}
		}

		// 4. (x | y) ^ (x | z) = ~x & (y ^ z)
		{
			uint32_t p1 = 0, q1 = 0, p2 = 0, q2 = 0;
			if (is_or(a, p1, q1) && is_or(b, p2, q2)) {
				if (p1 == p2) { ++xor_rules_applied; return mk_and(lit_not(p1), mk_xor(q1, q2)) ^ out_inv; }
				if (p1 == q2) { ++xor_rules_applied; return mk_and(lit_not(p1), mk_xor(q1, p2)) ^ out_inv; }
				if (q1 == p2) { ++xor_rules_applied; return mk_and(lit_not(q1), mk_xor(p1, q2)) ^ out_inv; }
				if (q1 == q2) { ++xor_rules_applied; return mk_and(lit_not(q1), mk_xor(p1, p2)) ^ out_inv; }
			}
		}

		MigKey key{static_cast<uint8_t>(NodeKind::XOR), a, b, 0};
		auto it = strash.find(key);
		if (it != strash.end()) return lit_make(it->second, out_inv);
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back(MigNode{NodeKind::XOR, a, b, 0});
		strash[key] = id;
		return lit_make(id, out_inv);
	}

	struct Metrics {
		int depth = 0;
		int maj_nodes = 0;
		int xor_nodes = 0;
		int total_nodes = 0;
	};

	Metrics measure_metrics(const std::vector<uint32_t> &roots) const {
		std::vector<int> depth(nodes.size(), -1);
		std::vector<uint8_t> seen(nodes.size(), 0);
		Metrics m;
		std::function<int(uint32_t)> dfs = [&](uint32_t lit) -> int {
			uint32_t id = lit_id(lit);
			if (depth[id] >= 0) return depth[id];
			const auto &n = nodes[id];
			if (n.kind == NodeKind::CONST0 || n.kind == NodeKind::PI) {
				depth[id] = 0;
				return 0;
			}
			int d = 0;
			if (n.kind == NodeKind::MAJ) {
				d = 1 + std::max({dfs(n.c0), dfs(n.c1), dfs(n.c2)});
				if (!seen[id]) { seen[id] = 1; ++m.maj_nodes; ++m.total_nodes; }
			} else if (n.kind == NodeKind::XOR) {
				d = 1 + std::max(dfs(n.c0), dfs(n.c1));
				if (!seen[id]) { seen[id] = 1; ++m.xor_nodes; ++m.total_nodes; }
			}
			depth[id] = d;
			return d;
		};
		for (uint32_t r : roots) m.depth = std::max(m.depth, dfs(r));
		return m;
	}

	void compute_depths(std::vector<int> &depths) const {
		depths.assign(nodes.size(), 0);
		for (size_t i = 1; i < nodes.size(); ++i) {
			const auto &n = nodes[i];
			if (n.kind == NodeKind::MAJ)
				depths[i] = 1 + std::max({depths[lit_id(n.c0)], depths[lit_id(n.c1)], depths[lit_id(n.c2)]});
			else if (n.kind == NodeKind::XOR)
				depths[i] = 1 + std::max(depths[lit_id(n.c0)], depths[lit_id(n.c1)]);
		}
	}

	// Single depth-driven algebraic rewrite on a literal using Ω.A, Ω.C, Ω.D, and XAG balancing
	uint32_t rewrite_node_depth(uint32_t lit, const std::vector<int> &depths) {
		uint32_t id = lit_id(lit);
		uint32_t inv = lit_inv(lit);
		const auto &n = nodes[id];
		if (n.kind == NodeKind::MAJ) {
			uint32_t c[3] = {n.c0, n.c1, n.c2};
			int d[3] = {depths[lit_id(c[0])], depths[lit_id(c[1])], depths[lit_id(c[2])]};
			int cur_d = 1 + std::max({d[0], d[1], d[2]});
			uint32_t best = lit;
			int best_d = cur_d;

			auto eval_depth = [&](uint32_t l) -> int {
				const auto &nn = nodes[lit_id(l)];
				if (nn.kind == NodeKind::CONST0 || nn.kind == NodeKind::PI) return 0;
				if (nn.kind == NodeKind::MAJ) {
					auto dd = [&](uint32_t x) {
						uint32_t xi = lit_id(x);
						return xi < depths.size() ? depths[xi] : 0;
					};
					return 1 + std::max({dd(nn.c0), dd(nn.c1), dd(nn.c2)});
				}
				auto dd = [&](uint32_t x) {
					uint32_t xi = lit_id(x);
					return xi < depths.size() ? depths[xi] : 0;
				};
				return 1 + std::max(dd(nn.c0), dd(nn.c1));
			};

			// Try pushing deepest child's inner MAJ operand up via Associativity Ω.A / Distributivity Ω.D
			for (int i = 0; i < 3; ++i) {
				if (d[i] != cur_d - 1) continue;
				uint32_t inner = c[i];
				if (lit_inv(inner) != 0 || nodes[lit_id(inner)].kind != NodeKind::MAJ) continue;
				uint32_t x = c[(i + 1) % 3];
				uint32_t y = c[(i + 2) % 3];
				const auto &in = nodes[lit_id(inner)];
				uint32_t ic[3] = {in.c0, in.c1, in.c2};

				// Ω.A: MAJ(x, u, MAJ(y, u, z)) -> MAJ(z, u, MAJ(y, u, x))
				for (uint32_t u : {x, y}) {
					uint32_t other = (u == x) ? y : x;
					for (int j = 0; j < 3; ++j) {
						if (ic[j] == u) {
							uint32_t a1 = ic[(j + 1) % 3];
							uint32_t a2 = ic[(j + 2) % 3];
							// Try swapping a1 or a2 with other
							for (int s = 0; s < 2; ++s) {
								uint32_t pull = (s == 0) ? a1 : a2;
								uint32_t stay = (s == 0) ? a2 : a1;
								int nd_inner = 1 + std::max({depths[lit_id(u)], depths[lit_id(stay)], depths[lit_id(other)]});
								int nd_top = 1 + std::max({depths[lit_id(u)], depths[lit_id(pull)], nd_inner});
								if (nd_top < best_d) {
									uint32_t cand = mk_maj(pull, u, mk_maj(stay, u, other)) ^ inv;
									best = cand;
									best_d = nd_top;
									++mig_axioms_applied;
								}
							}
						} else if (ic[j] == lit_not(u)) {
							// Ω.C: MAJ(other, u, MAJ(a1, ~u, a2)) = MAJ(other, u, MAJ(a1, other, a2))
							uint32_t a1 = ic[(j + 1) % 3];
							uint32_t a2 = ic[(j + 2) % 3];
							if (depths[lit_id(other)] < depths[lit_id(u)]) {
								int nd_inner = 1 + std::max({depths[lit_id(a1)], depths[lit_id(other)], depths[lit_id(a2)]});
								int nd_top = 1 + std::max({depths[lit_id(other)], depths[lit_id(u)], nd_inner});
								if (nd_top < best_d) {
									best = mk_maj(other, u, mk_maj(a1, other, a2)) ^ inv;
									best_d = nd_top;
									++mig_axioms_applied;
								}
							}
						}
					}
				}

				// Ω.D left-to-right: MAJ(x, y, MAJ(u, v, w)) -> MAJ(MAJ(x, y, u), MAJ(x, y, v), w)
				int max_xy = std::max(depths[lit_id(x)], depths[lit_id(y)]);
				if (max_xy < cur_d - 2) {
					for (int j = 0; j < 3; ++j) {
						uint32_t w = ic[j];
						uint32_t u = ic[(j + 1) % 3];
						uint32_t v = ic[(j + 2) % 3];
						int du = depths[lit_id(u)], dv = depths[lit_id(v)], dw = depths[lit_id(w)];
						if (dw >= std::max(du, dv) && std::max(du, dv) <= cur_d - 3) {
							int nd_top = 1 + std::max({dw, 1 + std::max(max_xy, du), 1 + std::max(max_xy, dv)});
							if (nd_top < best_d) {
								uint32_t cand = mk_maj(mk_maj(x, y, u), mk_maj(x, y, v), w) ^ inv;
								best = cand;
								best_d = nd_top;
								++mig_axioms_applied;
							}
						}
					}
				}
			}
			(void)eval_depth;
			return best;
		} else if (n.kind == NodeKind::XOR) {
			// Associative XOR tree balancing: x ^ (y ^ z) -> (x ^ y) ^ z when depth(z) > max(depth(x), depth(y))
			uint32_t a = n.c0, b = n.c1;
			int da = depths[lit_id(a)], db = depths[lit_id(b)];
			int cur_d = 1 + std::max(da, db);
			auto try_bal = [&](uint32_t x, uint32_t yz) -> uint32_t {
				uint32_t y = 0, z = 0, yi = 0;
				if (!is_xor(yz, y, z, yi)) return lit;
				int dx = depths[lit_id(x)], dy = depths[lit_id(y)], dz = depths[lit_id(z)];
				int d1 = 1 + std::max(dz, 1 + std::max(dx, dy));
				int d2 = 1 + std::max(dy, 1 + std::max(dx, dz));
				if (d1 < cur_d && d1 <= d2) {
					++xor_rules_applied;
					return mk_xor(mk_xor(x, y), z) ^ yi ^ inv;
				}
				if (d2 < cur_d) {
					++xor_rules_applied;
					return mk_xor(mk_xor(x, z), y) ^ yi ^ inv;
				}
				return lit;
			};
			if (db > da + 1) return try_bal(a, b);
			if (da > db + 1) return try_bal(b, a);
		}
		return lit;
	}

	// Rebuild a fresh compacted graph copying reachable nodes from roots, applying depth rewrites
	MigXagGraph rewrite_pass(const std::vector<uint32_t> &roots, std::vector<uint32_t> &new_roots, bool depth_mode) const {
		std::vector<int> depths;
		compute_depths(depths);
		MigXagGraph out;
		out.xor_rules_applied = xor_rules_applied;
		out.mig_axioms_applied = mig_axioms_applied;
		out.npn_rewrites = npn_rewrites;
		std::vector<uint32_t> map_lit(nodes.size(), UINT32_MAX);
		map_lit[0] = LIT0;
		for (uint32_t pid : pis) {
			map_lit[pid] = out.mk_pi();
		}
		std::function<uint32_t(uint32_t)> copy = [&](uint32_t lit) -> uint32_t {
			uint32_t id = lit_id(lit);
			uint32_t inv = lit_inv(lit);
			if (map_lit[id] != UINT32_MAX) return map_lit[id] ^ inv;
			const auto &n = nodes[id];
			uint32_t res = LIT0;
			if (n.kind == NodeKind::PI) {
				res = out.mk_pi();
			} else if (n.kind == NodeKind::MAJ) {
				uint32_t c0 = copy(n.c0), c1 = copy(n.c1), c2 = copy(n.c2);
				res = out.mk_maj(c0, c1, c2);
				if (depth_mode) {
					std::vector<int> odepths;
					out.compute_depths(odepths);
					res = out.rewrite_node_depth(res, odepths);
				}
			} else if (n.kind == NodeKind::XOR) {
				uint32_t c0 = copy(n.c0), c1 = copy(n.c1);
				res = out.mk_xor(c0, c1);
				if (depth_mode) {
					std::vector<int> odepths;
					out.compute_depths(odepths);
					res = out.rewrite_node_depth(res, odepths);
				}
			}
			map_lit[id] = res;
			return res ^ inv;
		};
		new_roots.clear();
		for (uint32_t r : roots) new_roots.push_back(copy(r));
		return out;
	}

	// K=4 NPN-canonical truth-table cut resynthesis
	MigXagGraph npn4_resynth(const std::vector<uint32_t> &roots, std::vector<uint32_t> &new_roots, bool depth_mode) const {
		std::unordered_map<uint16_t, NpnCanon> npn_cache;
		std::unordered_map<uint16_t, SubGraph> best_db;

		auto seed_db = [&](const SubGraph &sg) {
			uint16_t tt = eval_subgraph(sg, {kVarTT[0], kVarTT[1], kVarTT[2], kVarTT[3]});
			NpnCanon c = canonicalize_npn4(tt, npn_cache);
			auto it = best_db.find(c.canon_tt);
			if (it == best_db.end() ||
			    (depth_mode ? (sg.depth < it->second.depth || (sg.depth == it->second.depth && sg.area < it->second.area))
			                : (sg.area < it->second.area || (sg.area == it->second.area && sg.depth < it->second.depth)))) {
				// Store canonicalized input remapping directly by building canonicalized copy
				// Wait: we store sg evaluated on inverse-canonicalized inputs!
				const auto &p = kPerms4[c.perm_idx];
				// We want sub(new_in) == apply_npn4(orig, p, in_neg, out_neg)
				// Wait: apply_npn4 maps new m -> src bit p[i] = (m>>i)^in_neg[i]
				// So orig var p[i] receives (x_i ^ in_neg[i])!
				uint32_t remap[5] = {LIT0, 0, 0, 0, 0};
				for (int i = 0; i < 4; ++i) {
					remap[1 + p[i]] = lit_make(1 + i, (c.in_neg >> i) & 1);
				}
				auto rl = [&](uint32_t l) {
					uint32_t id = lit_id(l), inv = lit_inv(l);
					if (id < 5) return remap[id] ^ inv;
					return l;
				};
				SubGraph csg;
				csg.depth = sg.depth;
				csg.area = sg.area;
				for (const auto &sn : sg.nodes) {
					csg.nodes.push_back({sn.kind, rl(sn.c0), rl(sn.c1), rl(sn.c2)});
				}
				csg.root = rl(sg.root) ^ c.out_neg;
				if (eval_subgraph(csg, {kVarTT[0], kVarTT[1], kVarTT[2], kVarTT[3]}) == c.canon_tt) {
					best_db[c.canon_tt] = std::move(csg);
				}
			}
		};

		// Seed exact optimal canonical templates for common 0..3-var functions
		{
			// 0-gate: const 0, var0
			seed_db({{}, LIT0, 0, 0});
			seed_db({{}, lit_make(1), 0, 0});
			// 1-gate: a & b, a ^ b, MAJ(a, b, c)
			seed_db({{{NodeKind::MAJ, LIT0, lit_make(1), lit_make(2)}}, lit_make(5), 1, 1});
			seed_db({{{NodeKind::XOR, lit_make(1), lit_make(2), 0}}, lit_make(5), 1, 1});
			seed_db({{{NodeKind::MAJ, lit_make(1), lit_make(2), lit_make(3)}}, lit_make(5), 1, 1});
			// 2-gate: a ^ b ^ c, a & (b ^ c), a & b & c
			seed_db({{{NodeKind::XOR, lit_make(1), lit_make(2), 0}, {NodeKind::XOR, lit_make(5), lit_make(3), 0}}, lit_make(6), 2, 2});
			seed_db({{{NodeKind::XOR, lit_make(2), lit_make(3), 0}, {NodeKind::MAJ, LIT0, lit_make(1), lit_make(5)}}, lit_make(6), 2, 2});
			seed_db({{{NodeKind::MAJ, LIT0, lit_make(1), lit_make(2)}, {NodeKind::MAJ, LIT0, lit_make(5), lit_make(3)}}, lit_make(6), 2, 2});
			// 2-gate balanced 4-var: (a & b) & (c & d)? Wait: 3 gates depth 2!
			seed_db({{{NodeKind::XOR, lit_make(1), lit_make(2), 0}, {NodeKind::XOR, lit_make(3), lit_make(4), 0}, {NodeKind::XOR, lit_make(5), lit_make(6), 0}}, lit_make(7), 2, 3});
			seed_db({{{NodeKind::MAJ, LIT0, lit_make(1), lit_make(2)}, {NodeKind::MAJ, LIT0, lit_make(3), lit_make(4)}, {NodeKind::MAJ, LIT0, lit_make(5), lit_make(6)}}, lit_make(7), 2, 3});
			// 3-gate MUX(a, b, s) = (s & b) | (~s & a)
			seed_db({{{NodeKind::MAJ, LIT0, lit_make(3), lit_make(2)}, {NodeKind::MAJ, LIT0, lit_not(lit_make(3)), lit_make(1)}, {NodeKind::MAJ, LIT1, lit_make(5), lit_make(6)}}, lit_make(7), 2, 3});
		}

		// Enumerate K<=4 priority cuts on reachable nodes
		struct Cut {
			std::vector<uint32_t> leaves; // sorted node IDs, size <= 4
		};
		std::vector<std::vector<Cut>> cuts(nodes.size());
		std::vector<int> depths;
		compute_depths(depths);
		const size_t MAX_CUTS = 8;

		auto merge_cuts = [](const Cut &a, const Cut &b, Cut &out) -> bool {
			out.leaves.clear();
			size_t i = 0, j = 0;
			while (i < a.leaves.size() || j < b.leaves.size()) {
				uint32_t v = 0;
				if (j >= b.leaves.size() || (i < a.leaves.size() && a.leaves[i] < b.leaves[j])) v = a.leaves[i++];
				else if (i >= a.leaves.size() || b.leaves[j] < a.leaves[i]) v = b.leaves[j++];
				else { v = a.leaves[i++]; ++j; }
				out.leaves.push_back(v);
				if (out.leaves.size() > 4) return false;
			}
			return true;
		};

		for (size_t id = 1; id < nodes.size(); ++id) {
			const auto &n = nodes[id];
			cuts[id].push_back({{static_cast<uint32_t>(id)}});
			if (n.kind == NodeKind::PI) continue;
			std::vector<Cut> cand;
			auto add_cut = [&](const Cut &c) {
				for (const auto &ex : cand) if (ex.leaves == c.leaves) return;
				cand.push_back(c);
			};
			if (n.kind == NodeKind::XOR) {
				uint32_t i0 = lit_id(n.c0), i1 = lit_id(n.c1);
				for (const auto &ca : cuts[i0]) {
					for (const auto &cb : cuts[i1]) {
						Cut m;
						if (merge_cuts(ca, cb, m)) add_cut(m);
						if (cand.size() >= MAX_CUTS * 2) break;
					}
					if (cand.size() >= MAX_CUTS * 2) break;
				}
			} else if (n.kind == NodeKind::MAJ) {
				uint32_t i0 = lit_id(n.c0), i1 = lit_id(n.c1), i2 = lit_id(n.c2);
				for (const auto &ca : cuts[i0]) {
					for (const auto &cb : cuts[i1]) {
						Cut m01;
						if (!merge_cuts(ca, cb, m01)) continue;
						for (const auto &cc : cuts[i2]) {
							Cut m;
							if (merge_cuts(m01, cc, m)) add_cut(m);
							if (cand.size() >= MAX_CUTS * 2) break;
						}
						if (cand.size() >= MAX_CUTS * 2) break;
					}
					if (cand.size() >= MAX_CUTS * 2) break;
				}
			}
			// Prioritize smaller cuts first
			std::sort(cand.begin(), cand.end(), [](const Cut &x, const Cut &y) {
				return x.leaves.size() < y.leaves.size();
			});
			for (size_t k = 0; k < std::min(cand.size(), MAX_CUTS); ++k) cuts[id].push_back(cand[k]);
		}

		// Evaluate exact truth table for node relative to cut leaves
		auto eval_cut_tt = [&](uint32_t root_id, const Cut &cut) -> uint16_t {
			std::unordered_map<uint32_t, uint16_t> memo;
			memo[0] = 0x0000;
			for (size_t i = 0; i < cut.leaves.size(); ++i) memo[cut.leaves[i]] = kVarTT[i];
			std::function<uint16_t(uint32_t)> ev = [&](uint32_t lit) -> uint16_t {
				uint32_t id = lit_id(lit);
				auto it = memo.find(id);
				uint16_t v = 0;
				if (it != memo.end()) {
					v = it->second;
				} else {
					const auto &n = nodes[id];
					if (n.kind == NodeKind::MAJ)
						v = tt_maj3(ev(n.c0), ev(n.c1), ev(n.c2));
					else if (n.kind == NodeKind::XOR)
						v = static_cast<uint16_t>(ev(n.c0) ^ ev(n.c1));
					memo[id] = v;
				}
				return lit_inv(lit) ? static_cast<uint16_t>(~v) : v;
			};
			return ev(lit_make(root_id, 0));
		};

		// Compute cut depth & area in original graph
		auto cut_cost = [&](uint32_t root_id, const Cut &cut, int &area_out, int &depth_out) {
			std::set<uint32_t> leaf_set(cut.leaves.begin(), cut.leaves.end());
			std::unordered_map<uint32_t, int> d_memo;
			std::set<uint32_t> seen;
			std::function<int(uint32_t)> dfs = [&](uint32_t id) -> int {
				if (id == 0 || leaf_set.count(id)) return 0;
				auto it = d_memo.find(id);
				if (it != d_memo.end()) return it->second;
				seen.insert(id);
				const auto &n = nodes[id];
				int d = 0;
				if (n.kind == NodeKind::MAJ)
					d = 1 + std::max({dfs(lit_id(n.c0)), dfs(lit_id(n.c1)), dfs(lit_id(n.c2))});
				else if (n.kind == NodeKind::XOR)
					d = 1 + std::max(dfs(lit_id(n.c0)), dfs(lit_id(n.c1)));
				d_memo[id] = d;
				return d;
			};
			depth_out = dfs(root_id);
			area_out = static_cast<int>(seen.size());
		};

		// First harvest any strictly smaller cuts from the design into best_db? Better: rebuild in topological order
		MigXagGraph out;
		out.xor_rules_applied = xor_rules_applied;
		out.mig_axioms_applied = mig_axioms_applied;
		out.npn_rewrites = npn_rewrites;
		std::vector<uint32_t> map_lit(nodes.size(), UINT32_MAX);
		map_lit[0] = LIT0;
		for (uint32_t pid : pis) {
			map_lit[pid] = out.mk_pi();
		}
		std::vector<int> out_depths;

		auto lit_depth_out = [&](uint32_t l) -> int {
			uint32_t id = lit_id(l);
			return (id < out_depths.size()) ? out_depths[id] : 0;
		};

		std::function<uint32_t(uint32_t)> rebuild = [&](uint32_t lit) -> uint32_t {
			uint32_t id = lit_id(lit);
			uint32_t inv = lit_inv(lit);
			if (map_lit[id] != UINT32_MAX) return map_lit[id] ^ inv;
			const auto &n = nodes[id];
			uint32_t res = LIT0;
			if (n.kind == NodeKind::PI) {
				res = out.mk_pi();
			} else {
				// Build default mapped node first
				if (n.kind == NodeKind::MAJ) {
					uint32_t a = rebuild(n.c0), b = rebuild(n.c1), c = rebuild(n.c2);
					res = out.mk_maj(a, b, c);
				} else if (n.kind == NodeKind::XOR) {
					uint32_t a = rebuild(n.c0), b = rebuild(n.c1);
					res = out.mk_xor(a, b);
				}
				out.compute_depths(out_depths);
				int cur_depth = lit_depth_out(res);

				// Check K<=4 NPN cuts for a strictly better implementation
				for (const auto &cut : cuts[id]) {
					if (cut.leaves.size() == 1 && cut.leaves[0] == id) continue;
					if (cut.leaves.empty()) continue;
					int orig_area = 0, orig_depth = 0;
					cut_cost(id, cut, orig_area, orig_depth);
					uint16_t tt = eval_cut_tt(id, cut);
					NpnCanon c = canonicalize_npn4(tt, npn_cache);
					auto it = best_db.find(c.canon_tt);
					if (it == best_db.end()) continue;
					const SubGraph &sg = it->second;

					bool better_local = depth_mode
					    ? (sg.depth < orig_depth || (sg.depth == orig_depth && sg.area < orig_area))
					    : (sg.area < orig_area || (sg.area == orig_area && sg.depth < orig_depth));
					if (!better_local) continue;

					// Map cut leaves into out graph
					std::array<uint32_t, 4> leaf_lits = {LIT0, LIT0, LIT0, LIT0};
					for (size_t i = 0; i < cut.leaves.size(); ++i) {
						leaf_lits[i] = map_lit[cut.leaves[i]];
					}
					// Instantiate canonical subgraph using inverse NPN transform:
					// apply_npn4(tt, p, in_neg, out_neg) == canon_tt == sg(x0..x3)
					// Inverse: x_i = orig_{p[i]} ^ in_neg[i], and orig = sg(x) ^ out_neg
					const auto &p = kPerms4[c.perm_idx];
					std::vector<uint32_t> sv(5 + sg.nodes.size(), LIT0);
					for (int i = 0; i < 4; ++i) {
						sv[1 + i] = leaf_lits[p[i]] ^ ((c.in_neg >> i) & 1u);
					}
					// Double-check exact 16-bit truth table equivalence before instantiating
					std::array<uint16_t, 4> check_in{};
					for (int i = 0; i < 4; ++i) {
						check_in[i] = ((c.in_neg >> i) & 1) ? static_cast<uint16_t>(~kVarTT[p[i]]) : kVarTT[p[i]];
					}
					uint16_t check_tt = eval_subgraph(sg, check_in) ^ (c.out_neg ? 0xFFFF : 0x0000);
					if (check_tt != tt) continue;

					auto get_sv = [&](uint32_t l) { return sv[lit_id(l)] ^ lit_inv(l); };
					for (size_t si = 0; si < sg.nodes.size(); ++si) {
						const auto &sn = sg.nodes[si];
						if (sn.kind == NodeKind::MAJ)
							sv[5 + si] = out.mk_maj(get_sv(sn.c0), get_sv(sn.c1), get_sv(sn.c2));
						else if (sn.kind == NodeKind::XOR)
							sv[5 + si] = out.mk_xor(get_sv(sn.c0), get_sv(sn.c1));
					}
					uint32_t cand = get_sv(sg.root) ^ c.out_neg;
					out.compute_depths(out_depths);
					int cand_depth = lit_depth_out(cand);
					if (!depth_mode || cand_depth <= cur_depth) {
						res = cand;
						cur_depth = cand_depth;
						++out.npn_rewrites;
					}
				}
			}
			map_lit[id] = res;
			return res ^ inv;
		};

		new_roots.clear();
		for (uint32_t r : roots) new_roots.push_back(rebuild(r));
		return out;
	}
};

bool is_mig_supported_cell(const RTLIL::Cell *c) {
	return c->type == ID($_NOT_) || c->type == ID($_AND_) || c->type == ID($_OR_) ||
	       c->type == ID($_NAND_) || c->type == ID($_NOR_) || c->type == ID($_XOR_) ||
	       c->type == ID($_XNOR_) || c->type == ID($_MUX_) ||
	       c->type == ID($not) || c->type == ID($and) || c->type == ID($or) ||
	       c->type == ID($xor) || c->type == ID($xnor) || c->type == ID($mux);
}

struct PhoenixMigXagPass : public Pass {
	PhoenixMigXagPass() : Pass("phoenix_mig_xag", "Majority-Inverter Graph (MIG) + XAG optimizer with K=4 NPN cut resynthesis") {}

	void help() override {
		log("\n");
		log("    phoenix_mig_xag [-mode depth|area] [-report_json <path>]\n");
		log("\n");
		log("Convert combinational logic ($_AND_, $_OR_, $_XOR_, $_XNOR_, $_MUX_, $_NOT_,\n");
		log("$and, $or, $xor, $xnor, $mux, $not) to a structurally hashed Majority-Inverter\n");
		log("Graph (3-input MAJ) + explicit XOR2 (XAG) subject graph, apply MIG algebraic\n");
		log("axioms, XAG XOR cancellation/factoring, and K=4 NPN-canonical cut resynthesis,\n");
		log("and emit functionally equivalent gate-level RTLIL.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_MIG_XAG pass (MIG + XAG + K=4 NPN resynthesis).\n");

		std::string mode = "depth";
		std::string report_json;
		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-mode" && argidx + 1 < args.size()) {
				mode = args[++argidx];
				continue;
			}
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
				continue;
			}
			break;
		}
		extra_args(args, argidx, design);

		if (mode != "depth" && mode != "area")
			log_cmd_error("Unknown -mode '%s' (expected 'depth' or 'area').\n", mode.c_str());
		bool depth_mode = (mode == "depth");

		int depth_before = 0, depth_after = 0;
		int mig_before = 0, mig_after = 0;
		int xor_before = 0, xor_after = 0;
		uint64_t npn_total = 0;
		uint64_t axiom_total = 0;
		uint64_t xor_rule_total = 0;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;

			SigMap sigmap(mod);
			std::vector<RTLIL::Cell*> target_cells;
			dict<RTLIL::SigBit, RTLIL::Cell*> cell_by_y;
			pool<RTLIL::SigBit> target_y_bits;

			for (auto *c : mod->selected_cells()) {
				if (is_mig_supported_cell(c)) {
					target_cells.push_back(c);
					RTLIL::SigSpec ys = sigmap(c->getPort(ID::Y));
					for (auto b : ys) {
						if (b.wire) {
							cell_by_y[b] = c;
							target_y_bits.insert(b);
						}
					}
				}
			}
			if (target_cells.empty()) continue;

			// Determine roots: target output bits that feed a module output port OR any non-target cell
			pool<RTLIL::SigBit> root_set;
			for (auto *w : mod->wires()) {
				if (w->port_output) {
					for (auto b : sigmap(RTLIL::SigSpec(w))) {
						if (target_y_bits.count(b)) root_set.insert(b);
					}
				}
			}
			for (auto *c : mod->cells()) {
				if (target_cells.end() != std::find(target_cells.begin(), target_cells.end(), c)) continue;
				for (const auto &conn : c->connections()) {
					if (c->input(conn.first)) {
						for (auto b : sigmap(conn.second)) {
							if (target_y_bits.count(b)) root_set.insert(b);
						}
					}
				}
			}
			if (root_set.empty()) continue;
			std::vector<RTLIL::SigBit> root_bits(root_set.begin(), root_set.end());

			// Helper: read bit i of port with optional sign/zero extension for word-level cells
			auto get_op_bit = [&](RTLIL::Cell *c, RTLIL::IdString port, int idx) -> RTLIL::SigBit {
				RTLIL::SigSpec s = sigmap(c->getPort(port));
				if (idx < GetSize(s)) return s[idx];
				bool is_signed = false;
				if (port == ID::A && c->hasParam(ID::A_SIGNED)) is_signed = c->getParam(ID::A_SIGNED).as_bool();
				if (port == ID::B && c->hasParam(ID::B_SIGNED)) is_signed = c->getParam(ID::B_SIGNED).as_bool();
				if (is_signed && GetSize(s) > 0) return s[GetSize(s) - 1];
				return RTLIL::S0;
			};

			// Build (1) raw unoptimized subject graph to measure true before metrics, and
			//       (2) optimized structurally-hashed MIG+XAG graph.
			auto build_graph = [&](bool raw_mode, std::vector<RTLIL::SigBit> &pi_sigs_out, std::vector<uint32_t> &roots_out) -> MigXagGraph {
				MigXagGraph g;
				dict<RTLIL::SigBit, uint32_t> memo;
				pool<RTLIL::SigBit> visiting;

				auto make_maj = [&](uint32_t a, uint32_t b, uint32_t c) {
					return raw_mode ? g.mk_maj_raw(a, b, c) : g.mk_maj(a, b, c);
				};
				auto make_xor = [&](uint32_t a, uint32_t b) {
					return raw_mode ? g.mk_xor_raw(a, b) : g.mk_xor(a, b);
				};
				auto make_and = [&](uint32_t a, uint32_t b) { return make_maj(LIT0, a, b); };
				auto make_or  = [&](uint32_t a, uint32_t b) { return make_maj(LIT1, a, b); };

				std::function<uint32_t(RTLIL::SigBit)> lower = [&](RTLIL::SigBit b) -> uint32_t {
					b = sigmap(b);
					if (b == RTLIL::S0) return LIT0;
					if (b == RTLIL::S1) return LIT1;
					if (!b.wire) return LIT0;
					auto mit = memo.find(b);
					if (mit != memo.end()) return mit->second;
					if (visiting.count(b) || !cell_by_y.count(b)) {
						uint32_t pi = g.mk_pi();
						pi_sigs_out.push_back(b);
						memo[b] = pi;
						return pi;
					}
					visiting.insert(b);
					RTLIL::Cell *c = cell_by_y.at(b);
					RTLIL::SigSpec ys = sigmap(c->getPort(ID::Y));
					int bit_idx = 0;
					for (int i = 0; i < GetSize(ys); ++i) {
						if (ys[i] == b) { bit_idx = i; break; }
					}
					uint32_t res = LIT0;
					if (c->type == ID($_NOT_) || c->type == ID($not)) {
						res = lit_not(lower(get_op_bit(c, ID::A, bit_idx)));
					} else if (c->type == ID($_AND_) || c->type == ID($and)) {
						res = make_and(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx)));
					} else if (c->type == ID($_NAND_)) {
						res = lit_not(make_and(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx))));
					} else if (c->type == ID($_OR_) || c->type == ID($or)) {
						res = make_or(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx)));
					} else if (c->type == ID($_NOR_)) {
						res = lit_not(make_or(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx))));
					} else if (c->type == ID($_XOR_) || c->type == ID($xor)) {
						res = make_xor(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx)));
					} else if (c->type == ID($_XNOR_) || c->type == ID($xnor)) {
						res = lit_not(make_xor(lower(get_op_bit(c, ID::A, bit_idx)), lower(get_op_bit(c, ID::B, bit_idx))));
					} else if (c->type == ID($_MUX_) || c->type == ID($mux)) {
						uint32_t a = lower(get_op_bit(c, ID::A, bit_idx));
						uint32_t bv = lower(get_op_bit(c, ID::B, bit_idx));
						uint32_t s = lower(get_op_bit(c, ID::S, 0));
						res = make_or(make_and(s, bv), make_and(lit_not(s), a));
					}
					visiting.erase(b);
					memo[b] = res;
					return res;
				};

				roots_out.clear();
				for (auto rb : root_bits) roots_out.push_back(lower(rb));
				return g;
			};

			std::vector<RTLIL::SigBit> raw_pis, opt_pis;
			std::vector<uint32_t> raw_roots, cur_roots;
			MigXagGraph g_raw = build_graph(true, raw_pis, raw_roots);
			auto mb = g_raw.measure_metrics(raw_roots);
			depth_before = std::max(depth_before, mb.depth);
			mig_before += mb.maj_nodes;
			xor_before += mb.xor_nodes;

			MigXagGraph g_opt = build_graph(false, opt_pis, cur_roots);
			// Iterative algebraic MIG+XAG rewriting
			for (int round = 0; round < 3; ++round) {
				std::vector<uint32_t> next_roots;
				g_opt = g_opt.rewrite_pass(cur_roots, next_roots, depth_mode);
				cur_roots.swap(next_roots);
			}
			// K=4 NPN cut resynthesis
			{
				std::vector<uint32_t> next_roots;
				g_opt = g_opt.npn4_resynth(cur_roots, next_roots, depth_mode);
				cur_roots.swap(next_roots);
			}
			// Final canonical cleanup pass
			{
				std::vector<uint32_t> next_roots;
				g_opt = g_opt.rewrite_pass(cur_roots, next_roots, depth_mode);
				cur_roots.swap(next_roots);
			}

			auto ma = g_opt.measure_metrics(cur_roots);
			depth_after = std::max(depth_after, ma.depth);
			mig_after += ma.maj_nodes;
			xor_after += ma.xor_nodes;
			npn_total += g_opt.npn_rewrites;
			axiom_total += g_opt.mig_axioms_applied;
			xor_rule_total += g_opt.xor_rules_applied;

			// Emit optimized MIG+XAG back to clean Yosys gates
			// First remove old target cells (after capturing opt_pis)
			for (auto *c : target_cells) mod->remove(c);

			std::vector<RTLIL::SigBit> node_pos_sig(g_opt.nodes.size(), RTLIL::S0);
			std::vector<RTLIL::SigBit> node_neg_sig(g_opt.nodes.size(), RTLIL::S0);
			std::vector<uint8_t> has_pos(g_opt.nodes.size(), 0), has_neg(g_opt.nodes.size(), 0);
			has_pos[0] = 1; node_pos_sig[0] = RTLIL::S0;
			has_neg[0] = 1; node_neg_sig[0] = RTLIL::S1;

			for (size_t i = 0; i < g_opt.pis.size() && i < opt_pis.size(); ++i) {
				uint32_t pid = g_opt.pis[i];
				node_pos_sig[pid] = opt_pis[i];
				has_pos[pid] = 1;
			}

			std::function<RTLIL::SigBit(uint32_t)> emit_lit = [&](uint32_t lit) -> RTLIL::SigBit {
				uint32_t id = lit_id(lit);
				uint32_t inv = lit_inv(lit);
				if (inv) {
					if (has_neg[id]) return node_neg_sig[id];
					RTLIL::SigBit pos = emit_lit(lit_make(id, 0));
					if (pos == RTLIL::S0) return RTLIL::S1;
					if (pos == RTLIL::S1) return RTLIL::S0;
					RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
					mod->addNotGate(NEW_ID, pos, nw);
					node_neg_sig[id] = RTLIL::SigBit(nw);
					has_neg[id] = 1;
					return node_neg_sig[id];
				}
				if (has_pos[id]) return node_pos_sig[id];
				const auto &n = g_opt.nodes[id];
				RTLIL::Wire *yw = mod->addWire(NEW_ID, 1);
				if (n.kind == NodeKind::XOR) {
					RTLIL::SigBit a = emit_lit(n.c0);
					RTLIL::SigBit b = emit_lit(n.c1);
					mod->addXorGate(NEW_ID, a, b, yw);
				} else if (n.kind == NodeKind::MAJ) {
					if (n.c0 == LIT0) {
						mod->addAndGate(NEW_ID, emit_lit(n.c1), emit_lit(n.c2), yw);
					} else if (n.c0 == LIT1) {
						mod->addOrGate(NEW_ID, emit_lit(n.c1), emit_lit(n.c2), yw);
					} else {
						// MAJ(a, b, c) = c ? (a | b) : (a & b)
						RTLIL::SigBit a = emit_lit(n.c0);
						RTLIL::SigBit b = emit_lit(n.c1);
						RTLIL::SigBit c = emit_lit(n.c2);
						RTLIL::Wire *ab_and = mod->addWire(NEW_ID, 1);
						RTLIL::Wire *ab_or = mod->addWire(NEW_ID, 1);
						mod->addAndGate(NEW_ID, a, b, ab_and);
						mod->addOrGate(NEW_ID, a, b, ab_or);
						mod->addMuxGate(NEW_ID, ab_and, ab_or, c, yw);
					}
				}
				node_pos_sig[id] = RTLIL::SigBit(yw);
				has_pos[id] = 1;
				return node_pos_sig[id];
			};

			for (size_t i = 0; i < root_bits.size(); ++i) {
				RTLIL::SigBit drv = emit_lit(cur_roots[i]);
				mod->connect(root_bits[i], drv);
			}

			auto &mon = get_or_install_monitor(design);
			mon.bump_module(mod);
		}

		log("phoenix_mig_xag [%s]: depth %d->%d, mig_nodes %d->%d, xor %d->%d, axioms=%llu, xor_rules=%llu, npn=%llu\n",
		    mode.c_str(), depth_before, depth_after, mig_before, mig_after, xor_before, xor_after,
		    (unsigned long long)axiom_total, (unsigned long long)xor_rule_total, (unsigned long long)npn_total);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.mig_xag.v1\",\n"
			    << "  \"mode\": \"" << json_escape(mode) << "\",\n"
			    << "  \"depth_before\": " << depth_before << ",\n"
			    << "  \"depth_after\": " << depth_after << ",\n"
			    << "  \"mig_nodes_before\": " << mig_before << ",\n"
			    << "  \"mig_nodes_after\": " << mig_after << ",\n"
			    << "  \"xor_count_before\": " << xor_before << ",\n"
			    << "  \"xor_count_after\": " << xor_after << ",\n"
			    << "  \"mig_axioms_applied\": " << axiom_total << ",\n"
			    << "  \"xor_rules_applied\": " << xor_rule_total << ",\n"
			    << "  \"npn_cuts_resynthesized\": " << npn_total << ",\n"
			    << "  \"equiv_ready\": true\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_mig_xag: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixMigXagPass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
