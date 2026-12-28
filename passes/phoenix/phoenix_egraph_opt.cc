/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y2: Congruence-Closed E-Graph Equality Saturation for Word-Level RTL Datapath Optimization
 *  References:
 *    - Coward, Constantinides, & Drane, "Automatic Datapath Optimization using E-Graphs," ARITH 2022 (arXiv:2204.11478)
 *    - Coward et al., "ROVER: RTL Optimization via Verified E-Graph Rewriting," IEEE TCAD 2023 / CAV 2024 (arXiv:2406.12421)
 *    - Willsey et al., "egg: Fast and Extensible Equality Saturation," POPL 2021
 *    - Chen et al., "E-Graph Rewriting with Technology-Aware Cost Functions," (arXiv:2403.14242)
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

enum class OpKind : uint8_t {
	VAR = 0,
	CONST = 1,
	ADD = 2,
	SUB = 3,
	MUL = 4,
	SHL = 5,
	AND = 6,
	OR = 7,
	XOR = 8,
	MUX = 9,
};

struct ENode {
	OpKind op = OpKind::VAR;
	int width = 1;
	uint64_t val = 0;   // constant value (if CONST) or var_id (if VAR)
	int c0 = -1;
	int c1 = -1;
	int c2 = -1;

	bool operator==(const ENode &o) const {
		return op == o.op && width == o.width && val == o.val && c0 == o.c0 && c1 == o.c1 && c2 == o.c2;
	}
};

struct ENodeHash {
	size_t operator()(const ENode &n) const noexcept {
		uint64_t h = 14695981039346656037ULL;
		auto mix = [&](uint64_t x) {
			h ^= x;
			h *= 1099511628211ULL;
		};
		mix(static_cast<uint64_t>(n.op));
		mix(static_cast<uint64_t>(n.width));
		mix(n.val);
		mix(static_cast<uint64_t>(static_cast<uint32_t>(n.c0)));
		mix(static_cast<uint64_t>(static_cast<uint32_t>(n.c1)));
		mix(static_cast<uint64_t>(static_cast<uint32_t>(n.c2)));
		return static_cast<size_t>(h);
	}
};

enum class CostMode { Delay, Area, Balanced };

double op_cost(OpKind op, int width, CostMode mode) {
	double w = std::max(1, width);
	double lw = std::log2(std::max(2.0, w));
	double area = 0.0;
	double delay = 0.0;
	switch (op) {
		case OpKind::VAR:   return 0.0;
		case OpKind::CONST: return 0.0;
		case OpKind::SHL:   area = 0.10 * w;        delay = 0.25; break; // constant wire shift is nearly free
		case OpKind::AND:
		case OpKind::OR:    area = 1.00 * w;        delay = 1.0;  break;
		case OpKind::XOR:   area = 2.00 * w;        delay = 1.6;  break;
		case OpKind::MUX:   area = 2.50 * w;        delay = 1.8;  break;
		case OpKind::ADD:
		case OpKind::SUB:   area = 6.00 * w;        delay = 3.0 + 1.5 * lw; break;
		case OpKind::MUL:   area = 8.00 * w * w;    delay = 6.0 + 3.5 * lw; break;
	}
	if (mode == CostMode::Area) return area;
	if (mode == CostMode::Delay) return delay + 0.01 * area;
	return 0.55 * area + 2.5 * delay;
}

uint64_t mask_bits(uint64_t v, int width) {
	if (width >= 64) return v;
	if (width <= 0) return 0;
	return v & ((1ULL << width) - 1ULL);
}

bool is_pow2(uint64_t v, uint64_t &shift_out) {
	if (v == 0 || (v & (v - 1)) != 0) return false;
	shift_out = 0;
	while ((v >> shift_out) > 1) ++shift_out;
	return true;
}

class EGraph {
public:
	std::vector<int> parent;
	std::vector<std::vector<ENode>> classes;
	std::unordered_map<ENode, int, ENodeHash> memo;
	std::vector<int> worklist;
	size_t total_nodes = 0;
	size_t max_nodes = 4096;
	uint64_t rewrites_applied = 0;

