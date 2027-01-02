/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Pass: phoenix_csa_share [-report_json <out.json>]
 *
 *  Mux-Aware Arithmetic Sharing & 3:2 Carry-Save Adder (CSA) Compressor Merger.
 *  Identifies multi-operand $add/$sub chains and $mux-selected arithmetic cones
 *  (e.g., sel ? (a + b + c) : (a + d + e) or (x + y) + (z + w)), factors shared
 *  operands across $mux boundaries, pairs branch-exclusive operands into $mux
 *  selectors, and lowers 3+-operand sums into bit-parallel 3:2 Carry-Save ($fa)
 *  compressor vectors feeding a single final Carry-Propagate $add.
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static bool is_add_or_sub(const RTLIL::Cell *c) {
	return c && (c->type == ID($add) || c->type == ID($sub)) &&
	       c->hasPort(ID::A) && c->hasPort(ID::B) && c->hasPort(ID::Y);
}

static bool is_word_mux(const RTLIL::Cell *c) {
	return c && c->type == ID($mux) &&
	       c->hasPort(ID::A) && c->hasPort(ID::B) && c->hasPort(ID::S) && c->hasPort(ID::Y) &&
	       c->getPort(ID::S).size() == 1;
}

static bool is_cell_signed_port(const RTLIL::Cell *c, RTLIL::IdString param) {
	auto it = c->parameters.find(param);
	return it != c->parameters.end() && it->second.as_bool();
}

static RTLIL::SigSpec normalize_width(const RTLIL::SigSpec &raw, bool is_signed, int target_w) {
	int sz = raw.size();
	if (sz == target_w) return raw;
	if (sz > target_w) return raw.extract(0, target_w);
	RTLIL::SigSpec res = raw;
	RTLIL::SigBit pad = (is_signed && sz > 0) ? raw[sz - 1] : RTLIL::S0;
	for (int i = sz; i < target_w; ++i)
		res.append(pad);
	return res;
}

static bool is_zero_sig(const RTLIL::SigSpec &s) {
	return s.is_fully_zero();
}

struct AddTerm {
	RTLIL::SigSpec sig; // always normalized to width W
	bool neg = false;
};

struct CsaModuleStats {
	std::string name;
	int cpa_before = 0;
	int cpa_after = 0;
	int mux_factored = 0;
	int csa_compressors = 0;
	int cells_before = 0;
	int cells_after = 0;
	int cells_reduced = 0;
};

static int count_cpa_cells(RTLIL::Module *mod) {
	int n = 0;
	for (auto *c : mod->cells())
		if (is_add_or_sub(c)) ++n;
	return n;
}

static void build_driver_and_fanout(RTLIL::Module *mod, const SigMap &sigmap,
                                    dict<RTLIL::SigSpec, RTLIL::Cell*> &y_driver,
                                    dict<RTLIL::SigBit, int> &bit_fanout,
                                    pool<RTLIL::SigBit> &po_bits) {
	y_driver.clear();
	bit_fanout.clear();
	po_bits.clear();
	for (auto *w : mod->wires()) {
		if (w->port_output) {
			for (auto b : sigmap(RTLIL::SigSpec(w))) {
				if (b.wire) {
					po_bits.insert(b);
					bit_fanout[b] += 1;
				}
			}
		}
	}
	for (auto *c : mod->cells()) {
		if (c->hasPort(ID::Y)) {
			RTLIL::SigSpec ys = sigmap(c->getPort(ID::Y));
			y_driver[ys] = c;
		}
		for (const auto &conn : c->connections()) {
			if (c->input(conn.first)) {
				for (auto b : sigmap(conn.second)) {
					if (b.wire) bit_fanout[b] += 1;
				}
			}
		}
	}
}

static bool is_single_fanout_cell(RTLIL::Cell *c, const SigMap &sigmap,
                                  const dict<RTLIL::SigBit, int> &bit_fanout,
                                  const pool<RTLIL::SigBit> &po_bits) {
	if (!c || !c->hasPort(ID::Y)) return false;
	RTLIL::SigSpec ys = sigmap(c->getPort(ID::Y));
	if (ys.empty()) return false;
	for (auto b : ys) {
		if (!b.wire) return false;
		if (po_bits.count(b)) return false;
		auto it = bit_fanout.find(b);
		if (it == bit_fanout.end() || it->second != 1) return false;
	}
	return true;
}

