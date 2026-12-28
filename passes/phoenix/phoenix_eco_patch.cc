/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Pass: phoenix_eco_patch -golden_impl <mapped_old.v> -revised_rtl <rev.v>
 *                          -liberty <lib> [-use_spare_ga]
 *                          [-manifest_json <out.json>] [-patched_verilog <out.v>]
 *
 *  Performs exact per-cone SAT-based diffing (ezSAT + SatGen) between a mapped
 *  golden gate-level netlist and revised RTL, isolates strictly modified output
 *  and flip-flop D cones while preserving untouched instance names and nets,
 *  maps minimal patch cones onto real Liberty Gate-Array / spare ECO cells
 *  (G* on mock55/28, GA* on mock16/12/7, gt3_6t_ga* on mock3), emits a
 *  `yosys-asic-change-v1` manifest, writes patched Verilog, and places the
 *  patched module into the active design for formal equivalence signoff.
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/techmap/libparse.h"
#include "kernel/gzip.h"
#include "kernel/satgen.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// ---------------------------------------------------------------------------
// Liberty Boolean Expression Parser & Evaluator (handles ! ~ ' & * + | ^)
// ---------------------------------------------------------------------------

struct BoolExpr {
	enum Kind { CONST, VAR, NOT, AND, OR, XOR };
	Kind kind = CONST;
	bool cval = false;
	std::string var;
	std::vector<std::unique_ptr<BoolExpr>> ch;

	static std::unique_ptr<BoolExpr> mk_const(bool v) {
		auto e = std::make_unique<BoolExpr>();
		e->kind = CONST; e->cval = v; return e;
	}
	static std::unique_ptr<BoolExpr> mk_var(const std::string &v) {
		auto e = std::make_unique<BoolExpr>();
		e->kind = VAR; e->var = v; return e;
	}
	static std::unique_ptr<BoolExpr> mk_not(std::unique_ptr<BoolExpr> a) {
		auto e = std::make_unique<BoolExpr>();
		e->kind = NOT; e->ch.push_back(std::move(a)); return e;
	}
	static std::unique_ptr<BoolExpr> mk_bin(Kind k, std::unique_ptr<BoolExpr> a, std::unique_ptr<BoolExpr> b) {
		auto e = std::make_unique<BoolExpr>();
		e->kind = k; e->ch.push_back(std::move(a)); e->ch.push_back(std::move(b)); return e;
	}

	bool eval(const std::map<std::string, bool> &env) const {
		switch (kind) {
		case CONST: return cval;
		case VAR: {
			auto it = env.find(var);
			return it != env.end() ? it->second : false;
		}
		case NOT: return !ch[0]->eval(env);
		case AND: return ch[0]->eval(env) && ch[1]->eval(env);
		case OR:  return ch[0]->eval(env) || ch[1]->eval(env);
		case XOR: return ch[0]->eval(env) != ch[1]->eval(env);
		}
		return false;
	}

	RTLIL::SigBit emit_gates(RTLIL::Module *m, const dict<std::string, RTLIL::SigBit> &pin_map) const {
		switch (kind) {
		case CONST: return cval ? RTLIL::S1 : RTLIL::S0;
		case VAR: {
			auto it = pin_map.find(var);
			return it != pin_map.end() ? it->second : RTLIL::S0;
		}
		case NOT: {
			RTLIL::SigBit a = ch[0]->emit_gates(m, pin_map);
			if (a == RTLIL::S0) return RTLIL::S1;
			if (a == RTLIL::S1) return RTLIL::S0;
			RTLIL::Wire *w = m->addWire(NEW_ID, 1);
			m->addNotGate(NEW_ID, a, w);
			return RTLIL::SigBit(w);
		}
		case AND: {
			RTLIL::SigBit a = ch[0]->emit_gates(m, pin_map);
			RTLIL::SigBit b = ch[1]->emit_gates(m, pin_map);
			if (a == RTLIL::S0 || b == RTLIL::S0) return RTLIL::S0;
			if (a == RTLIL::S1) return b;
			if (b == RTLIL::S1) return a;
			RTLIL::Wire *w = m->addWire(NEW_ID, 1);
			m->addAndGate(NEW_ID, a, b, w);
			return RTLIL::SigBit(w);
		}
		case OR: {
			RTLIL::SigBit a = ch[0]->emit_gates(m, pin_map);
			RTLIL::SigBit b = ch[1]->emit_gates(m, pin_map);
			if (a == RTLIL::S1 || b == RTLIL::S1) return RTLIL::S1;
			if (a == RTLIL::S0) return b;
			if (b == RTLIL::S0) return a;
			RTLIL::Wire *w = m->addWire(NEW_ID, 1);
			m->addOrGate(NEW_ID, a, b, w);
			return RTLIL::SigBit(w);
		}
		case XOR: {
			RTLIL::SigBit a = ch[0]->emit_gates(m, pin_map);
			RTLIL::SigBit b = ch[1]->emit_gates(m, pin_map);
			if (a == RTLIL::S0) return b;
			if (b == RTLIL::S0) return a;
			RTLIL::Wire *w = m->addWire(NEW_ID, 1);
			m->addXorGate(NEW_ID, a, b, w);
			return RTLIL::SigBit(w);
		}
		}
		return RTLIL::S0;
	}
};

struct ExprParser {
	const std::string &s;
	size_t pos = 0;

	void skip_ws() {
		while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
	}
	char peek() { skip_ws(); return pos < s.size() ? s[pos] : '\0'; }
	static bool is_ident_char(char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '[' || c == ']';
	}