	int find(int id) {
		int r = id;
		while (r != parent[r]) r = parent[r];
		while (parent[id] != r) {
			int nxt = parent[id];
			parent[id] = r;
			id = nxt;
		}
		return r;
	}

	ENode canonicalize(ENode n) {
		if (n.c0 >= 0) n.c0 = find(n.c0);
		if (n.c1 >= 0) n.c1 = find(n.c1);
		if (n.c2 >= 0) n.c2 = find(n.c2);
		// Canonical ordering for commutative ops
		if ((n.op == OpKind::ADD || n.op == OpKind::MUL || n.op == OpKind::AND ||
		     n.op == OpKind::OR || n.op == OpKind::XOR) && n.c1 < n.c0) {
			std::swap(n.c0, n.c1);
		}
		return n;
	}

	int add(ENode n) {
		n = canonicalize(n);
		auto it = memo.find(n);
		if (it != memo.end())
			return find(it->second);
		if (total_nodes >= max_nodes)
			return -1;
		int id = static_cast<int>(classes.size());
		parent.push_back(id);
		classes.push_back({n});
		memo[n] = id;
		++total_nodes;
		return id;
	}

	int merge(int a, int b) {
		a = find(a);
		b = find(b);
		if (a == b) return a;
		if (classes[a].size() < classes[b].size())
			std::swap(a, b);
		parent[b] = a;
		classes[a].insert(classes[a].end(), classes[b].begin(), classes[b].end());
		classes[b].clear();
		worklist.push_back(a);
		++rewrites_applied;
		return a;
	}

	void rebuild() {
		while (!worklist.empty()) {
			std::vector<int> todo;
			todo.swap(worklist);
			for (int &id : todo) id = find(id);
			std::sort(todo.begin(), todo.end());
			todo.erase(std::unique(todo.begin(), todo.end()), todo.end());

			std::vector<std::pair<int, int>> pending_merges;
			std::unordered_map<ENode, int, ENodeHash> new_memo;
			new_memo.reserve(memo.size() + 16);
			for (int cid = 0; cid < static_cast<int>(classes.size()); ++cid) {
				if (find(cid) != cid) continue;
				std::vector<ENode> dedup;
				dedup.reserve(classes[cid].size());
				for (auto n : classes[cid]) {
					n = canonicalize(n);
					auto it = new_memo.find(n);
					if (it == new_memo.end()) {
						new_memo[n] = cid;
						dedup.push_back(n);
					} else {
						int other = find(it->second);
						if (other != cid)
							pending_merges.emplace_back(cid, other);
					}
				}
				classes[cid].swap(dedup);
			}
			memo.swap(new_memo);
			for (auto [x, y] : pending_merges)
				merge(x, y);
		}
	}

	bool get_const(int cid, uint64_t &out_val) {
		cid = find(cid);
		for (const auto &n : classes[cid]) {
			if (n.op == OpKind::CONST) {
				out_val = n.val;
				return true;
			}
		}
		return false;
	}

	int add_const(int width, uint64_t val) {
		ENode n;
		n.op = OpKind::CONST;
		n.width = width;
		n.val = mask_bits(val, width);
		return add(n);
	}

	int add_bin(OpKind op, int width, int c0, int c1) {
		ENode n;
		n.op = op;
		n.width = width;
		n.c0 = c0;
		n.c1 = c1;
		return add(n);
	}

	int add_mux(int width, int c_false, int c_true, int c_sel) {
		ENode n;
		n.op = OpKind::MUX;
		n.width = width;
		n.c0 = c_false; // A (when S=0)
		n.c1 = c_true;  // B (when S=1)
		n.c2 = c_sel;   // S
		return add(n);
	}