static bool is_arith_chain_safe(RTLIL::Cell *c, int target_w) {
	if (!is_add_or_sub(c)) return false;
	if (c->getPort(ID::Y).size() != target_w) return false;
	return true;
}

static void collect_terms_rec(const RTLIL::SigSpec &sig, bool neg, bool is_signed, int target_w,
                              const SigMap &sigmap,
                              const dict<RTLIL::SigSpec, RTLIL::Cell*> &y_driver,
                              const dict<RTLIL::SigBit, int> &bit_fanout,
                              const pool<RTLIL::SigBit> &po_bits,
                              bool allow_expand_self,
                              pool<RTLIL::Cell*> &visited,
                              std::vector<AddTerm> &terms,
                              std::vector<RTLIL::Cell*> &absorbed) {
	RTLIL::SigSpec s = normalize_width(sigmap(sig), is_signed, target_w);
	if (is_zero_sig(s)) return;
	if (allow_expand_self) {
		auto it = y_driver.find(s);
		if (it != y_driver.end()) {
			RTLIL::Cell *drv = it->second;
			if (!visited.count(drv) && is_arith_chain_safe(drv, target_w) &&
			    is_single_fanout_cell(drv, sigmap, bit_fanout, po_bits)) {
				visited.insert(drv);
				absorbed.push_back(drv);
				bool a_sig = is_cell_signed_port(drv, ID::A_SIGNED);
				bool b_sig = is_cell_signed_port(drv, ID::B_SIGNED);
				bool sub = (drv->type == ID($sub));
				collect_terms_rec(drv->getPort(ID::A), neg, a_sig, target_w, sigmap, y_driver, bit_fanout, po_bits, true, visited, terms, absorbed);
				collect_terms_rec(drv->getPort(ID::B), sub ? !neg : neg, b_sig, target_w, sigmap, y_driver, bit_fanout, po_bits, true, visited, terms, absorbed);
				return;
			}
		}
	}
	terms.push_back({s, neg});
}