	std::unique_ptr<BoolExpr> parse_or() {
		auto lhs = parse_xor();
		while (peek() == '+' || peek() == '|') {
			++pos;
			auto rhs = parse_xor();
			lhs = BoolExpr::mk_bin(BoolExpr::OR, std::move(lhs), std::move(rhs));
		}
		return lhs;
	}
	std::unique_ptr<BoolExpr> parse_xor() {
		auto lhs = parse_and();
		while (peek() == '^') {
			++pos;
			auto rhs = parse_and();
			lhs = BoolExpr::mk_bin(BoolExpr::XOR, std::move(lhs), std::move(rhs));
		}
		return lhs;
	}
	std::unique_ptr<BoolExpr> parse_and() {
		auto lhs = parse_unary();
		while (true) {
			char c = peek();
			if (c == '&' || c == '*') {
				++pos;
				auto rhs = parse_unary();
				lhs = BoolExpr::mk_bin(BoolExpr::AND, std::move(lhs), std::move(rhs));
			} else if (c == '(' || c == '!' || c == '~' || is_ident_char(c)) {
				// Implicit AND
				auto rhs = parse_unary();
				lhs = BoolExpr::mk_bin(BoolExpr::AND, std::move(lhs), std::move(rhs));
			} else {
				break;
			}
		}
		return lhs;
	}
	std::unique_ptr<BoolExpr> parse_unary() {
		char c = peek();
		if (c == '!' || c == '~') {
			++pos;
			return BoolExpr::mk_not(parse_unary());
		}
		auto base = parse_primary();
		while (peek() == '\'') {
			++pos;
			base = BoolExpr::mk_not(std::move(base));
		}
		return base;
	}
	std::unique_ptr<BoolExpr> parse_primary() {
		char c = peek();
		if (c == '(') {
			++pos;
			auto inner = parse_or();
			if (peek() == ')') ++pos;
			return inner;
		}
		if (c == '0' && (pos + 1 >= s.size() || !is_ident_char(s[pos + 1]))) {
			++pos; return BoolExpr::mk_const(false);
		}
		if (c == '1' && (pos + 1 >= s.size() || !is_ident_char(s[pos + 1]))) {
			++pos; return BoolExpr::mk_const(true);
		}
		size_t start = pos;
		while (pos < s.size() && is_ident_char(s[pos])) ++pos;
		std::string name = s.substr(start, pos - start);
		if (name.empty()) return BoolExpr::mk_const(false);
		return BoolExpr::mk_var(name);
	}
};

std::unique_ptr<BoolExpr> parse_bool_expr(const std::string &raw) {
	ExprParser p{raw, 0};
	auto e = p.parse_or();
	return e ? std::move(e) : BoolExpr::mk_const(false);
}

// ---------------------------------------------------------------------------
// Liberty Cell & Spare Gate-Array Basis
// ---------------------------------------------------------------------------

struct EcoLibCell {
	std::string name;
	bool is_seq = false;
	bool dont_use = false;
	bool is_spare_ga = false;
	double area = 1.0;
	double drive = 1.0;
	std::vector<std::string> inputs;
	std::vector<std::string> outputs;
	dict<std::string, std::string> out_fn;
	// If single-output comb cell, parsed function expression
	std::string main_out;
	std::unique_ptr<BoolExpr> expr;
};

struct GateChoice {
	const EcoLibCell *cell = nullptr;
	std::string p_a, p_b, p_s, p_y;
};

struct EcoBasis {
	GateChoice inv, buf, and2, or2, nand2, nor2, xor2, xnor2, mux2;
};

static bool detect_spare_ga(const std::string &cname) {
	if (cname.empty()) return false;
	// mock3: gt3_6t_ga* (skip fill)
	if (cname.starts_with("gt3_6t_ga")) return cname.find("fill") == std::string::npos;
	// mock16/12/7: GA* (skip GAFILL*)
	if (cname.starts_with("GA")) return cname.find("FILL") == std::string::npos;
	// mock55/28: G* followed by uppercase letter (e.g. GINV, GBUF, GAND2, GOR2, GNAND2, GNOR2, GXOR2, GXNOR2, GMX2, GAOI21, GOAI21, GDFF*)
	if (cname.size() >= 3 && cname[0] == 'G' && std::isupper(static_cast<unsigned char>(cname[1]))) {
		if (cname.find("FILL") != std::string::npos || cname.find("TIE") != std::string::npos) return false;
		return true;
	}
	return false;
}

static double eco_parse_drive(const std::string &name) {
	double best = 1.0;
	for (size_t i = 0; i + 1 < name.size(); ++i) {
		if ((name[i] == 'X' || name[i] == 'x') && std::isdigit(static_cast<unsigned char>(name[i + 1]))) {
			size_t j = i + 1;
			std::string num;
			while (j < name.size() && (std::isdigit(static_cast<unsigned char>(name[j])) || name[j] == 'p')) {
				num.push_back(name[j] == 'p' ? '.' : name[j]);
				++j;
			}
			best = std::max(0.25, std::atof(num.c_str()));
		}
	}
	return best;
}

struct EcoLiberty {
	dict<std::string, std::unique_ptr<EcoLibCell>> cells;
	EcoBasis ga_basis;
	EcoBasis std_basis;
};