	void saturate(int max_iters) {
		for (int iter = 0; iter < max_iters; ++iter) {
			if (total_nodes >= max_nodes) break;
			size_t nodes_before = total_nodes;
			uint64_t rw_before = rewrites_applied;
			int ncls = static_cast<int>(classes.size());
			std::vector<std::pair<int, int>> merges;

			auto enqueue_eq = [&](int a, int b) {
				if (a >= 0 && b >= 0 && find(a) != find(b))
					merges.emplace_back(a, b);
			};

			for (int cid = 0; cid < ncls; ++cid) {
				if (find(cid) != cid) continue;
				// Snapshot nodes so new additions don't invalidate iterators
				std::vector<ENode> snap = classes[cid];
				for (const auto &n : snap) {
					if (total_nodes >= max_nodes) break;
					uint64_t k0 = 0, k1 = 0, sh = 0;
					bool is_k0 = (n.c0 >= 0) && get_const(n.c0, k0);
					bool is_k1 = (n.c1 >= 0) && get_const(n.c1, k1);

					// 1. Constant folding
					if (is_k0 && is_k1 && n.op != OpKind::MUX) {
						uint64_t res = 0;
						bool fold = true;
						switch (n.op) {
							case OpKind::ADD: res = k0 + k1; break;
							case OpKind::SUB: res = k0 - k1; break;
							case OpKind::MUL: res = k0 * k1; break;
							case OpKind::SHL: res = (k1 >= 64) ? 0 : (k0 << k1); break;
							case OpKind::AND: res = k0 & k1; break;
							case OpKind::OR:  res = k0 | k1; break;
							case OpKind::XOR: res = k0 ^ k1; break;
							default: fold = false; break;
						}
						if (fold) enqueue_eq(cid, add_const(n.width, res));
					}

					// 2. Identity & annihilators
					if (n.op == OpKind::ADD) {
						if (is_k0 && k0 == 0) enqueue_eq(cid, n.c1);
						if (is_k1 && k1 == 0) enqueue_eq(cid, n.c0);
						// x + x -> x << 1
						if (find(n.c0) == find(n.c1)) {
							int one = add_const(n.width, 1);
							if (one >= 0) enqueue_eq(cid, add_bin(OpKind::SHL, n.width, n.c0, one));
						}
					} else if (n.op == OpKind::SUB) {
						if (is_k1 && k1 == 0) enqueue_eq(cid, n.c0);
						if (find(n.c0) == find(n.c1)) enqueue_eq(cid, add_const(n.width, 0));
					} else if (n.op == OpKind::AND) {
						if ((is_k0 && k0 == 0) || (is_k1 && k1 == 0)) enqueue_eq(cid, add_const(n.width, 0));
						if (find(n.c0) == find(n.c1)) enqueue_eq(cid, n.c0);
					} else if (n.op == OpKind::OR) {
						if (is_k0 && k0 == 0) enqueue_eq(cid, n.c1);
						if (is_k1 && k1 == 0) enqueue_eq(cid, n.c0);
						if (find(n.c0) == find(n.c1)) enqueue_eq(cid, n.c0);
					} else if (n.op == OpKind::XOR) {
						if (is_k0 && k0 == 0) enqueue_eq(cid, n.c1);
						if (is_k1 && k1 == 0) enqueue_eq(cid, n.c0);
						if (find(n.c0) == find(n.c1)) enqueue_eq(cid, add_const(n.width, 0));
					} else if (n.op == OpKind::MUL) {
						if ((is_k0 && k0 == 0) || (is_k1 && k1 == 0)) enqueue_eq(cid, add_const(n.width, 0));
						if (is_k0 && k0 == 1) enqueue_eq(cid, n.c1);
						if (is_k1 && k1 == 1) enqueue_eq(cid, n.c0);
						// Strength reduction: x * 2^k, x * (2^k + 1), x * (2^k - 1)
						auto strength_reduce_mul = [&](int x_cls, uint64_t coeff) {
							if (coeff >= 2 && is_pow2(coeff, sh)) {
								int csh = add_const(n.width, sh);
								if (csh >= 0) enqueue_eq(cid, add_bin(OpKind::SHL, n.width, x_cls, csh));
							} else if (coeff >= 3 && is_pow2(coeff - 1, sh)) {
								int csh = add_const(n.width, sh);
								int sx = (csh >= 0) ? add_bin(OpKind::SHL, n.width, x_cls, csh) : -1;
								if (sx >= 0) enqueue_eq(cid, add_bin(OpKind::ADD, n.width, sx, x_cls));
							} else if (coeff >= 3 && is_pow2(coeff + 1, sh)) {
								int csh = add_const(n.width, sh);
								int sx = (csh >= 0) ? add_bin(OpKind::SHL, n.width, x_cls, csh) : -1;
								if (sx >= 0) enqueue_eq(cid, add_bin(OpKind::SUB, n.width, sx, x_cls));
							}
						};
						if (is_k1) strength_reduce_mul(n.c0, k1);
						if (is_k0) strength_reduce_mul(n.c1, k0);
					} else if (n.op == OpKind::SHL) {
						if (is_k1 && k1 == 0) enqueue_eq(cid, n.c0);
						if (is_k0 && k0 == 0) enqueue_eq(cid, add_const(n.width, 0));
					} else if (n.op == OpKind::MUX) {
						uint64_t ks = 0;
						if (get_const(n.c2, ks))
							enqueue_eq(cid, (ks & 1ULL) ? n.c1 : n.c0);
						if (find(n.c0) == find(n.c1))
							enqueue_eq(cid, n.c0);
						// MUX-arithmetic hoisting: s ? (a + c) : (a + b) <-> a + (s ? c : b)
						std::vector<ENode> left_nodes = classes[find(n.c0)];
						std::vector<ENode> right_nodes = classes[find(n.c1)];
						for (const auto &l : left_nodes) {
							if (l.op != OpKind::ADD && l.op != OpKind::AND && l.op != OpKind::OR && l.op != OpKind::MUL)
								continue;
							for (const auto &r : right_nodes) {
								if (r.op != l.op || r.width != l.width) continue;
								int common = -1, u0 = -1, u1 = -1;
								if (find(l.c0) == find(r.c0)) { common = l.c0; u0 = l.c1; u1 = r.c1; }
								else if (find(l.c0) == find(r.c1)) { common = l.c0; u0 = l.c1; u1 = r.c0; }
								else if (find(l.c1) == find(r.c0)) { common = l.c1; u0 = l.c0; u1 = r.c1; }
								else if (find(l.c1) == find(r.c1)) { common = l.c1; u0 = l.c0; u1 = r.c0; }
								if (common >= 0) {
									int inner_m = add_mux(n.width, u0, u1, n.c2);
									if (inner_m >= 0)
										enqueue_eq(cid, add_bin(l.op, n.width, common, inner_m));
								}
							}
						}
					}

					// 3. Factoring / distributivity & like-term combining: a*k1 + a*k2 -> a*(k1+k2), a*b + a*c -> a*(b+c)
					if (n.op == OpKind::ADD || n.op == OpKind::OR) {
						OpKind inner = (n.op == OpKind::ADD) ? OpKind::MUL : OpKind::AND;
						std::vector<ENode> ln = classes[find(n.c0)];
						std::vector<ENode> rn = classes[find(n.c1)];
						for (const auto &l : ln) {
							if (l.op != inner || l.width != n.width) continue;
							for (const auto &r : rn) {
								if (r.op != inner || r.width != n.width) continue;
								int common = -1, u0 = -1, u1 = -1;
								if (find(l.c0) == find(r.c0)) { common = l.c0; u0 = l.c1; u1 = r.c1; }
								else if (find(l.c0) == find(r.c1)) { common = l.c0; u0 = l.c1; u1 = r.c0; }
								else if (find(l.c1) == find(r.c0)) { common = l.c1; u0 = l.c0; u1 = r.c1; }
								else if (find(l.c1) == find(r.c1)) { common = l.c1; u0 = l.c0; u1 = r.c0; }
								if (common >= 0) {
									int sum_c = add_bin(n.op, n.width, u0, u1);
									if (sum_c >= 0)
										enqueue_eq(cid, add_bin(inner, n.width, common, sum_c));
								}
							}
						}
						// x + (x << k) -> x * (2^k + 1) handled in reverse; here we also combine (x<<k) + x or fold assoc consts
						if (n.op == OpKind::ADD) {
							for (const auto &l : ln) {
								if (l.op == OpKind::ADD && l.width == n.width) {
									uint64_t kl = 0, kr = 0;
									if (get_const(l.c1, kl) && is_k1) {
										int kc = add_const(n.width, kl + k1);
										if (kc >= 0) enqueue_eq(cid, add_bin(OpKind::ADD, n.width, l.c0, kc));
									} else if (get_const(l.c0, kl) && is_k1) {
										int kc = add_const(n.width, kl + k1);
										if (kc >= 0) enqueue_eq(cid, add_bin(OpKind::ADD, n.width, l.c1, kc));
									}
									(void)kr;
								}
							}
						}
					}
				}
			}

			for (auto [a, b] : merges)
				merge(a, b);
			rebuild();
			if (total_nodes == nodes_before && rewrites_applied == rw_before)
				break; // Saturated fixed-point reached!
		}
	}