// Emit bit-parallel 3:2 CSA ($fa) reduction + single final CPA $add for (pos_terms - neg_terms) mod 2^W
static RTLIL::SigSpec emit_csa_sum(RTLIL::Module *mod,
                                   const std::vector<RTLIL::SigSpec> &pos_in,
                                   const std::vector<RTLIL::SigSpec> &neg_in,
                                   const std::vector<RTLIL::SigBit> &extra_cins,
                                   int width,
                                   int &id_counter,
                                   int &csa_count_out) {
	std::vector<RTLIL::SigSpec> ops;
	std::vector<RTLIL::SigBit> cins = extra_cins;

	for (const auto &p : pos_in) {
		if (!is_zero_sig(p)) ops.push_back(p);
	}
	for (const auto &n : neg_in) {
		if (is_zero_sig(n)) continue;
		// Two's complement: -n = (~n) + 1 mod 2^W
		RTLIL::Wire *nw = mod->addWire(mod->uniquify(stringf("$phx_csa_inv_%d", id_counter++)), width);
		mod->addNot(mod->uniquify(stringf("$phx_csa_not_%d", id_counter++)), n, nw, false);
		ops.push_back(RTLIL::SigSpec(nw));
		cins.push_back(RTLIL::S1);
	}

	// Fold constant 1 carry-ins into an integer bias
	uint64_t const_bias = 0;
	std::vector<RTLIL::SigBit> dyn_cins;
	for (auto cb : cins) {
		if (cb == RTLIL::S1) ++const_bias;
		else if (cb != RTLIL::S0) dyn_cins.push_back(cb);
	}

	// Helper to pop a free dynamic or constant 1'b1 carry-in bit for a CSA stage
	auto take_cin = [&]() -> RTLIL::SigBit {
		if (!dyn_cins.empty()) {
			RTLIL::SigBit b = dyn_cins.back();
			dyn_cins.pop_back();
			return b;
		}
		if (const_bias > 0) {
			--const_bias;
			return RTLIL::S1;
		}
		return RTLIL::S0;
	};

	// Keep adding carry-in operands only if there won't be enough free CSA slots
	auto flush_leftover_cins = [&]() {
		if (const_bias > 0) {
			RTLIL::SigSpec cs(RTLIL::Const(const_bias, width));
			ops.push_back(cs);
			const_bias = 0;
		}
		for (auto cb : dyn_cins) {
			RTLIL::SigSpec cs(cb);
			for (int i = 1; i < width; ++i) cs.append(RTLIL::S0);
			ops.push_back(cs);
		}
		dyn_cins.clear();
	};

	if (ops.empty()) {
		flush_leftover_cins();
		if (ops.empty()) return RTLIL::Const(0, width);
	}

	if (width < 2) {
		flush_leftover_cins();
		RTLIL::SigSpec acc = ops[0];
		for (size_t i = 1; i < ops.size(); ++i) {
			RTLIL::Wire *yw = mod->addWire(mod->uniquify(stringf("$phx_csa_s1_%d", id_counter++)), width);
			mod->addAdd(mod->uniquify(stringf("$phx_csa_add1_%d", id_counter++)), acc, ops[i], yw, false);
			acc = yw;
		}
		return acc;
	}

	// While we have >= 3 operands (or 2 operands plus leftover carry-in bits that fit via one CSA), compress 3:2 using $fa
	while (ops.size() >= 3 || (ops.size() == 2 && (!dyn_cins.empty() || const_bias > 0))) {
		if (ops.size() == 2) {
			// Inject 0 as third operand only if we can fold a free carry-in bit, avoiding an extra operand
			RTLIL::SigBit cin = take_cin();
			RTLIL::Wire *sw = mod->addWire(mod->uniquify(stringf("$phx_csa_sum_%d", id_counter++)), width);
			RTLIL::Wire *cw = mod->addWire(mod->uniquify(stringf("$phx_csa_car_%d", id_counter++)), width);
			mod->addFa(mod->uniquify(stringf("$phx_csa_fa_%d", id_counter++)), ops[0], ops[1], RTLIL::Const(0, width), cw, sw);
			// Note: A + B + 0 + cin = S + ((C << 1) | cin) mod 2^W
			RTLIL::SigSpec c_shift;
			c_shift.append(cin);
			c_shift.append(RTLIL::SigSpec(cw).extract(0, width - 1));
			ops = {RTLIL::SigSpec(sw), c_shift};
			++csa_count_out;
			continue;
		}
		// Standard 3:2 Carry-Save reduction on ops[0..2]
		RTLIL::SigSpec x = ops[0], y = ops[1], z = ops[2];
		ops.erase(ops.begin(), ops.begin() + 3);
		RTLIL::SigBit cin = take_cin();
		RTLIL::Wire *sw = mod->addWire(mod->uniquify(stringf("$phx_csa_sum_%d", id_counter++)), width);
		RTLIL::Wire *cw = mod->addWire(mod->uniquify(stringf("$phx_csa_car_%d", id_counter++)), width);
		RTLIL::Cell *fa_cell = mod->addFa(mod->uniquify(stringf("$phx_csa_fa_%d", id_counter++)), x, y, z, cw, sw);
		import_attribute(fa_cell, mod->twines().add("\\phoenix_csa_kind"),
		                 RTLIL::Const((csa_count_out % 2 == 1) ? "cmpr42_stage" : "fa32"));
		import_attribute(fa_cell, mod->twines().add("\\phoenix_csa_pair_id"), RTLIL::Const(csa_count_out / 2));
		RTLIL::SigSpec c_shift;
		c_shift.append(cin);
		c_shift.append(RTLIL::SigSpec(cw).extract(0, width - 1));
		ops.push_back(RTLIL::SigSpec(sw));
		ops.push_back(c_shift);
		++csa_count_out;
		// If we still have leftover carry-ins and ops dropped to 2, next loop iteration handles them cleanly
	}

	if (ops.size() == 1 && (!dyn_cins.empty() || const_bias > 0)) {
		flush_leftover_cins();
		if (ops.size() >= 3) {
			return emit_csa_sum(mod, ops, {}, {}, width, id_counter, csa_count_out);
		}
	}

	if (ops.size() == 1) return ops[0];
	// Exactly 2 operands left: emit a single final Carry-Propagate Adder ($add)
	RTLIL::Wire *fw = mod->addWire(mod->uniquify(stringf("$phx_csa_out_%d", id_counter++)), width);
	mod->addAdd(mod->uniquify(stringf("$phx_csa_cpa_%d", id_counter++)), ops[0], ops[1], fw, false);
	return RTLIL::SigSpec(fw);
}