EcoLiberty load_eco_liberty(const std::string &path) {
	EcoLiberty elib;
	std::istream *ifs = uncompressed(path);
	if (!ifs) log_error("phoenix_eco_patch: cannot open liberty '%s'.\n", path.c_str());
	LibertyParser parser(*ifs, path, LibertyFilter::all());
	delete ifs;
	if (!parser.ast || parser.ast->id != "library") return elib;

	auto consider_choice = [](GateChoice &slot, const EcoLibCell *c,
	                          const std::string &pa, const std::string &pb, const std::string &ps, const std::string &py) {
		if (!slot.cell || c->drive < slot.cell->drive - 1e-6 ||
		    (std::abs(c->drive - slot.cell->drive) < 1e-6 && c->area < slot.cell->area)) {
			slot = {c, pa, pb, ps, py};
		}
	};

	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id != "cell" || ch->args.empty()) continue;
		auto info = std::make_unique<EcoLibCell>();
		info->name = ch->args[0];
		info->drive = eco_parse_drive(info->name);
		info->is_spare_ga = detect_spare_ga(info->name);

		for (const LibertyAst *cc : ch->children) {
			if (cc->id == "area" && !cc->value.empty()) info->area = std::max(0.01, std::atof(cc->value.c_str()));
			else if (cc->id == "dont_use" && (cc->value == "true" || cc->value == "1")) info->dont_use = true;
			else if (cc->id == "ff" || cc->id == "latch") info->is_seq = true;
			else if (cc->id == "pin" && !cc->args.empty()) {
				std::string pname = cc->args[0], dir, fn;
				for (const LibertyAst *pc : cc->children) {
					if (pc->id == "direction") dir = pc->value;
					else if (pc->id == "function") fn = pc->value;
				}
				if (dir == "input") info->inputs.push_back(pname);
				else if (dir == "output") {
					info->outputs.push_back(pname);
					if (!fn.empty()) info->out_fn[pname] = fn;
				}
			}
		}

		// Parse combinational output function
		if (!info->is_seq && info->outputs.size() == 1 && info->out_fn.count(info->outputs[0])) {
			info->main_out = info->outputs[0];
			info->expr = parse_bool_expr(info->out_fn.at(info->main_out));
		}

		const EcoLibCell *cptr = info.get();
		if (elib.cells.count(cptr->name)) continue;

		// Classify canonical truth table for both spare GA basis (including dont_use!) and std basis
		if (!cptr->is_seq && cptr->expr && !cptr->main_out.empty()) {
			auto match_basis = [&](EcoBasis &basis) {
				size_t nin = cptr->inputs.size();
				if (nin == 1) {
					std::string a = cptr->inputs[0];
					bool v0 = cptr->expr->eval({{a, false}});
					bool v1 = cptr->expr->eval({{a, true}});
					if (v0 && !v1) consider_choice(basis.inv, cptr, a, "", "", cptr->main_out);
					else if (!v0 && v1) consider_choice(basis.buf, cptr, a, "", "", cptr->main_out);
				} else if (nin == 2) {
					std::string a = cptr->inputs[0], b = cptr->inputs[1];
					int tt = 0;
					for (int m = 0; m < 4; ++m) {
						bool va = (m & 1) != 0, vb = (m & 2) != 0;
						if (cptr->expr->eval({{a, va}, {b, vb}})) tt |= (1 << m);
					}
					if (tt == 0x8) consider_choice(basis.and2, cptr, a, b, "", cptr->main_out);
					else if (tt == 0xE) consider_choice(basis.or2, cptr, a, b, "", cptr->main_out);
					else if (tt == 0x7) consider_choice(basis.nand2, cptr, a, b, "", cptr->main_out);
					else if (tt == 0x1) consider_choice(basis.nor2, cptr, a, b, "", cptr->main_out);
					else if (tt == 0x6) consider_choice(basis.xor2, cptr, a, b, "", cptr->main_out);
					else if (tt == 0x9) consider_choice(basis.xnor2, cptr, a, b, "", cptr->main_out);
				} else if (nin == 3) {
					// Check all 6 permutations for exact MUX(A, B, S) = (A & ~S) | (B & S)
					for (int si = 0; si < 3; ++si) {
						int ai = (si + 1) % 3, bi = (si + 2) % 3;
						std::string ps = cptr->inputs[si], pa = cptr->inputs[ai], pb = cptr->inputs[bi];
						bool is_mux = true;
						for (int m = 0; m < 8; ++m) {
							bool va = (m & 1) != 0, vb = (m & 2) != 0, vs = (m & 4) != 0;
							bool got = cptr->expr->eval({{pa, va}, {pb, vb}, {ps, vs}});
							bool exp = vs ? vb : va;
							if (got != exp) { is_mux = false; break; }
						}
						if (is_mux) {
							consider_choice(basis.mux2, cptr, pa, pb, ps, cptr->main_out);
							break;
						}
					}
				}
			};
			if (cptr->is_spare_ga) match_basis(elib.ga_basis);
			else if (!cptr->dont_use) match_basis(elib.std_basis);
		}
		elib.cells[info->name] = std::move(info);
	}
	return elib;
}

static std::string unescape_name(std::string s) {
	if (!s.empty() && s[0] == '\\') return s.substr(1);
	return s;
}

// ---------------------------------------------------------------------------
// Cone Extraction & SAT Equivalence Check
// ---------------------------------------------------------------------------

struct BitKey {
	std::string wire;
	int offset;
	bool operator<(const BitKey &o) const {
		if (wire != o.wire) return wire < o.wire;
		return offset < o.offset;
	}
	bool operator==(const BitKey &o) const { return wire == o.wire && offset == o.offset; }
};

struct EndpointInfo {
	BitKey key;
	bool is_po = false;
	RTLIL::SigBit old_sig; // PO sig or FF D sig in old_mod
	RTLIL::SigBit rev_sig; // PO sig or FF D sig in rev_mod
	RTLIL::Cell *old_ff = nullptr;
	RTLIL::IdString old_ff_port;
	int old_ff_bit = 0;
};

// Check whether two combinational cones (root_a in mod_a, root_b in mod_b) are functionally equivalent
// treating all PIs and FF Q output bits (matched by BitKey) as shared symbolic primary inputs.
bool cones_equivalent_sat(RTLIL::Module *mod_a, RTLIL::SigBit root_a, const pool<RTLIL::SigBit> &cut_a,
                          RTLIL::Module *mod_b, RTLIL::SigBit root_b, const pool<RTLIL::SigBit> &cut_b) {
	SigMap sm_a(mod_a), sm_b(mod_b);
	root_a = sm_a(root_a);
	root_b = sm_b(root_b);

	auto build_drv = [](RTLIL::Module *m, const SigMap &sm) {
		dict<RTLIL::SigBit, RTLIL::Cell*> drv;
		for (auto *c : m->cells()) {
			if (is_ff_cell(c)) continue;
			for (const auto &conn : c->connections()) {
				if (c->output(conn.first)) {
					for (auto b : sm(conn.second)) if (b.wire) drv[b] = c;
				}
			}
		}
		return drv;
	};
	auto drv_a = build_drv(mod_a, sm_a);
	auto drv_b = build_drv(mod_b, sm_b);

	auto collect_cone = [](RTLIL::SigBit root, const SigMap &sm,
	                       const dict<RTLIL::SigBit, RTLIL::Cell*> &drv,
	                       const pool<RTLIL::SigBit> &cut,
	                       std::vector<RTLIL::Cell*> &cells_out,
	                       pool<RTLIL::SigBit> &leaves_out) {
		pool<RTLIL::SigBit> seen_b;
		pool<RTLIL::Cell*> seen_c;
		std::queue<RTLIL::SigBit> q;
		q.push(root);
		seen_b.insert(root);
		while (!q.empty()) {
			RTLIL::SigBit b = q.front(); q.pop();
			if (!b.wire) continue;
			if (cut.count(b) || !drv.count(b)) {
				leaves_out.insert(b);
				continue;
			}
			RTLIL::Cell *c = drv.at(b);
			if (seen_c.count(c)) continue;
			seen_c.insert(c);
			cells_out.push_back(c);
			for (const auto &conn : c->connections()) {
				if (c->input(conn.first)) {
					for (auto ib : sm(conn.second)) {
						if (ib.wire && !seen_b.count(ib)) {
							seen_b.insert(ib);
							q.push(ib);
						}
					}
				}
			}
		}
	};

	std::vector<RTLIL::Cell*> ca, cb;
	pool<RTLIL::SigBit> la, lb;
	collect_cone(root_a, sm_a, drv_a, cut_a, ca, la);
	collect_cone(root_b, sm_b, drv_b, cut_b, cb, lb);

	// Fast constant check
	if (!root_a.wire && !root_b.wire) return root_a.data == root_b.data;

	ezSatPtr ez;
	SatGen sg_a(ez.get(), &sm_a, "A:");
	SatGen sg_b(ez.get(), &sm_b, "B:");
	sg_a.model_undef = false;
	sg_b.model_undef = false;

	for (auto *c : ca) {
		if (!sg_a.importCell(c)) return false;
	}
	for (auto *c : cb) {
		if (!sg_b.importCell(c)) return false;
	}

	// Bind matching leaf BitKeys between A and B
	std::map<BitKey, RTLIL::SigBit> map_la, map_lb;
	for (auto b : la) map_la[{unescape_name(b.wire->name.str()), b.offset}] = b;
	for (auto b : lb) map_lb[{unescape_name(b.wire->name.str()), b.offset}] = b;

	for (const auto &kv : map_la) {
		auto it = map_lb.find(kv.first);
		if (it != map_lb.end()) {
			int lit_a = sg_a.importSigBit(kv.second);
			int lit_b = sg_b.importSigBit(it->second);
			ez->assume(ez->IFF(lit_a, lit_b));
		}
	}

	int out_a = sg_a.importSigBit(root_a);
	int out_b = sg_b.importSigBit(root_b);
	int diff = ez->XOR(out_a, out_b);
	bool is_sat = ez->solve(diff);
	return !is_sat;
}