	struct BestChoice {
		double cost = std::numeric_limits<double>::infinity();
		ENode node;
		bool valid = false;
	};

	std::vector<BestChoice> extract_costs(CostMode mode) {
		int ncls = static_cast<int>(classes.size());
		std::vector<BestChoice> best(ncls);
		// Bellman-Ford / Dijkstra fixed-point extraction (cycle-safe)
		for (int round = 0; round < ncls + 2; ++round) {
			bool changed = false;
			for (int cid = 0; cid < ncls; ++cid) {
				if (find(cid) != cid) continue;
				for (const auto &n : classes[cid]) {
					double c = op_cost(n.op, n.width, mode);
					bool ok = true;
					if (n.c0 >= 0) {
						int r0 = find(n.c0);
						if (!best[r0].valid) ok = false;
						else c += best[r0].cost;
					}
					if (n.c1 >= 0) {
						int r1 = find(n.c1);
						if (!best[r1].valid) ok = false;
						else c += best[r1].cost;
					}
					if (n.c2 >= 0) {
						int r2 = find(n.c2);
						if (!best[r2].valid) ok = false;
						else c += best[r2].cost;
					}
					if (ok && c + 1e-12 < best[cid].cost) {
						best[cid].cost = c;
						best[cid].node = n;
						best[cid].valid = true;
						changed = true;
					}
				}
			}
			if (!changed) break;
		}
		return best;
	}
};