// Emit optimal 2-operand or 3+-operand sum (using $sub directly if 1 pos + 1 neg, avoiding $not + $fa)
static RTLIL::SigSpec emit_sum_with_sub_fastpath(RTLIL::Module *mod,
                                                 const std::vector<RTLIL::SigSpec> &pos_in,
                                                 const std::vector<RTLIL::SigSpec> &neg_in,
                                                 const std::vector<RTLIL::SigBit> &extra_cins,
                                                 int width,
                                                 int &id_counter,
                                                 int &csa_count_out) {
	if (pos_in.size() == 1 && neg_in.size() == 1 && extra_cins.empty()) {
		RTLIL::Wire *fw = mod->addWire(mod->uniquify(stringf("$phx_csa_subw_%d", id_counter++)), width);
		mod->addSub(mod->uniquify(stringf("$phx_csa_sub_%d", id_counter++)), pos_in[0], neg_in[0], fw, false);
		return RTLIL::SigSpec(fw);
	}
	return emit_csa_sum(mod, pos_in, neg_in, extra_cins, width, id_counter, csa_count_out);
}

static bool optimize_mux_arith(RTLIL::Module *mod, CsaModuleStats &st, int &id_counter) {
	SigMap sigmap(mod);
	dict<RTLIL::SigSpec, RTLIL::Cell*> y_driver;
	dict<RTLIL::SigBit, int> bit_fanout;
	pool<RTLIL::SigBit> po_bits;
	build_driver_and_fanout(mod, sigmap, y_driver, bit_fanout, po_bits);

	std::vector<RTLIL::Cell*> mux_cells;
	for (auto *c : mod->cells())
		if (is_word_mux(c)) mux_cells.push_back(c);

	for (auto *mux : mux_cells) {
		int W = mux->getPort(ID::Y).size();
		if (W < 2) continue;
		RTLIL::SigSpec sig_a = sigmap(mux->getPort(ID::A)); // S == 0 (false branch)
		RTLIL::SigSpec sig_b = sigmap(mux->getPort(ID::B)); // S == 1 (true branch)
		RTLIL::SigBit sel = sigmap(mux->getPort(ID::S))[0];

		auto ita = y_driver.find(sig_a);
		auto itb = y_driver.find(sig_b);
		if (ita == y_driver.end() || itb == y_driver.end()) continue;
		RTLIL::Cell *ca = ita->second;
		RTLIL::Cell *cb = itb->second;
		if (ca == cb) continue;
		if (!is_arith_chain_safe(ca, W) || !is_arith_chain_safe(cb, W)) continue;
		if (!is_single_fanout_cell(ca, sigmap, bit_fanout, po_bits)) continue;
		if (!is_single_fanout_cell(cb, sigmap, bit_fanout, po_bits)) continue;

		pool<RTLIL::Cell*> vis_a, vis_b;
		std::vector<AddTerm> terms_f, terms_t;
		std::vector<RTLIL::Cell*> abs_a, abs_b;
		collect_terms_rec(sig_a, false, false, W, sigmap, y_driver, bit_fanout, po_bits, true, vis_a, terms_f, abs_a);
		collect_terms_rec(sig_b, false, false, W, sigmap, y_driver, bit_fanout, po_bits, true, vis_b, terms_t, abs_b);

		// Disjointness guard: ensure no cell is shared in both branches (if it were, fanout would be >= 2 anyway)
		bool overlap = false;
		for (auto *x : abs_a) if (vis_b.count(x)) { overlap = true; break; }
		if (overlap) continue;
		if (abs_a.size() + abs_b.size() < 2) continue;

		// Factor common (sig, neg) terms across false (F) and true (T) branches
		std::vector<AddTerm> common;
		std::vector<bool> used_f(terms_f.size(), false);
		std::vector<bool> used_t(terms_t.size(), false);
		for (size_t i = 0; i < terms_f.size(); ++i) {
			for (size_t j = 0; j < terms_t.size(); ++j) {
				if (used_t[j]) continue;
				if (terms_f[i].neg == terms_t[j].neg && terms_f[i].sig == terms_t[j].sig) {
					used_f[i] = true;
					used_t[j] = true;
					common.push_back(terms_f[i]);
					break;
				}
			}
		}

		std::vector<RTLIL::SigSpec> rem_pos_f, rem_pos_t, rem_neg_f, rem_neg_t;
		for (size_t i = 0; i < terms_f.size(); ++i) {
			if (used_f[i]) continue;
			if (terms_f[i].neg) rem_neg_f.push_back(terms_f[i].sig);
			else rem_pos_f.push_back(terms_f[i].sig);
		}
		for (size_t j = 0; j < terms_t.size(); ++j) {
			if (used_t[j]) continue;
			if (terms_t[j].neg) rem_neg_t.push_back(terms_t[j].sig);
			else rem_pos_t.push_back(terms_t[j].sig);
		}

		// Require either a common operand or at least 2 CPA adders that will merge
		int cpas_removed = static_cast<int>(abs_a.size() + abs_b.size());
		if (common.empty() && cpas_removed < 2) continue;

		std::vector<RTLIL::SigSpec> out_pos, out_neg;
		std::vector<RTLIL::SigBit> extra_cins;
		for (const auto &ct : common) {
			if (ct.neg) out_neg.push_back(ct.sig);
			else out_pos.push_back(ct.sig);
		}

		auto emit_mux_pair = [&](const RTLIL::SigSpec &vf, const RTLIL::SigSpec &vt) -> RTLIL::SigSpec {
			if (vf == vt) return vf;
			RTLIL::Wire *mw = mod->addWire(mod->uniquify(stringf("$phx_csa_mx_%d", id_counter++)), W);
			mod->addMux(mod->uniquify(stringf("$phx_csa_mux_%d", id_counter++)), vf, vt, sel, mw);
			return RTLIL::SigSpec(mw);
		};

		// Special clean case: sel ? (a + b) : (a - c) -> a + (sel ? b : ~c) + (~sel)
		if (rem_pos_t.size() == 1 && rem_neg_t.empty() && rem_pos_f.empty() && rem_neg_f.size() == 1) {
			RTLIL::Wire *nw = mod->addWire(mod->uniquify(stringf("$phx_csa_ninv_%d", id_counter++)), W);
			mod->addNot(mod->uniquify(stringf("$phx_csa_nnot_%d", id_counter++)), rem_neg_f[0], nw, false);
			RTLIL::Wire *nsw = mod->addWire(mod->uniquify(stringf("$phx_csa_nsel_%d", id_counter++)), 1);
			mod->addNot(mod->uniquify(stringf("$phx_csa_snot_%d", id_counter++)), sel, nsw, false);
			out_pos.push_back(emit_mux_pair(RTLIL::SigSpec(nw), rem_pos_t[0]));
			extra_cins.push_back(RTLIL::SigBit(nsw));
		} else if (rem_pos_f.size() == 1 && rem_neg_f.empty() && rem_pos_t.empty() && rem_neg_t.size() == 1) {
			RTLIL::Wire *nw = mod->addWire(mod->uniquify(stringf("$phx_csa_ninv_%d", id_counter++)), W);
			mod->addNot(mod->uniquify(stringf("$phx_csa_nnot_%d", id_counter++)), rem_neg_t[0], nw, false);
			out_pos.push_back(emit_mux_pair(rem_pos_f[0], RTLIL::SigSpec(nw)));
			extra_cins.push_back(sel);
		} else {
			size_t npos = std::max(rem_pos_f.size(), rem_pos_t.size());
			for (size_t i = 0; i < npos; ++i) {
				RTLIL::SigSpec vf = i < rem_pos_f.size() ? rem_pos_f[i] : RTLIL::Const(0, W);
				RTLIL::SigSpec vt = i < rem_pos_t.size() ? rem_pos_t[i] : RTLIL::Const(0, W);
				out_pos.push_back(emit_mux_pair(vf, vt));
			}
			size_t nneg = std::max(rem_neg_f.size(), rem_neg_t.size());
			for (size_t i = 0; i < nneg; ++i) {
				RTLIL::SigSpec vf = i < rem_neg_f.size() ? rem_neg_f[i] : RTLIL::Const(0, W);
				RTLIL::SigSpec vt = i < rem_neg_t.size() ? rem_neg_t[i] : RTLIL::Const(0, W);
				out_neg.push_back(emit_mux_pair(vf, vt));
			}
		}

		// Estimate CPA adders after: at most 1 final CPA (0 if <= 1 operand total and no dynamic cin)
		int cpas_after_est = (out_pos.size() + out_neg.size() >= 2 || !extra_cins.empty()) ? 1 : 0;
		if (cpas_after_est >= cpas_removed) continue;

		RTLIL::SigSpec orig_y = mux->getPort(ID::Y);
		RTLIL::SigSpec new_y = emit_sum_with_sub_fastpath(mod, out_pos, out_neg, extra_cins, W, id_counter, st.csa_compressors);
		mod->connect(orig_y, new_y);
		mod->remove(mux);
		for (auto *x : abs_a) mod->remove(x);
		for (auto *x : abs_b) mod->remove(x);
		++st.mux_factored;
		return true;
	}
	return false;
}