struct PhoenixEcoPatchPass : public Pass {
	PhoenixEcoPatchPass() : Pass("phoenix_eco_patch", "cone-diff spare-cell Gate-Array ECO patching with yosys-asic-change-v1 manifest") {}

	void help() override {
		log("\n");
		log("    phoenix_eco_patch -golden_impl <mapped_old.v> -revised_rtl <rev.v>\n");
		log("                      -liberty <lib> [-use_spare_ga]\n");
		log("                      [-manifest_json <out.json>] [-patched_verilog <out.v>]\n");
		log("\n");
		log("Compute exact per-cone SAT diff between a mapped golden netlist and revised RTL,\n");
		log("preserve untouched instances verbatim, synthesize minimal patch cones mapped onto\n");
		log("real spare Gate-Array cells (G* on mock55/28, GA* on mock16/12/7, gt3_6t_ga* on\n");
		log("mock3), emit yosys-asic-change-v1 manifest JSON, and write patched Verilog.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_ECO_PATCH pass (cone-diff + spare GA ECO).\n");

		std::string golden_impl, revised_rtl, lib_path, manifest_json, patched_v;
		bool use_spare_ga = false;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-golden_impl" && argidx + 1 < args.size()) { golden_impl = args[++argidx]; continue; }
			if (args[argidx] == "-revised_rtl" && argidx + 1 < args.size()) { revised_rtl = args[++argidx]; continue; }
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) { lib_path = args[++argidx]; continue; }
			if (args[argidx] == "-use_spare_ga") { use_spare_ga = true; continue; }
			if (args[argidx] == "-manifest_json" && argidx + 1 < args.size()) { manifest_json = args[++argidx]; continue; }
			if (args[argidx] == "-patched_verilog" && argidx + 1 < args.size()) { patched_v = args[++argidx]; continue; }
			break;
		}
		extra_args(args, argidx, design);

		if (golden_impl.empty() || revised_rtl.empty() || lib_path.empty())
			log_cmd_error("phoenix_eco_patch requires -golden_impl, -revised_rtl, and -liberty.\n");

		EcoLiberty elib = load_eco_liberty(lib_path);
		const EcoBasis &basis = use_spare_ga ? elib.ga_basis : elib.std_basis;
		if (!basis.inv.cell || (!basis.nand2.cell && !basis.and2.cell) || (!basis.nor2.cell && !basis.or2.cell)) {
			log_error("phoenix_eco_patch: Liberty '%s' lacks functionally complete %s basis.\n",
			          lib_path.c_str(), use_spare_ga ? "spare GA" : "standard");
		}

		// Load golden mapped netlist into old_d
		RTLIL::Design old_d;
		Pass::call(&old_d, "read_verilog " + golden_impl);
		Pass::call(&old_d, "hierarchy -auto-top");
		Pass::call(&old_d, "proc");
		Pass::call(&old_d, "opt_clean");
		RTLIL::Module *old_mod = old_d.top_module();
		if (!old_mod) log_error("phoenix_eco_patch: no top module in '%s'.\n", golden_impl.c_str());

		// Load revised RTL into rev_d and lower to internal gates
		RTLIL::Design rev_d;
		Pass::call(&rev_d, "read_verilog " + revised_rtl);
		Pass::call(&rev_d, "hierarchy -auto-top");
		Pass::call(&rev_d, "proc");
		Pass::call(&rev_d, "techmap");
		Pass::call(&rev_d, "opt -fast");
		RTLIL::Module *rev_mod = rev_d.top_module();
		if (!rev_mod) log_error("phoenix_eco_patch: no top module in '%s'.\n", revised_rtl.c_str());

		// Build functional simulation clone `old_sim` of `old_mod` using Liberty functions
		RTLIL::Design sim_d;
		RTLIL::Module *old_sim = old_mod->clone(&sim_d);
		std::vector<RTLIL::Cell*> lib_comb_to_expand;
		for (auto *c : old_sim->cells()) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (it != elib.cells.end() && !it->second->is_seq && it->second->expr) {
				lib_comb_to_expand.push_back(c);
			}
		}
		for (auto *c : lib_comb_to_expand) {
			const auto &ci = *elib.cells.at(unescape_name(c->type.str()));
			dict<std::string, RTLIL::SigBit> pmap;
			for (const auto &ip : ci.inputs) {
				RTLIL::IdString pid = old_sim->twines().add("\\" + ip);
				if (c->hasPort(pid)) pmap[ip] = c->getPort(pid)[0];
			}
			RTLIL::SigBit y_drv = ci.expr->emit_gates(old_sim, pmap);
			RTLIL::IdString op = old_sim->twines().add("\\" + ci.main_out);
			if (c->hasPort(op)) old_sim->connect(c->getPort(op)[0], y_drv);
			old_sim->remove(c);
		}

		// Collect cutpoints (PIs and FF Q bits) in old_sim and rev_mod
		SigMap sm_sim(old_sim), sm_rev(rev_mod);
		pool<RTLIL::SigBit> cut_sim, cut_rev;
		std::map<BitKey, std::pair<RTLIL::Cell*, RTLIL::SigBit>> old_ff_by_q;
		std::map<BitKey, RTLIL::SigBit> rev_ff_d_by_q;

		for (auto *w : old_sim->wires()) {
			if (w->port_input) {
				for (auto b : sm_sim(RTLIL::SigSpec(w))) if (b.wire) cut_sim.insert(b);
			}
		}
		for (auto *w : rev_mod->wires()) {
			if (w->port_input) {
				for (auto b : sm_rev(RTLIL::SigSpec(w))) if (b.wire) cut_rev.insert(b);
			}
		}

		// Map FF Q->D in old_mod / old_sim using Liberty ff pins if available
		auto get_ff_dq = [&](RTLIL::Cell *c, std::vector<std::pair<RTLIL::IdString, RTLIL::IdString>> &pairs,
		                     std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> &bits) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (it != elib.cells.end() && it->second->is_seq) {
				for (const auto &cc : c->connections()) {
					std::string pn = c->module->twines().unescaped_str(cc.first);
					if (pn == "D" || (pn.size() >= 2 && pn[0] == 'D' && std::isdigit(static_cast<unsigned char>(pn[1])))) {
						std::string qp = "Q" + pn.substr(1);
						RTLIL::IdString qid = c->module->twines().add("\\" + qp);
						if (c->hasPort(qid)) {
							pairs.push_back({cc.first, qid});
							bits.push_back({c->getPort(cc.first)[0], c->getPort(qid)[0]});
						}
					}
				}
			} else if (is_ff_cell(c) && c->hasPort(ID::D) && c->hasPort(ID::Q)) {
				RTLIL::SigSpec ds = c->getPort(ID::D), qs = c->getPort(ID::Q);
				for (int i = 0; i < GetSize(qs); ++i) {
					pairs.push_back({ID::D, ID::Q});
					bits.push_back({ds[i], qs[i]});
				}
			}
		};

		for (auto *c : old_mod->cells()) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (!(it != elib.cells.end() && it->second->is_seq) && !is_ff_cell(c)) continue;
			std::vector<std::pair<RTLIL::IdString, RTLIL::IdString>> pairs;
			std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> bits;
			get_ff_dq(c, pairs, bits);
			for (size_t i = 0; i < bits.size(); ++i) {
				RTLIL::SigBit qb = bits[i].second;
				if (qb.wire) {
					old_ff_by_q[{unescape_name(qb.wire->name.str()), qb.offset}] = {c, bits[i].first};
				}
			}
		}
		for (auto *c : old_sim->cells()) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (!(it != elib.cells.end() && it->second->is_seq) && !is_ff_cell(c)) continue;
			std::vector<std::pair<RTLIL::IdString, RTLIL::IdString>> pairs;
			std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> bits;
			get_ff_dq(c, pairs, bits);
			for (const auto &pr : bits) {
				if (pr.second.wire) cut_sim.insert(sm_sim(pr.second));
			}
		}
		for (auto *c : rev_mod->cells()) {
			if (!is_ff_cell(c) || !c->hasPort(ID::D) || !c->hasPort(ID::Q)) continue;
			RTLIL::SigSpec ds = c->getPort(ID::D), qs = c->getPort(ID::Q);
			for (int i = 0; i < GetSize(qs); ++i) {
				RTLIL::SigBit qb = qs[i];
				if (qb.wire) {
					rev_ff_d_by_q[{unescape_name(qb.wire->name.str()), qb.offset}] = ds[i];
					cut_rev.insert(sm_rev(qb));
				}
			}
		}

		// Build list of endpoints (PO bits + FF D bits matched by Q wire name)
		std::vector<EndpointInfo> endpoints;
		for (auto *w : old_mod->wires()) {
			if (!w->port_output) continue;
			RTLIL::Wire *rw = rev_mod->wire(rev_mod->twines().copy_from(old_d.twines(), w->name));
			if (!rw || rw->width != w->width) continue;
			for (int i = 0; i < w->width; ++i) {
				BitKey k{unescape_name(w->name.str()), i};
				EndpointInfo ep;
				ep.key = k;
				ep.is_po = true;
				ep.old_sig = RTLIL::SigBit(w, i);
				ep.rev_sig = RTLIL::SigBit(rw, i);
				endpoints.push_back(ep);
			}
		}
		for (auto *c : old_mod->cells()) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (!(it != elib.cells.end() && it->second->is_seq) && !is_ff_cell(c)) continue;
			std::vector<std::pair<RTLIL::IdString, RTLIL::IdString>> pairs;
			std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> bits;
			get_ff_dq(c, pairs, bits);
			for (size_t i = 0; i < bits.size(); ++i) {
				RTLIL::SigBit qb = bits[i].second;
				if (!qb.wire) continue;
				BitKey k{unescape_name(qb.wire->name.str()), qb.offset};
				if (!rev_ff_d_by_q.count(k)) continue;
				EndpointInfo ep;
				ep.key = k;
				ep.is_po = false;
				ep.old_sig = bits[i].first;
				ep.rev_sig = rev_ff_d_by_q.at(k);
				ep.old_ff = c;
				ep.old_ff_port = pairs[i].first;
				ep.old_ff_bit = (is_ff_cell(c) ? static_cast<int>(i) : 0);
				endpoints.push_back(ep);
			}
		}

		// Diff every endpoint via ezSAT!
		std::vector<EndpointInfo> untouched_eps, modified_eps;
		for (const auto &ep : endpoints) {
			RTLIL::SigBit sim_root = ep.old_sig;
			if (ep.old_sig.wire) {
				RTLIL::Wire *sw = old_sim->wire(old_sim->twines().copy_from(old_d.twines(), ep.old_sig.wire->name));
				if (!sw) { modified_eps.push_back(ep); continue; }
				sim_root = RTLIL::SigBit(sw, ep.old_sig.offset);
			}
			bool same = cones_equivalent_sat(old_sim, sim_root, cut_sim, rev_mod, ep.rev_sig, cut_rev);
			if (same) untouched_eps.push_back(ep);
			else modified_eps.push_back(ep);
		}

		// Clone old_mod -> patch_mod directly into active `design` (with safe TwinePool copy)
		RTLIL::IdString target_mod_id = design->twines().copy_from(old_d.twines(), old_mod->name);
		if (design->module(target_mod_id) != nullptr) {
			design->remove(design->module(target_mod_id));
		}
		RTLIL::Module *patch_mod = old_mod->clone(design, target_mod_id);
		size_t total_orig_instances = patch_mod->cells().size();

		// Liberty-aware pin direction helpers (mapped Liberty cells aren't loaded as blackboxes in old_d)
		auto is_pin_out = [&](const RTLIL::Cell *c, RTLIL::IdString pid) -> bool {
			if (c->output(pid)) return true;
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (it != elib.cells.end()) {
				std::string pn = c->module->twines().unescaped_str(pid);
				for (const auto &op : it->second->outputs) if (op == pn) return true;
			}
			return false;
		};
		auto is_pin_in = [&](const RTLIL::Cell *c, RTLIL::IdString pid) -> bool {
			if (c->input(pid)) return true;
			auto it = elib.cells.find(unescape_name(c->type.str()));
			if (it != elib.cells.end()) {
				std::string pn = c->module->twines().unescaped_str(pid);
				for (const auto &ip : it->second->inputs) if (ip == pn) return true;
			}
			return false;
		};

		// Find original cells in patch_mod that are in the transitive fanin of any UNTOUCHED endpoint
		SigMap sm_p(patch_mod);
		dict<RTLIL::SigBit, RTLIL::Cell*> p_drv;
		pool<RTLIL::Cell*> keep_cells;
		for (auto *c : patch_mod->cells()) {
			auto it = elib.cells.find(unescape_name(c->type.str()));
			bool is_s = (it != elib.cells.end() && it->second->is_seq) || is_ff_cell(c);
			if (is_s) {
				keep_cells.insert(c);
				continue;
			}
			for (const auto &conn : c->connections()) {
				if (is_pin_out(c, conn.first)) {
					for (auto b : sm_p(conn.second)) if (b.wire) p_drv[b] = c;
				}
			}
		}
		for (const auto &ep : untouched_eps) {
			RTLIL::Wire *pw = ep.old_sig.wire ? patch_mod->wire(patch_mod->twines().copy_from(old_d.twines(), ep.old_sig.wire->name)) : nullptr;
			if (!pw) continue;
			std::queue<RTLIL::SigBit> q;
			pool<RTLIL::SigBit> seen;
			RTLIL::SigBit start = sm_p(RTLIL::SigBit(pw, ep.old_sig.offset));
			q.push(start); seen.insert(start);
			while (!q.empty()) {
				RTLIL::SigBit b = q.front(); q.pop();
				if (!p_drv.count(b)) continue;
				RTLIL::Cell *c = p_drv.at(b);
				if (keep_cells.count(c)) continue;
				keep_cells.insert(c);
				for (const auto &conn : c->connections()) {
					if (is_pin_in(c, conn.first)) {
						for (auto ib : sm_p(conn.second)) {
							if (ib.wire && !seen.count(ib)) { seen.insert(ib); q.push(ib); }
						}
					}
				}
			}
		}

		// Record original names of keep_cells (all cells not removed and not modified)
		int eco_cell_id = 0, eco_net_id = 0, rewired_pins = 0;
		std::map<std::string, int> ga_used_counts;

		auto mk_eco_wire = [&]() -> RTLIL::SigBit {
			RTLIL::Wire *w = patch_mod->addWire(patch_mod->twines().add(stringf("\\phx_eco_net_%d", eco_net_id++)), 1);
			return RTLIL::SigBit(w, 0);
		};
		auto emit_mapped_gate = [&](const GateChoice &gc, RTLIL::SigBit a, RTLIL::SigBit b, RTLIL::SigBit s) -> RTLIL::SigBit {
			RTLIL::SigBit y = mk_eco_wire();
			std::string inst_prefix = use_spare_ga ? "\\phx_eco_ga_" : "\\phx_eco_cell_";
			RTLIL::Cell *c = patch_mod->addCell(patch_mod->twines().add(stringf("%s%d", inst_prefix.c_str(), eco_cell_id++)),
			                                    patch_mod->twines().add("\\" + gc.cell->name));
			if (!gc.p_a.empty()) c->setPort(patch_mod->twines().add("\\" + gc.p_a), a);
			if (!gc.p_b.empty()) c->setPort(patch_mod->twines().add("\\" + gc.p_b), b);
			if (!gc.p_s.empty()) c->setPort(patch_mod->twines().add("\\" + gc.p_s), s);
			c->setPort(patch_mod->twines().add("\\" + gc.p_y), y);
			ga_used_counts[gc.cell->name]++;
			return y;
		};

		// Functionally complete mappers using `basis`
		std::function<RTLIL::SigBit(RTLIL::SigBit)> m_inv;
		std::function<RTLIL::SigBit(RTLIL::SigBit, RTLIL::SigBit)> m_and, m_or, m_nand, m_nor, m_xor, m_xnor;
		std::function<RTLIL::SigBit(RTLIL::SigBit, RTLIL::SigBit, RTLIL::SigBit)> m_mux;

		m_inv = [&](RTLIL::SigBit a) -> RTLIL::SigBit {
			if (a == RTLIL::S0) return RTLIL::S1;
			if (a == RTLIL::S1) return RTLIL::S0;
			return emit_mapped_gate(basis.inv, a, RTLIL::S0, RTLIL::S0);
		};
		m_nand = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (basis.nand2.cell) return emit_mapped_gate(basis.nand2, a, b, RTLIL::S0);
			return m_inv(emit_mapped_gate(basis.and2, a, b, RTLIL::S0));
		};
		m_nor = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (basis.nor2.cell) return emit_mapped_gate(basis.nor2, a, b, RTLIL::S0);
			return m_inv(emit_mapped_gate(basis.or2, a, b, RTLIL::S0));
		};
		m_and = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (a == RTLIL::S0 || b == RTLIL::S0) return RTLIL::S0;
			if (a == RTLIL::S1) return b;
			if (b == RTLIL::S1) return a;
			if (basis.and2.cell) return emit_mapped_gate(basis.and2, a, b, RTLIL::S0);
			return m_inv(m_nand(a, b));
		};
		m_or = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (a == RTLIL::S1 || b == RTLIL::S1) return RTLIL::S1;
			if (a == RTLIL::S0) return b;
			if (b == RTLIL::S0) return a;
			if (basis.or2.cell) return emit_mapped_gate(basis.or2, a, b, RTLIL::S0);
			return m_inv(m_nor(a, b));
		};
		m_xor = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (a == RTLIL::S0) return b;
			if (b == RTLIL::S0) return a;
			if (a == RTLIL::S1) return m_inv(b);
			if (b == RTLIL::S1) return m_inv(a);
			if (basis.xor2.cell) return emit_mapped_gate(basis.xor2, a, b, RTLIL::S0);
			if (basis.mux2.cell) return emit_mapped_gate(basis.mux2, a, m_inv(a), b);
			return m_or(m_and(a, m_inv(b)), m_and(m_inv(a), b));
		};
		m_xnor = [&](RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			if (basis.xnor2.cell) return emit_mapped_gate(basis.xnor2, a, b, RTLIL::S0);
			if (basis.mux2.cell) return emit_mapped_gate(basis.mux2, m_inv(a), a, b);
			return m_inv(m_xor(a, b));
		};
		m_mux = [&](RTLIL::SigBit a, RTLIL::SigBit b, RTLIL::SigBit s) -> RTLIL::SigBit {
			if (s == RTLIL::S0) return a;
			if (s == RTLIL::S1) return b;
			if (basis.mux2.cell) return emit_mapped_gate(basis.mux2, a, b, s);
			return m_or(m_and(m_inv(s), a), m_and(s, b));
		};

		// Map rev_mod combinational driver bits -> cell for minimal patch cone emission
		dict<RTLIL::SigBit, RTLIL::Cell*> rev_drv;
		for (auto *c : rev_mod->cells()) {
			if (is_ff_cell(c)) continue;
			for (const auto &conn : c->connections()) {
				if (c->output(conn.first)) {
					for (auto b : sm_rev(conn.second)) if (b.wire) rev_drv[b] = c;
				}
			}
		}

		// Ensure matching wire exists in patch_mod for every rev cutpoint (PI / FF Q)
		dict<RTLIL::SigBit, RTLIL::SigBit> rev_memo;
		pool<RTLIL::SigBit> rev_visiting;
		std::function<RTLIL::SigBit(RTLIL::SigBit)> synth_rev_bit = [&](RTLIL::SigBit b) -> RTLIL::SigBit {
			b = sm_rev(b);
			if (!b.wire) return b;
			if (rev_memo.count(b)) return rev_memo.at(b);
			if (cut_rev.count(b) || !rev_drv.count(b) || rev_visiting.count(b)) {
				RTLIL::IdString pwid = patch_mod->twines().copy_from(rev_d.twines(), b.wire->name);
				RTLIL::Wire *pw = patch_mod->wire(pwid);
				if (!pw) {
					pw = patch_mod->addWire(pwid, b.wire->width);
					if (b.wire->port_input) { pw->port_input = true; patch_mod->fixup_ports(); }
				}
				RTLIL::SigBit res(pw, b.offset);
				rev_memo[b] = res;
				return res;
			}
			rev_visiting.insert(b);
			RTLIL::Cell *c = rev_drv.at(b);
			RTLIL::SigBit res = RTLIL::S0;
			if (c->type == ID($_NOT_)) {
				res = m_inv(synth_rev_bit(c->getPort(ID::A)[0]));
			} else if (c->type == ID($_AND_)) {
				res = m_and(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_NAND_)) {
				res = m_nand(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_OR_)) {
				res = m_or(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_NOR_)) {
				res = m_nor(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_XOR_)) {
				res = m_xor(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_XNOR_)) {
				res = m_xnor(synth_rev_bit(c->getPort(ID::A)[0]), synth_rev_bit(c->getPort(ID::B)[0]));
			} else if (c->type == ID($_MUX_)) {
				res = m_mux(synth_rev_bit(c->getPort(ID::A)[0]),
				            synth_rev_bit(c->getPort(ID::B)[0]),
				            synth_rev_bit(c->getPort(ID::S)[0]));
			} else {
				RTLIL::Wire *w = patch_mod->addWire(NEW_ID, GetSize(c->getPort(ID::Y)));
				RTLIL::IdString ctype = patch_mod->twines().copy_from(rev_d.twines(), c->type);
				RTLIL::Cell *nc = patch_mod->addCell(NEW_ID, ctype);
				for (const auto &pkv : c->parameters) {
					nc->setParam(patch_mod->twines().copy_from(rev_d.twines(), pkv.first), pkv.second);
				}
				for (const auto &conn : c->connections()) {
					RTLIL::IdString pid = patch_mod->twines().copy_from(rev_d.twines(), conn.first);
					if (c->output(conn.first)) nc->setPort(pid, w);
					else {
						RTLIL::SigSpec ns;
						for (auto ib : conn.second) ns.append(synth_rev_bit(ib));
						nc->setPort(pid, ns);
					}
				}
				int bit_i = 0;
				RTLIL::SigSpec ys = sm_rev(c->getPort(ID::Y));
				for (int i = 0; i < GetSize(ys); ++i) if (ys[i] == b) { bit_i = i; break; }
				res = RTLIL::SigBit(w, bit_i);
			}
			rev_visiting.erase(b);
			rev_memo[b] = res;
			return res;
		};

		std::vector<std::string> patched_cone_names;
		for (const auto &ep : modified_eps) {
			RTLIL::SigBit patch_drv = synth_rev_bit(ep.rev_sig);
			patched_cone_names.push_back(ep.key.wire + "[" + std::to_string(ep.key.offset) + "]");

			if (ep.is_po) {
				RTLIL::Wire *po_w = patch_mod->wire(patch_mod->twines().copy_from(old_d.twines(), ep.old_sig.wire->name));
				if (!po_w) continue;
				RTLIL::SigBit po_b(po_w, ep.old_sig.offset);
				RTLIL::SigBit po_canon = sm_p(po_b);

				RTLIL::SigBit detached = mk_eco_wire();
				bool had_old_drv = false;
				for (auto *c : patch_mod->cells()) {
					if (c->name.str().starts_with("\\phx_eco_")) continue;
					for (const auto &conn : c->connections()) {
						if (!is_pin_out(c, conn.first)) continue;
						RTLIL::SigSpec ns = conn.second;
						bool ch = false;
						for (int i = 0; i < GetSize(ns); ++i) {
							if (ns[i] == po_b || sm_p(ns[i]) == po_canon) {
								ns[i] = detached;
								ch = true;
								had_old_drv = true;
							}
						}
						if (ch) c->setPort(conn.first, ns);
					}
				}
				if (had_old_drv) {
					for (auto *c : patch_mod->cells()) {
						if (c->name.str().starts_with("\\phx_eco_")) continue;
						for (const auto &conn : c->connections()) {
							if (!is_pin_in(c, conn.first)) continue;
							RTLIL::SigSpec ns = conn.second;
							bool ch = false;
							for (int i = 0; i < GetSize(ns); ++i) {
								if (ns[i] == po_b) { ns[i] = detached; ch = true; }
							}
							if (ch) c->setPort(conn.first, ns);
						}
					}
				}
				std::vector<RTLIL::SigSig> new_conns;
				for (const auto &sc : patch_mod->connections()) {
					if (sc.first.size() == 1 && sc.first[0] == po_b) continue;
					RTLIL::SigSpec lhs = sc.first, rhs = sc.second;
					if (lhs.size() == rhs.size()) {
						RTLIL::SigSpec nl, nr;
						for (int i = 0; i < lhs.size(); ++i) {
							if (lhs[i] != po_b) { nl.append(lhs[i]); nr.append(rhs[i]); }
						}
						if (!nl.empty()) new_conns.push_back({nl, nr});
					} else {
						new_conns.push_back(sc);
					}
				}
				patch_mod->connections_ = new_conns;
				patch_mod->connect(po_b, patch_drv);
				++rewired_pins;
			} else if (ep.old_ff != nullptr) {
				RTLIL::IdString ffn = patch_mod->twines().copy_from(old_d.twines(), ep.old_ff->name);
				RTLIL::IdString ffp = patch_mod->twines().copy_from(old_d.twines(), ep.old_ff_port);
				RTLIL::Cell *pff = patch_mod->cell(ffn);
				if (pff && pff->hasPort(ffp)) {
					RTLIL::SigSpec ds = pff->getPort(ffp);
					if (ep.old_ff_bit < GetSize(ds)) {
						ds[ep.old_ff_bit] = patch_drv;
						pff->setPort(ffp, ds);
						++rewired_pins;
					}
				}
			}
		}

		// Remove dead old cells that are NOT in keep_cells and have NO fanout to any remaining cell or PO
		size_t removed_orig = 0;
		{
			SigMap sm_final(patch_mod);
			pool<RTLIL::SigBit> used_bits;
			for (auto *w : patch_mod->wires()) {
				if (w->port_output) {
					for (auto b : sm_final(RTLIL::SigSpec(w))) if (b.wire) used_bits.insert(b);
				}
			}
			for (auto *c : patch_mod->cells()) {
				for (const auto &conn : c->connections()) {
					if (is_pin_in(c, conn.first)) {
						for (auto b : sm_final(conn.second)) if (b.wire) used_bits.insert(b);
					}
				}
			}
			std::vector<RTLIL::Cell*> rm_list;
			for (auto *c : patch_mod->cells()) {
				if (c->name.str().starts_with("\\phx_eco_")) continue;
				if (keep_cells.count(c)) continue;
				bool drives_used = false;
				for (const auto &conn : c->connections()) {
					if (is_pin_out(c, conn.first)) {
						for (auto b : sm_final(conn.second)) if (used_bits.count(b)) drives_used = true;
					}
				}
				if (!drives_used) rm_list.push_back(c);
			}
			removed_orig = rm_list.size();
			for (auto *rc : rm_list) patch_mod->remove(rc);
		}

		// Compute untouched_instances precisely: original instances still present with original name
		size_t untouched_instances = 0;
		for (auto *c : patch_mod->cells()) {
			if (c->name.str().starts_with("\\phx_eco_")) continue;
			if (old_mod->cell(old_d.twines().copy_from(design->twines(), c->name)) != nullptr) ++untouched_instances;
		}
		double preserved_ratio = total_orig_instances > 0
		    ? static_cast<double>(untouched_instances) / static_cast<double>(total_orig_instances)
		    : 1.0;

		int total_ga_used = 0;
		for (const auto &kv : ga_used_counts) total_ga_used += kv.second;

		// Write patched Verilog using safe cross-design clone
		if (!patched_v.empty()) {
			RTLIL::Design out_d;
			patch_mod->clone(&out_d);
			Pass::call(&out_d, "write_verilog -noattr " + patched_v);
		}

		// patch_mod is already owned by `design`
		auto &mon = get_or_install_monitor(design);
		mon.bump_module(patch_mod);

		log("phoenix_eco_patch: orig=%zu untouched=%zu (%.1f%%) removed=%zu patched_cones=%zu spare_ga_used=%d added_nets=%d rewired_pins=%d\n",
		    total_orig_instances, untouched_instances, 100.0 * preserved_ratio, removed_orig,
		    modified_eps.size(), total_ga_used, eco_net_id, rewired_pins);

		if (!manifest_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"yosys-asic-change-v1\",\n"
			    << "  \"module\": \"" << json_escape(unescape_name(patch_mod->name.str())) << "\",\n"
			    << "  \"use_spare_ga\": " << (use_spare_ga ? "true" : "false") << ",\n"
			    << "  \"total_orig_instances\": " << total_orig_instances << ",\n"
			    << "  \"untouched_instances\": " << untouched_instances << ",\n"
			    << "  \"preserved_ratio\": " << preserved_ratio << ",\n"
			    << "  \"removed_instances\": " << removed_orig << ",\n"
			    << "  \"patched_cones\": [";
			for (size_t i = 0; i < patched_cone_names.size(); ++i) {
				if (i) oss << ", ";
				oss << "\"" << json_escape(patched_cone_names[i]) << "\"";
			}
			oss << "],\n  \"spare_ga_cells_total\": " << total_ga_used
			    << ",\n  \"spare_ga_cells_used\": {";
			bool first = true;
			for (const auto &kv : ga_used_counts) {
				if (!first) oss << ", ";
				first = false;
				oss << "\"" << json_escape(kv.first) << "\": " << kv.second;
			}
			oss << "},\n  \"added_nets\": " << eco_net_id
			    << ",\n  \"rewired_pins\": " << rewired_pins << "\n}\n";
			std::ofstream ofs(manifest_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_eco_patch: cannot write manifest '%s'.\n", manifest_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixEcoPatchPass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