bool is_supported_word_cell(const RTLIL::Cell *c, OpKind &kind_out) {
	if (!c) return false;
	// Only handle unsigned matching-width combinational word operators for bit-exact verified rewrites
	if (c->type == ID($add)) { kind_out = OpKind::ADD; }
	else if (c->type == ID($sub)) { kind_out = OpKind::SUB; }
	else if (c->type == ID($mul)) { kind_out = OpKind::MUL; }
	else if (c->type == ID($shl)) { kind_out = OpKind::SHL; }
	else if (c->type == ID($and)) { kind_out = OpKind::AND; }
	else if (c->type == ID($or))  { kind_out = OpKind::OR;  }
	else if (c->type == ID($xor)) { kind_out = OpKind::XOR; }
	else if (c->type == ID($mux)) { kind_out = OpKind::MUX; }
	else return false;

	if (c->parameters.count(ID::A_SIGNED) && c->parameters.at(ID::A_SIGNED).as_bool()) return false;
	if (c->parameters.count(ID::B_SIGNED) && c->parameters.at(ID::B_SIGNED).as_bool()) return false;
	if (!c->hasPort(ID::Y)) return false;
	int wy = c->getPort(ID::Y).size();
	if (wy <= 0 || wy > 64) return false;
	if (kind_out == OpKind::MUX) {
		return c->getPort(ID::A).size() == wy && c->getPort(ID::B).size() == wy && c->getPort(ID::S).size() == 1;
	}
	if (c->getPort(ID::A).size() != wy || c->getPort(ID::B).size() != wy)
		return false;
	return true;
}