static bool optimize_add_chains(RTLIL::Module *mod, CsaModuleStats &st, int &id_counter) {
	SigMap sigmap(mod);
	dict<RTLIL::SigSpec, RTLIL::Cell*> y_driver;
	dict<RTLIL::SigBit, int> bit_fanout;
	pool<RTLIL::SigBit> po_bits;
	build_driver_and_fanout(mod, sigmap, y_driver, bit_fanout, po_bits);

	std::vector<RTLIL::Cell*> add_cells;
	for (auto *c : mod->cells())
		if (is_add_or_sub(c)) add_cells.push_back(c);

	for (auto *root : add_cells) {
		int W = root->getPort(ID::Y).size();
		if (W < 2) continue;
		// Only start at chain roots (either multi-fanout/PO or not feeding another matching-width $add/$sub)
		pool<RTLIL::Cell*> vis;
		std::vector<AddTerm> terms;
		std::vector<RTLIL::Cell*> absorbed;
		vis.insert(root);
		absorbed.push_back(root);
		bool a_sig = is_cell_signed_port(root, ID::A_SIGNED);
		bool b_sig = is_cell_signed_port(root, ID::B_SIGNED);
		bool sub = (root->type == ID($sub));
		collect_terms_rec(root->getPort(ID::A), false, a_sig, W, sigmap, y_driver, bit_fanout, po_bits, true, vis, terms, absorbed);
		collect_terms_rec(root->getPort(ID::B), sub, b_sig, W, sigmap, y_driver, bit_fanout, po_bits, true, vis, terms, absorbed);

		// Need >= 2 CPA adders in the tree (i.e. >= 3-operand sum) to benefit from 3:2 CSA lowering
		if (absorbed.size() < 2) continue;

		std::vector<RTLIL::SigSpec> pos_t, neg_t;
		for (const auto &t : terms) {
			if (t.neg) neg_t.push_back(t.sig);
			else pos_t.push_back(t.sig);
		}
		if (pos_t.size() + neg_t.size() < 3) continue;

		RTLIL::SigSpec orig_y = root->getPort(ID::Y);
		RTLIL::SigSpec new_y = emit_csa_sum(mod, pos_t, neg_t, {}, W, id_counter, st.csa_compressors);
		mod->connect(orig_y, new_y);
		for (auto *x : absorbed) mod->remove(x);
		return true;
	}
	return false;
}

} // namespace