RTLIL::SigSpec emit_eclass(RTLIL::Module *mod, EGraph &eg, const std::vector<EGraph::BestChoice> &best,
                           int cid, const std::vector<RTLIL::SigSpec> &var_sigs,
                           dict<int, RTLIL::SigSpec> &emitted, int &counter) {
	cid = eg.find(cid);
	auto it = emitted.find(cid);
	if (it != emitted.end())
		return it->second;
	const auto &n = best[cid].node;
	if (n.op == OpKind::VAR) {
		emitted[cid] = var_sigs[n.val];
		return var_sigs[n.val];
	}
	if (n.op == OpKind::CONST) {
		RTLIL::SigSpec c = RTLIL::Const(n.val, n.width);
		emitted[cid] = c;
		return c;
	}
	RTLIL::SigSpec a = emit_eclass(mod, eg, best, n.c0, var_sigs, emitted, counter);
	RTLIL::SigSpec b = emit_eclass(mod, eg, best, n.c1, var_sigs, emitted, counter);
	RTLIL::Wire *yw = mod->addWire(mod->uniquify(stringf("$phx_eg_%d", counter++)), n.width);
	RTLIL::SigSpec y(yw);
	RTLIL::IdString cname = mod->uniquify(stringf("$phx_eg_c_%d", counter++));
	switch (n.op) {
		case OpKind::ADD: mod->addAdd(cname, a, b, y, false); break;
		case OpKind::SUB: mod->addSub(cname, a, b, y, false); break;
		case OpKind::MUL: mod->addMul(cname, a, b, y, false); break;
		case OpKind::SHL: mod->addShl(cname, a, b, y, false); break;
		case OpKind::AND: mod->addAnd(cname, a, b, y, false); break;
		case OpKind::OR:  mod->addOr(cname, a, b, y, false);  break;
		case OpKind::XOR: mod->addXor(cname, a, b, y, false); break;
		case OpKind::MUX: {
			RTLIL::SigSpec s = emit_eclass(mod, eg, best, n.c2, var_sigs, emitted, counter);
			mod->addMux(cname, a, b, s, y);
			break;
		}
		default: break;
	}
	emitted[cid] = y;
	return y;
}

struct ModuleEGraphStats {
	std::string module_name;
	size_t eclasses = 0;
	size_t enodes = 0;
	uint64_t rewrites = 0;
	double cost_before = 0.0;
	double cost_after = 0.0;
	size_t cells_replaced = 0;
};