struct PhoenixCsaSharePass : public Pass {
	PhoenixCsaSharePass() : Pass("phoenix_csa_share", "Mux-aware arithmetic sharing and 3:2 Carry-Save Adder (CSA) merger") {}

	void help() override {
		log("\n");
		log("    phoenix_csa_share [-report_json <out.json>]\n");
		log("\n");
		log("Identifies multi-operand $add/$sub chains and $mux-selected arithmetic cones\n");
		log("(e.g. sel ? (a + b + c) : (a + d + e) or (x + y) + (z + w)), factors shared\n");
		log("operands across $mux boundaries, and lowers 3+-operand sums into bit-parallel\n");
		log("3:2 Carry-Save ($fa) compressor vectors plus a single final Carry-Propagate\n");
		log("$add cell.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_CSA_SHARE pass (mux arithmetic sharing + 3:2 CSA merger).\n");

		std::string report_json;
		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
				continue;
			}
			break;
		}
		extra_args(args, argidx, design);

		int tot_cpa_before = 0, tot_cpa_after = 0;
		int tot_mux_factored = 0, tot_csa = 0;
		int tot_cells_before = 0, tot_cells_after = 0;
		std::vector<CsaModuleStats> mod_stats;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			CsaModuleStats st;
			st.name = mod->name.str();
			st.cpa_before = count_cpa_cells(mod);
			st.cells_before = static_cast<int>(mod->cells_size());

			int id_counter = 0;
			// Phase 1: Factor shared operands & pair branch-exclusive operands across $mux
			while (optimize_mux_arith(mod, st, id_counter)) {}
			// Phase 2: Flatten remaining multi-operand $add/$sub chains into 3:2 CSA ($fa) + 1 CPA
			while (optimize_add_chains(mod, st, id_counter)) {}

			st.cpa_after = count_cpa_cells(mod);
			st.cells_after = static_cast<int>(mod->cells_size());
			st.cells_reduced = st.cells_before - st.cells_after;

			if (st.mux_factored > 0 || st.csa_compressors > 0) {
				log("phoenix_csa_share [%s]: cpa %d -> %d, mux_factored=%d, csa_compressors=%d, cells %d -> %d (reduced=%d)\n",
				    st.name.c_str(), st.cpa_before, st.cpa_after,
				    st.mux_factored, st.csa_compressors,
				    st.cells_before, st.cells_after, st.cells_reduced);
			}

			tot_cpa_before += st.cpa_before;
			tot_cpa_after += st.cpa_after;
			tot_mux_factored += st.mux_factored;
			tot_csa += st.csa_compressors;
			tot_cells_before += st.cells_before;
			tot_cells_after += st.cells_after;
			mod_stats.push_back(std::move(st));
		}

		int tot_cells_reduced = tot_cells_before - tot_cells_after;
		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.yosys.csa_share.v1\",\n";
			ofs << "  \"cpa_adders_before\": " << tot_cpa_before << ",\n";
			ofs << "  \"cpa_adders_after\": " << tot_cpa_after << ",\n";
			ofs << "  \"mux_factored\": " << tot_mux_factored << ",\n";
			ofs << "  \"csa_compressors\": " << tot_csa << ",\n";
			ofs << "  \"cells_before\": " << tot_cells_before << ",\n";
			ofs << "  \"cells_after\": " << tot_cells_after << ",\n";
			ofs << "  \"cells_reduced\": " << tot_cells_reduced << ",\n";
			ofs << "  \"modules\": [\n";
			for (size_t i = 0; i < mod_stats.size(); ++i) {
				const auto &m = mod_stats[i];
				ofs << "    {\"name\": \"" << json_escape(m.name)
				    << "\", \"cpa_adders_before\": " << m.cpa_before
				    << ", \"cpa_adders_after\": " << m.cpa_after
				    << ", \"mux_factored\": " << m.mux_factored
				    << ", \"csa_compressors\": " << m.csa_compressors
				    << ", \"cells_reduced\": " << m.cells_reduced << "}"
				    << (i + 1 < mod_stats.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}
	}
} PhoenixCsaSharePass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