ModuleEGraphStats optimize_module_egraph(RTLIL::Module *mod, CostMode mode, int max_iters, size_t max_nodes) {
	ModuleEGraphStats st;
	st.module_name = mod->name.str();

	SigMap sigmap(mod);
	std::vector<RTLIL::Cell*> candidates;
	dict<RTLIL::SigSpec, RTLIL::Cell*> y_driver;

	for (auto *c : mod->cells()) {
		OpKind ok;
		if (is_supported_word_cell(c, ok)) {
			candidates.push_back(c);
			y_driver[sigmap(c->getPort(ID::Y))] = c;
		}
	}
	if (candidates.empty()) return st;

	EGraph eg;
	eg.max_nodes = max_nodes;
	std::vector<RTLIL::SigSpec> var_sigs;
	dict<RTLIL::SigSpec, int> sig_to_cls;
	pool<RTLIL::Cell*> visiting;

	std::function<int(const RTLIL::SigSpec&, int)> lower = [&](const RTLIL::SigSpec &raw, int width) -> int {
		RTLIL::SigSpec s = sigmap(raw);
		auto it = sig_to_cls.find(s);
		if (it != sig_to_cls.end())
			return it->second;
		if (s.is_fully_const()) {
			uint64_t v = 0;
			if (s.size() <= 64 && s.is_fully_def())
				v = s.as_const().as_int() & ((s.size() == 64) ? ~0ULL : ((1ULL << s.size()) - 1ULL));
			else {
				ENode vn;
				vn.op = OpKind::VAR;
				vn.width = s.size();
				vn.val = var_sigs.size();
				var_sigs.push_back(s);
				int vid = eg.add(vn);
				if (vid >= 0) sig_to_cls[s] = vid;
				return vid;
			}
			int cid = eg.add_const(s.size(), v);
			if (cid >= 0) sig_to_cls[s] = cid;
			return cid;
		}
		auto dit = y_driver.find(s);
		if (dit != y_driver.end() && !visiting.count(dit->second)) {
			RTLIL::Cell *c = dit->second;
			OpKind ok;
			is_supported_word_cell(c, ok);
			visiting.insert(c);
			int cid = -1;
			if (ok == OpKind::MUX) {
				int c0 = lower(c->getPort(ID::A), c->getPort(ID::A).size());
				int c1 = lower(c->getPort(ID::B), c->getPort(ID::B).size());
				int c2 = lower(c->getPort(ID::S), 1);
				if (c0 >= 0 && c1 >= 0 && c2 >= 0)
					cid = eg.add_mux(c->getPort(ID::Y).size(), c0, c1, c2);
			} else {
				int c0 = lower(c->getPort(ID::A), c->getPort(ID::A).size());
				int c1 = lower(c->getPort(ID::B), c->getPort(ID::B).size());
				if (c0 >= 0 && c1 >= 0)
					cid = eg.add_bin(ok, c->getPort(ID::Y).size(), c0, c1);
			}
			visiting.erase(c);
			if (cid >= 0) {
				sig_to_cls[s] = cid;
				return cid;
			}
		}
		ENode vn;
		vn.op = OpKind::VAR;
		vn.width = width;
		vn.val = var_sigs.size();
		var_sigs.push_back(s);
		int vid = eg.add(vn);
		if (vid >= 0) sig_to_cls[s] = vid;
		return vid;
	};

	// Record root outputs and baseline cost (sum of original operator costs)
	std::vector<std::pair<RTLIL::Cell*, int>> roots;
	for (auto *c : candidates) {
		OpKind ok;
		is_supported_word_cell(c, ok);
		st.cost_before += op_cost(ok, c->getPort(ID::Y).size(), mode);
		int cid = lower(c->getPort(ID::Y), c->getPort(ID::Y).size());
		if (cid >= 0)
			roots.emplace_back(c, cid);
	}

	// Bail out without mutating module if hitting max_nodes prevented lowering every candidate
	if (roots.size() != candidates.size()) return st;

	// Run equality saturation
	eg.saturate(max_iters);
	st.eclasses = eg.classes.size();
	st.enodes = eg.total_nodes;
	st.rewrites = eg.rewrites_applied;

	// Extract optimal expressions for every root
	auto best = eg.extract_costs(mode);

	// Check DAG cost of extracted expressions (counting each unique emitted e-class once)
	dict<int, bool> counted_cls;
	std::function<double(int)> dag_cost = [&](int cid) -> double {
		cid = eg.find(cid);
		if (counted_cls.count(cid) || !best[cid].valid) return 0.0;
		counted_cls[cid] = true;
		const auto &n = best[cid].node;
		double c = op_cost(n.op, n.width, mode);
		if (n.c0 >= 0) c += dag_cost(n.c0);
		if (n.c1 >= 0) c += dag_cost(n.c1);
		if (n.c2 >= 0) c += dag_cost(n.c2);
		return c;
	};

	// Determine externally observable candidate outputs (referenced by ports, non-candidate cells, or opaque VAR slices/concats)
	pool<RTLIL::Cell*> cand_set(candidates.begin(), candidates.end());
	pool<RTLIL::SigBit> ext_bits;
	for (auto *w : mod->wires())
		if (w->port_output)
			for (auto b : sigmap(RTLIL::SigSpec(w))) ext_bits.insert(b);
	for (auto *c : mod->cells()) {
		if (cand_set.count(c)) continue;
		for (const auto &kv : c->connections())
			for (auto b : sigmap(kv.second)) ext_bits.insert(b);
	}
	for (const auto &vs : var_sigs)
		for (auto b : vs)
			if (b.wire) ext_bits.insert(b);
	std::vector<std::pair<RTLIL::Cell*, int>> live_roots;
	for (auto &[c, cid] : roots) {
		bool is_ext = false;
		for (auto b : sigmap(c->getPort(ID::Y))) {
			if (ext_bits.count(b)) { is_ext = true; break; }
		}
		if (is_ext) live_roots.emplace_back(c, cid);
	}
	if (live_roots.empty()) live_roots = roots;

	double total_after = 0.0;
	for (auto &[c, cid] : live_roots)
		total_after += dag_cost(cid);
	st.cost_after = total_after;

	// Commit rewrite strictly when technology-aware DAG cost improves (non-regressive guarantee!)
	if (st.cost_after + 1e-6 < st.cost_before) {
		dict<int, RTLIL::SigSpec> emitted;
		int counter = 0;
		for (auto &[c, cid] : live_roots) {
			RTLIL::SigSpec orig_y = c->getPort(ID::Y);
			RTLIL::SigSpec new_y = emit_eclass(mod, eg, best, cid, var_sigs, emitted, counter);
			if (sigmap(new_y) != sigmap(orig_y))
				mod->connect(orig_y, new_y);
		}
		for (auto *c : candidates) {
			mod->remove(c);
			++st.cells_replaced;
		}
	} else {
		st.cost_after = st.cost_before;
	}
	return st;
}

} // namespace

struct PhoenixEGraphOptPass : public Pass {
	PhoenixEGraphOptPass() : Pass("phoenix_egraph_opt", "Phoenix congruence-closed e-graph equality saturation datapath optimizer") {}

	void help() override {
		log("\n");
		log("    phoenix_egraph_opt [-mode delay|area|balanced] [-max_iters <K>] [-max_nodes <M>] [-report_json <file>]\n");
		log("\n");
		log("Applies verified bitvector equality saturation (ROVER/egg architecture) over word-level\n");
		log("unsigned arithmetic/logic/MUX cones ($add, $sub, $mul, $shl, $and, $or, $xor, $mux)\n");
		log("with strength reduction, factoring, and MUX-arithmetic hoisting.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		CostMode mode = CostMode::Balanced;
		int max_iters = 6;
		size_t max_nodes = 4096;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-mode" && argidx + 1 < args.size()) {
				std::string m = args[++argidx];
				if (m == "delay") mode = CostMode::Delay;
				else if (m == "area") mode = CostMode::Area;
				else mode = CostMode::Balanced;
			} else if (args[argidx] == "-max_iters" && argidx + 1 < args.size()) {
				max_iters = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-max_nodes" && argidx + 1 < args.size()) {
				max_nodes = static_cast<size_t>(std::max(64, std::atoi(args[++argidx].c_str())));
			} else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, true);

		std::vector<ModuleEGraphStats> results;
		auto &tel = get_telemetry(design);
		double sum_before = 0.0, sum_after = 0.0;
		uint64_t sum_rw = 0;

		for (auto *m : design->selected_modules()) {
			if (m->get_blackbox_attribute()) continue;
			auto st = optimize_module_egraph(m, mode, max_iters, max_nodes);
			if (st.enodes > 0) {
				log("phoenix_egraph_opt [%s]: eclasses=%zu enodes=%zu rewrites=%llu cost %.2f -> %.2f (replaced=%zu)\n",
				    st.module_name.c_str(), st.eclasses, st.enodes, (unsigned long long)st.rewrites,
				    st.cost_before, st.cost_after, st.cells_replaced);
				tel.egraph_nodes_peak = std::max<uint64_t>(tel.egraph_nodes_peak, st.enodes);
				tel.egraph_classes_peak = std::max<uint64_t>(tel.egraph_classes_peak, st.eclasses);
				sum_rw += st.rewrites;
				sum_before += st.cost_before;
				sum_after += st.cost_after;
				results.push_back(std::move(st));
			}
		}
		tel.egraph_rewrites_applied += sum_rw;
		if (sum_before > 0.0) {
			tel.egraph_cost_before = sum_before;
			tel.egraph_cost_after = sum_after;
		}

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.yosys.egraph_opt.v1\",\n";
			ofs << "  \"total_rewrites\": " << sum_rw << ",\n";
			ofs << "  \"cost_before\": " << sum_before << ",\n";
			ofs << "  \"cost_after\": " << sum_after << ",\n";
			ofs << "  \"cost_reduction_pct\": " << (sum_before > 0.0 ? 100.0 * (sum_before - sum_after) / sum_before : 0.0) << ",\n";
			ofs << "  \"modules\": [\n";
			for (size_t i = 0; i < results.size(); ++i) {
				const auto &r = results[i];
				ofs << "    {\"name\": \"" << json_escape(r.module_name) << "\", \"eclasses\": " << r.eclasses
				    << ", \"enodes\": " << r.enodes << ", \"rewrites\": " << r.rewrites
				    << ", \"cost_before\": " << r.cost_before << ", \"cost_after\": " << r.cost_after
				    << ", \"cells_replaced\": " << r.cells_replaced << "}"
				    << (i + 1 < results.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}
	}
} PhoenixEGraphOptPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
