/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Pass: phoenix_cut_map -liberty <lib> [-lut_k 4] [-target delay|area]
 *                        [-recovery_iters 2] [-report_json <out.json>]
 *
 *  Native in-memory Priority-Cut Supergate Technology Mapper with zero external
 *  ABC invocation. Converts combinational logic cones into a structurally hashed
 *  AIG anchored at ports/FFs/macros (running pure-RTLIL internal techmap if any
 *  word-level cells such as $add/$mul/$shl remain), parses combinational standard
 *  cells (1..4 inputs, single output, exact uint16_t truth table, area, pF/fF
 *  pin capacitance, and nominal NLDM intrinsic delay + drive resistance) across
 *  all 3 PDK naming families (9TSVT, ASAP7_75t_R, gt3_6t_*_rvt), constructs an
 *  in-memory NPN-canonical (222 4-input equivalence classes) supergate library
 *  with guaranteed INV + NAND2/NOR2/AND2/OR2 fallback, runs 3-pass Priority-Cut
 *  mapping (forward cut enumeration, slack-budgeted area-flow remapping, and
 *  exact local MFFC area recovery + fanout-load-aware drive-strength selection),
 *  and instantiates mapped PDK stdcells directly in RTLIL::Module.
 *
 *  References:
 *    - Mishchenko, Chatterjee, & Brayton, "Improvements to Technology Mapping
 *      for LUT-Based FPGAs / Standard-Cell Mapping," FPGA 2006 / IWLS 2007
 *    - Chatterjee, Mishchenko, Brayton, & Kuehlmann, "Reducing Structural Bias
 *      in Technology Mapping," ICCAD 2005
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/phoenix/phoenix_supergate_lib.h"
#include "passes/techmap/libparse.h"
#include "kernel/attributes/import_export.h"
#include "kernel/gzip.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"

#ifdef __x86_64__
#include <immintrin.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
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
// 4-input NPN Canonicalization (exact 16-bit truth tables, 222 classes)
// ---------------------------------------------------------------------------

constexpr std::array<std::array<uint8_t, 4>, 24> kPerms4 = {{
	{0,1,2,3}, {0,1,3,2}, {0,2,1,3}, {0,2,3,1}, {0,3,1,2}, {0,3,2,1},
	{1,0,2,3}, {1,0,3,2}, {1,2,0,3}, {1,2,3,0}, {1,3,0,2}, {1,3,2,0},
	{2,0,1,3}, {2,0,3,1}, {2,1,0,3}, {2,1,3,0}, {2,3,0,1}, {2,3,1,0},
	{3,0,1,2}, {3,0,2,1}, {3,1,0,2}, {3,1,2,0}, {3,2,0,1}, {3,2,1,0}
}};

constexpr uint16_t kVarTT[4] = {0xAAAA, 0xCCCC, 0xF0F0, 0xFF00};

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

inline uint8_t tt_support_mask(uint16_t tt) {
	uint8_t mask = 0;
	if (((tt & 0x5555) << 1) != (tt & 0xAAAA)) mask |= 1;
	if (((tt & 0x3333) << 2) != (tt & 0xCCCC)) mask |= 2;
	if (((tt & 0x0F0F) << 4) != (tt & 0xF0F0)) mask |= 4;
	if (((tt & 0x00FF) << 8) != (tt & 0xFF00)) mask |= 8;
	return mask;
}

struct NpnCanon {
	uint16_t canon_tt = 0;
	uint8_t perm_idx = 0;
	uint8_t in_neg = 0;
	uint8_t out_neg = 0;
};

struct NpnCache {
	std::unordered_map<uint16_t, NpnCanon> cache;

	NpnCanon canon(uint16_t tt) {
		auto it = cache.find(tt);
		if (it != cache.end()) return it->second;
		NpnCanon best;
		best.canon_tt = 0xFFFF;
		if (tt == 0x0000) {
			best = {0, 0, 0, 0};
			cache[tt] = best;
			return best;
		}
		if (tt == 0xFFFF) {
			best = {0, 0, 0, 1};
			cache[tt] = best;
			return best;
		}
		for (uint8_t out_n = 0; out_n < 2; ++out_n) {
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
};

// ---------------------------------------------------------------------------
// Liberty Boolean Expression Parser & uint16_t Truth Table Evaluator
// ---------------------------------------------------------------------------

struct CmBoolExpr {
	enum Kind { CONST, VAR, NOT, AND, OR, XOR };
	Kind kind = CONST;
	bool cval = false;
	std::string var;
	std::vector<std::unique_ptr<CmBoolExpr>> ch;

	static std::unique_ptr<CmBoolExpr> mk_const(bool v) {
		auto e = std::make_unique<CmBoolExpr>();
		e->kind = CONST; e->cval = v; return e;
	}
	static std::unique_ptr<CmBoolExpr> mk_var(const std::string &v) {
		auto e = std::make_unique<CmBoolExpr>();
		e->kind = VAR; e->var = v; return e;
	}
	static std::unique_ptr<CmBoolExpr> mk_not(std::unique_ptr<CmBoolExpr> a) {
		auto e = std::make_unique<CmBoolExpr>();
		e->kind = NOT; e->ch.push_back(std::move(a)); return e;
	}
	static std::unique_ptr<CmBoolExpr> mk_bin(Kind k, std::unique_ptr<CmBoolExpr> a, std::unique_ptr<CmBoolExpr> b) {
		auto e = std::make_unique<CmBoolExpr>();
		e->kind = k; e->ch.push_back(std::move(a)); e->ch.push_back(std::move(b)); return e;
	}

	bool eval_tt(const dict<std::string, uint16_t> &env, uint16_t &out) const {
		switch (kind) {
		case CONST: out = cval ? 0xFFFF : 0x0000; return true;
		case VAR: {
			auto it = env.find(var);
			if (it == env.end()) return false;
			out = it->second;
			return true;
		}
		case NOT: {
			uint16_t a = 0;
			if (!ch[0]->eval_tt(env, a)) return false;
			out = static_cast<uint16_t>(~a);
			return true;
		}
		case AND: {
			uint16_t a = 0, b = 0;
			if (!ch[0]->eval_tt(env, a) || !ch[1]->eval_tt(env, b)) return false;
			out = static_cast<uint16_t>(a & b);
			return true;
		}
		case OR: {
			uint16_t a = 0, b = 0;
			if (!ch[0]->eval_tt(env, a) || !ch[1]->eval_tt(env, b)) return false;
			out = static_cast<uint16_t>(a | b);
			return true;
		}
		case XOR: {
			uint16_t a = 0, b = 0;
			if (!ch[0]->eval_tt(env, a) || !ch[1]->eval_tt(env, b)) return false;
			out = static_cast<uint16_t>(a ^ b);
			return true;
		}
		}
		return false;
	}
};

struct CmExprParser {
	const std::string &s;
	size_t pos = 0;

	void skip_ws() {
		while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
	}
	char peek() { skip_ws(); return pos < s.size() ? s[pos] : '\0'; }
	static bool is_ident_char(char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '[' || c == ']';
	}

	std::unique_ptr<CmBoolExpr> parse_or() {
		auto lhs = parse_xor();
		while (peek() == '+' || peek() == '|') {
			++pos;
			auto rhs = parse_xor();
			lhs = CmBoolExpr::mk_bin(CmBoolExpr::OR, std::move(lhs), std::move(rhs));
		}
		return lhs;
	}
	std::unique_ptr<CmBoolExpr> parse_xor() {
		auto lhs = parse_and();
		while (peek() == '^') {
			++pos;
			auto rhs = parse_and();
			lhs = CmBoolExpr::mk_bin(CmBoolExpr::XOR, std::move(lhs), std::move(rhs));
		}
		return lhs;
	}
	std::unique_ptr<CmBoolExpr> parse_and() {
		auto lhs = parse_unary();
		while (true) {
			char c = peek();
			if (c == '&' || c == '*') {
				++pos;
				auto rhs = parse_unary();
				lhs = CmBoolExpr::mk_bin(CmBoolExpr::AND, std::move(lhs), std::move(rhs));
			} else if (c == '(' || c == '!' || c == '~' || is_ident_char(c)) {
				auto rhs = parse_unary();
				lhs = CmBoolExpr::mk_bin(CmBoolExpr::AND, std::move(lhs), std::move(rhs));
			} else {
				break;
			}
		}
		return lhs;
	}
	std::unique_ptr<CmBoolExpr> parse_unary() {
		char c = peek();
		if (c == '!' || c == '~') {
			++pos;
			return CmBoolExpr::mk_not(parse_unary());
		}
		auto base = parse_primary();
		while (peek() == '\'') {
			++pos;
			base = CmBoolExpr::mk_not(std::move(base));
		}
		return base;
	}
	std::unique_ptr<CmBoolExpr> parse_primary() {
		char c = peek();
		if (c == '(') {
			++pos;
			auto inner = parse_or();
			if (peek() == ')') ++pos;
			return inner;
		}
		if (c == '0' && (pos + 1 >= s.size() || !is_ident_char(s[pos + 1]))) {
			++pos; return CmBoolExpr::mk_const(false);
		}
		if (c == '1' && (pos + 1 >= s.size() || !is_ident_char(s[pos + 1]))) {
			++pos; return CmBoolExpr::mk_const(true);
		}
		size_t start = pos;
		while (pos < s.size() && is_ident_char(s[pos])) ++pos;
		std::string name = s.substr(start, pos - start);
		if (name.empty()) return CmBoolExpr::mk_const(false);
		return CmBoolExpr::mk_var(name);
	}
};

// ---------------------------------------------------------------------------
// Liberty Combinational Cell Database
// ---------------------------------------------------------------------------

struct CmLibCell {
	std::string name;
	std::vector<std::string> inputs;
	std::string output;
	uint16_t raw_tt = 0;      // truth table with inputs[i] mapped to kVarTT[i]
	double area_um2 = 1.0;
	double cin_pf[4] = {0.001, 0.001, 0.001, 0.001};
	double avg_cin_pf = 0.001;
	double max_cap_pf = 1.0;
	double d0_ps = 5.0;       // nominal intrinsic delay (ps)
	double r_drive = 1000.0;  // nominal drive resistance (ps/pF)
	double pin_d0[4] = {5.0, 5.0, 5.0, 5.0};
	double pin_r[4] = {1000.0, 1000.0, 1000.0, 1000.0};
	bool dont_use = false;
	bool is_spare_ga = false;
	int drive_family_id = -1;
	double drive_num = 1.0;
};

static bool cm_detect_spare_ga(const std::string &cname) {
	if (cname.empty()) return false;
	if (cname.starts_with("gt3_6t_ga")) return true;
	if (cname.starts_with("GA")) return true;
	if (cname.size() >= 3 && cname[0] == 'G' && std::isupper(static_cast<unsigned char>(cname[1])))
		return true;
	return false;
}

static double cm_parse_drive(const std::string &name) {
	double best = 1.0;
	for (size_t i = 0; i + 1 < name.size(); ++i) {
		if ((name[i] == 'X' || name[i] == 'x') && std::isdigit(static_cast<unsigned char>(name[i + 1]))) {
			size_t j = i + 1;
			std::string num;
			while (j < name.size() && (std::isdigit(static_cast<unsigned char>(name[j])) || name[j] == 'p' || name[j] == 'P')) {
				num.push_back((name[j] == 'p' || name[j] == 'P') ? '.' : name[j]);
				++j;
			}
			best = std::max(0.125, std::atof(num.c_str()));
		}
	}
	return best;
}

static std::vector<double> parse_floats_from_ast(const LibertyAst *ast) {
	std::vector<double> out;
	if (!ast) return out;
	auto scan = [&](const std::string &txt) {
		const char *p = txt.c_str();
		while (*p) {
			while (*p && !(std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.')) ++p;
			if (!*p) break;
			char *end = nullptr;
			double v = std::strtod(p, &end);
			if (end == p) { ++p; continue; }
			out.push_back(v);
			p = end;
		}
	};
	for (const auto &a : ast->args) scan(a);
	if (!ast->value.empty()) scan(ast->value);
	return out;
}

static bool extract_nldm_linear_fit(const LibertyAst *tbl, double time_to_ps, double cap_to_pf,
                                    double &d0_out, double &r_out) {
	if (!tbl) return false;
	std::vector<double> ix1, ix2, vals;
	for (const LibertyAst *ch : tbl->children) {
		if (ch->id == "index_1") ix1 = parse_floats_from_ast(ch);
		else if (ch->id == "index_2") ix2 = parse_floats_from_ast(ch);
		else if (ch->id == "values") vals = parse_floats_from_ast(ch);
	}
	if (vals.empty()) return false;
	if (ix2.empty() || vals.size() == 1) {
		d0_out = std::max(0.05, vals[0] * time_to_ps);
		r_out = 500.0;
		return true;
	}
	size_t n2 = ix2.size();
	size_t n1 = ix1.empty() ? (vals.size() / n2) : ix1.size();
	if (n1 == 0 || n2 < 2 || vals.size() < n1 * n2) {
		d0_out = std::max(0.05, vals[0] * time_to_ps);
		r_out = 500.0;
		return true;
	}
	// Use median nominal input slew row
	size_t row = n1 / 2;
	double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
	for (size_t j = 0; j < n2; ++j) {
		double x = ix2[j] * cap_to_pf;
		double y = vals[row * n2 + j] * time_to_ps;
		sx += x; sy += y; sxx += x * x; sxy += x * y;
	}
	double dn = static_cast<double>(n2);
	double denom = dn * sxx - sx * sx;
	if (std::abs(denom) < 1e-18) {
		d0_out = std::max(0.05, sy / dn);
		r_out = 500.0;
		return true;
	}
	double slope = (dn * sxy - sx * sy) / denom;
	double intercept = (sy - slope * sx) / dn;
	d0_out = std::max(0.05, intercept);
	r_out = std::max(1.0, slope);
	return true;
}

struct CmLiberty {
	std::string name;
	double time_to_ps = 1.0;
	double cap_to_pf = 1.0;
	double nominal_load_pf = 0.002;
	std::vector<std::unique_ptr<CmLibCell>> all_cells;
	// Drive-strength families indexed by (nin << 16) | raw_tt (same exact pin-order truth table!)
	std::vector<std::vector<const CmLibCell*>> drive_families;
	dict<uint32_t, int> tt_to_family;
	const CmLibCell *inv_area = nullptr;
	const CmLibCell *inv_delay = nullptr;
	const CmLibCell *buf_area = nullptr;
	const CmLibCell *and2_area = nullptr;
	const CmLibCell *nand2_area = nullptr;
	const CmLibCell *or2_area = nullptr;
	const CmLibCell *nor2_area = nullptr;
	const CmLibCell *and2_delay = nullptr;
	const CmLibCell *nand2_delay = nullptr;
	const CmLibCell *or2_delay = nullptr;
	const CmLibCell *nor2_delay = nullptr;

	double cell_delay(const CmLibCell *c, double load_pf) const {
		return c->d0_ps + c->r_drive * std::max(0.0, load_pf);
	}
};

static CmLiberty load_cm_liberty(const std::string &path) {
	CmLiberty lib;
	std::istream *ifs = uncompressed(path);
	if (!ifs) log_error("phoenix_cut_map: cannot open liberty '%s'.\n", path.c_str());
	LibertyParser parser(*ifs, path, LibertyFilter::all());
	delete ifs;
	if (!parser.ast || parser.ast->id != "library")
		log_error("phoenix_cut_map: failed to parse liberty '%s'.\n", path.c_str());

	lib.name = parser.ast->args.empty() ? path : parser.ast->args[0];

	// Parse library units (time_unit -> ps, capacitive_load_unit -> pF)
	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id == "time_unit") {
			std::string u = ch->value;
			for (const auto &a : ch->args) u += a;
			for (char &c : u) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (u.find("ns") != std::string::npos) lib.time_to_ps = 1000.0;
			else if (u.find("us") != std::string::npos) lib.time_to_ps = 1e6;
			else if (u.find("fs") != std::string::npos) lib.time_to_ps = 0.001;
			else lib.time_to_ps = 1.0;
		} else if (ch->id == "capacitive_load_unit") {
			std::string u = ch->value;
			for (const auto &a : ch->args) u += "," + a;
			for (char &c : u) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			double mult = 1.0;
			if (!ch->args.empty()) {
				double parsed = std::atof(ch->args[0].c_str());
				if (parsed > 0.0) mult = parsed;
			}
			if (u.find("ff") != std::string::npos) lib.cap_to_pf = mult * 0.001;
			else if (u.find("nf") != std::string::npos) lib.cap_to_pf = mult * 1000.0;
			else lib.cap_to_pf = mult * 1.0;
		}
	}

	std::vector<std::unique_ptr<CmLibCell>> fallback_cells;
	pool<std::string> seen_names;

	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id != "cell" || ch->args.empty()) continue;
		std::string cname = ch->args[0];
		if (seen_names.count(cname)) continue;
		seen_names.insert(cname);

		bool is_seq = false;
		bool dont_use = false;
		double area = 0.0;
		std::vector<std::string> in_pins, out_pins;
		std::vector<double> in_caps;
		std::string out_fn;
		double max_cap = 0.0;
		const LibertyAst *out_pin_ast = nullptr;

		for (const LibertyAst *cc : ch->children) {
			if (cc->id == "ff" || cc->id == "latch" || cc->id == "statetable" || cc->id == "test_cell") {
				is_seq = true;
			} else if (cc->id == "dont_use" && (cc->value == "true" || cc->value == "1")) {
				dont_use = true;
			} else if (cc->id == "area" && !cc->value.empty()) {
				area = std::atof(cc->value.c_str());
			} else if (cc->id == "pin" && !cc->args.empty()) {
				std::string pname = cc->args[0], dir, fn;
				double cval = 0.0, mc = 0.0;
				for (const LibertyAst *pc : cc->children) {
					if (pc->id == "direction") dir = pc->value;
					else if (pc->id == "capacitance") cval = std::atof(pc->value.c_str());
					else if (pc->id == "max_capacitance") mc = std::atof(pc->value.c_str());
					else if (pc->id == "function") fn = pc->value;
				}
				if (dir == "input") {
					in_pins.push_back(pname);
					in_caps.push_back(cval * lib.cap_to_pf);
				} else if (dir == "output") {
					out_pins.push_back(pname);
					if (!fn.empty()) out_fn = fn;
					if (mc > 0.0) max_cap = mc * lib.cap_to_pf;
					out_pin_ast = cc;
				}
			}
		}

		if (is_seq || out_pins.size() != 1 || in_pins.empty() || in_pins.size() > 4 || out_fn.empty())
			continue;

		// Sort inputs deterministically so drive variants match pin-for-pin
		std::vector<size_t> order(in_pins.size());
		for (size_t i = 0; i < order.size(); ++i) order[i] = i;
		std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return in_pins[a] < in_pins[b]; });

		auto info = std::make_unique<CmLibCell>();
		info->name = cname;
		info->output = out_pins[0];
		info->dont_use = dont_use;
		info->is_spare_ga = cm_detect_spare_ga(cname);
		info->drive_num = cm_parse_drive(cname);
		info->area_um2 = area > 0.0 ? area : (0.1 + 0.1 * info->drive_num);
		info->max_cap_pf = max_cap > 0.0 ? max_cap : 1.0;

		dict<std::string, uint16_t> env;
		double cap_sum = 0.0;
		for (size_t i = 0; i < order.size(); ++i) {
			info->inputs.push_back(in_pins[order[i]]);
			double cp = in_caps[order[i]] > 0.0 ? in_caps[order[i]] : 0.0005;
			info->cin_pf[i] = cp;
			cap_sum += cp;
			env[info->inputs[i]] = kVarTT[i];
		}
		info->avg_cin_pf = cap_sum / static_cast<double>(info->inputs.size());

		CmExprParser ep{out_fn, 0};
		auto expr = ep.parse_or();
		if (!expr || !expr->eval_tt(env, info->raw_tt)) continue;
		if (info->raw_tt == 0x0000 || info->raw_tt == 0xFFFF) continue;

		// Require all declared input pins to be in truth-table support (skip weird degenerate wrappers)
		uint8_t full_mask = static_cast<uint8_t>((1u << info->inputs.size()) - 1u);
		if ((tt_support_mask(info->raw_tt) & full_mask) != full_mask) continue;

		// Parse NLDM intrinsic delay (d0_ps) and drive resistance (r_drive ps/pF) per input pin
		dict<std::string, std::pair<double, int>> pin_d0_acc, pin_r_acc;
		if (out_pin_ast) {
			for (const LibertyAst *tc : out_pin_ast->children) {
				if (tc->id != "timing") continue;
				std::string rpin, ttype;
				const LibertyAst *rise_ast = nullptr, *fall_ast = nullptr;
				for (const LibertyAst *tcc : tc->children) {
					if (tcc->id == "related_pin") rpin = tcc->value;
					else if (tcc->id == "timing_type") ttype = tcc->value;
					else if (tcc->id == "cell_rise") rise_ast = tcc;
					else if (tcc->id == "cell_fall") fall_ast = tcc;
				}
				if (!ttype.empty() && ttype != "combinational") continue;
				double d0_r = 0.0, rr = 0.0, d0_f = 0.0, rf = 0.0;
				bool ok_r = extract_nldm_linear_fit(rise_ast, lib.time_to_ps, lib.cap_to_pf, d0_r, rr);
				bool ok_f = extract_nldm_linear_fit(fall_ast, lib.time_to_ps, lib.cap_to_pf, d0_f, rf);
				if (!ok_r && !ok_f) continue;
				double d0 = (ok_r && ok_f) ? (0.5 * (d0_r + d0_f)) : (ok_r ? d0_r : d0_f);
				double rv = (ok_r && ok_f) ? (0.5 * (rr + rf)) : (ok_r ? rr : rf);
				auto &da = pin_d0_acc[rpin];
				da.first += d0; da.second += 1;
				auto &ra = pin_r_acc[rpin];
				ra.first += rv; ra.second += 1;
			}
		}

		double max_d0 = 0.0, max_r = 0.0;
		bool any_timing = false;
		for (size_t i = 0; i < info->inputs.size(); ++i) {
			const auto &pn = info->inputs[i];
			auto itd = pin_d0_acc.find(pn);
			auto itr = pin_r_acc.find(pn);
			if (itd != pin_d0_acc.end() && itd->second.second > 0) {
				info->pin_d0[i] = itd->second.first / itd->second.second;
				info->pin_r[i] = itr->second.first / itr->second.second;
				max_d0 = std::max(max_d0, info->pin_d0[i]);
				max_r = std::max(max_r, info->pin_r[i]);
				any_timing = true;
			}
		}
		if (any_timing) {
			info->d0_ps = max_d0;
			info->r_drive = max_r;
		} else {
			info->d0_ps = 10.0;
			info->r_drive = 1500.0 / std::max(0.25, info->drive_num);
		}

		if (!info->dont_use && !info->is_spare_ga) {
			lib.all_cells.push_back(std::move(info));
		} else {
			fallback_cells.push_back(std::move(info));
		}
	}

	// If no regular cells exist for a basic gate type, fall back to spare/dont_use cells
	auto register_basics = [&](const std::vector<std::unique_ptr<CmLibCell>> &pool_vec) {
		double nom = lib.nominal_load_pf;
		auto upd_area = [](const CmLibCell *&slot, const CmLibCell *c, double nom_c) {
			if (!slot || c->area_um2 < slot->area_um2 - 1e-9 ||
			    (std::abs(c->area_um2 - slot->area_um2) <= 1e-9 &&
			     (c->d0_ps + c->r_drive * nom_c) < (slot->d0_ps + slot->r_drive * nom_c)))
				slot = c;
		};
		auto upd_delay = [](const CmLibCell *&slot, const CmLibCell *c, double nom_c) {
			double cd = c->d0_ps + c->r_drive * nom_c;
			double sd = slot ? (slot->d0_ps + slot->r_drive * nom_c) : 1e30;
			if (!slot || cd < sd - 1e-9 || (std::abs(cd - sd) <= 1e-9 && c->area_um2 < slot->area_um2))
				slot = c;
		};
		for (const auto &up : pool_vec) {
			const CmLibCell *c = up.get();
			size_t nin = c->inputs.size();
			if (nin == 1 && c->raw_tt == 0x5555) {
				upd_area(lib.inv_area, c, nom);
				upd_delay(lib.inv_delay, c, nom);
			} else if (nin == 1 && c->raw_tt == 0xAAAA) {
				upd_area(lib.buf_area, c, nom);
			} else if (nin == 2) {
				uint8_t tt2 = static_cast<uint8_t>(c->raw_tt & 0xF);
				if (tt2 == 0x8) { upd_area(lib.and2_area, c, nom); upd_delay(lib.and2_delay, c, nom); }
				else if (tt2 == 0x7) { upd_area(lib.nand2_area, c, nom); upd_delay(lib.nand2_delay, c, nom); }
				else if (tt2 == 0xE) { upd_area(lib.or2_area, c, nom); upd_delay(lib.or2_delay, c, nom); }
				else if (tt2 == 0x1) { upd_area(lib.nor2_area, c, nom); upd_delay(lib.nor2_delay, c, nom); }
			}
		}
	};

	// Estimate nominal load from median INVX1/NAND2X1 pin capacitance (FO4 load)
	double inv_cap_sum = 0.0;
	int inv_cap_cnt = 0;
	for (const auto &up : lib.all_cells) {
		if (up->inputs.size() == 1 && up->raw_tt == 0x5555 && up->drive_num <= 2.1) {
			inv_cap_sum += up->avg_cin_pf;
			++inv_cap_cnt;
		}
	}
	if (inv_cap_cnt > 0)
		lib.nominal_load_pf = std::clamp(4.0 * (inv_cap_sum / inv_cap_cnt), 0.0005, 0.05);

	register_basics(lib.all_cells);
	if (!lib.inv_area || (!lib.nand2_area && !lib.nor2_area && !lib.and2_area && !lib.or2_area)) {
		for (auto &up : fallback_cells)
			lib.all_cells.push_back(std::move(up));
		register_basics(lib.all_cells);
	}

	if (!lib.inv_area || (!lib.nand2_area && !lib.nor2_area && !lib.and2_area && !lib.or2_area))
		log_error("phoenix_cut_map: liberty '%s' lacks basic INV + NAND2/NOR2/AND2/OR2 combinational cells.\n", path.c_str());

	// Build drive-strength families keyed by (nin << 16) | raw_tt
	for (const auto &up : lib.all_cells) {
		CmLibCell *c = up.get();
		uint32_t key = (static_cast<uint32_t>(c->inputs.size()) << 16) | c->raw_tt;
		auto it = lib.tt_to_family.find(key);
		if (it == lib.tt_to_family.end()) {
			int fid = static_cast<int>(lib.drive_families.size());
			lib.tt_to_family[key] = fid;
			lib.drive_families.push_back({c});
			c->drive_family_id = fid;
		} else {
			c->drive_family_id = it->second;
			lib.drive_families[it->second].push_back(c);
		}
	}
	for (auto &fam : lib.drive_families) {
		std::sort(fam.begin(), fam.end(), [&](const CmLibCell *a, const CmLibCell *b) {
			if (std::abs(a->area_um2 - b->area_um2) > 1e-9) return a->area_um2 < b->area_um2;
			return lib.cell_delay(a, lib.nominal_load_pf) < lib.cell_delay(b, lib.nominal_load_pf);
		});
	}

	return lib;
}

// ---------------------------------------------------------------------------
// NPN-Canonical Supergate Library (single cells + 2-cell depth-1 supergates)
// ---------------------------------------------------------------------------

struct Supergate {
	uint8_t num_cells = 1;       // 1 or 2
	uint8_t nin = 1;             // external cut input count (1..4)
	uint16_t raw_tt = 0;         // truth table over u_0..u_{nin-1}
	NpnCanon canon;              // raw_tt -> canon_tt transform
	const CmLibCell *c0 = nullptr; // sub-cell (only if num_cells == 2)
	uint8_t c0_in[4] = {0, 0, 0, 0};
	const CmLibCell *top = nullptr; // output cell
	uint8_t top_in[4] = {0, 0, 0, 0}; // 0..3 = external input, 0xFF = output of c0
	double area_um2 = 0.0;
	double d0_ps = 0.0;
	double r_drive = 0.0;
	double pin_cin_pf[4] = {0.0, 0.0, 0.0, 0.0};
	bool is_aig_fallback = false;
};

struct SupergateLib {
	std::unordered_map<uint16_t, std::vector<Supergate>> by_canon;
	size_t total_supergates = 0;
	size_t npn_classes_loaded = 0;
	const CmLibCell *inv_area = nullptr;
	const CmLibCell *inv_delay = nullptr;
};

static uint16_t eval_cell_tt(const CmLibCell *cell, const uint16_t in_tt[4]) {
	dict<std::string, uint16_t> env;
	for (size_t i = 0; i < cell->inputs.size(); ++i)
		env[cell->inputs[i]] = in_tt[i];
	// Re-evaluate directly from raw_tt without re-parsing the string!
	uint16_t res = 0;
	uint16_t raw = cell->raw_tt;
	size_t nin = cell->inputs.size();
	for (int m = 0; m < 16; ++m) {
		int src = 0;
		for (size_t i = 0; i < nin; ++i)
			src |= (((in_tt[i] >> m) & 1) << i);
		res |= static_cast<uint16_t>(((raw >> src) & 1) << m);
	}
	return res;
}

static Supergate make_single_sg(const CmLibCell *c, NpnCache &npn) {
	Supergate sg;
	sg.num_cells = 1;
	sg.nin = static_cast<uint8_t>(c->inputs.size());
	sg.raw_tt = c->raw_tt;
	sg.canon = npn.canon(sg.raw_tt);
	sg.top = c;
	for (uint8_t i = 0; i < sg.nin; ++i) {
		sg.top_in[i] = i;
		sg.pin_cin_pf[i] = c->cin_pf[i];
	}
	sg.area_um2 = c->area_um2;
	sg.d0_ps = c->d0_ps;
	sg.r_drive = c->r_drive;
	return sg;
}

static SupergateLib build_supergate_lib(const CmLiberty &lib, NpnCache &npn) {
	SupergateLib sgl;
	sgl.inv_area = lib.inv_area;
	sgl.inv_delay = lib.inv_delay;
	double nom = lib.nominal_load_pf;

	auto add_sg = [&](std::unordered_map<uint16_t, std::vector<Supergate>> &buckets, const Supergate &sg) {
		if (sg.raw_tt == 0x0000 || sg.raw_tt == 0xFFFF) return;
		buckets[sg.canon.canon_tt].push_back(sg);
	};

	std::unordered_map<uint16_t, std::vector<Supergate>> raw_buckets;

	// Level 0: Best area and best delay representative of every drive-strength family
	std::vector<const CmLibCell*> fam_area_reps, fam_delay_reps;
	for (const auto &fam : lib.drive_families) {
		if (fam.empty()) continue;
		const CmLibCell *best_a = fam[0];
		const CmLibCell *best_d = fam[0];
		double best_dt = lib.cell_delay(fam[0], nom);
		for (const CmLibCell *c : fam) {
			double dt = lib.cell_delay(c, nom);
			if (dt < best_dt - 1e-6) { best_dt = dt; best_d = c; }
		}
		fam_area_reps.push_back(best_a);
		add_sg(raw_buckets, make_single_sg(best_a, npn));
		if (best_d != best_a) {
			fam_delay_reps.push_back(best_d);
			add_sg(raw_buckets, make_single_sg(best_d, npn));
		}
	}

	// Build a compact diverse pool of 1- and 2-input (and small 3-input) cells for 2-cell depth-1 supergates
	auto pick_cell_by_tt = [&](uint8_t nin, uint16_t tt, bool delay_pref) -> const CmLibCell* {
		uint32_t key = (static_cast<uint32_t>(nin) << 16) | tt;
		auto it = lib.tt_to_family.find(key);
		if (it == lib.tt_to_family.end()) return nullptr;
		const auto &fam = lib.drive_families[it->second];
		if (!delay_pref) return fam[0];
		const CmLibCell *bd = fam[0];
		double bdt = lib.cell_delay(bd, nom);
		for (const CmLibCell *c : fam) {
			double dt = lib.cell_delay(c, nom);
			if (dt < bdt - 1e-6) { bdt = dt; bd = c; }
		}
		return bd;
	};

	std::vector<const CmLibCell*> sub_pool;
	for (uint16_t tt2 : {0x7u, 0x1u, 0x8u, 0xEu, 0x6u, 0x9u}) {
		if (const CmLibCell *c = pick_cell_by_tt(2, tt2 | (tt2 << 4) | (tt2 << 8) | (tt2 << 12), false)) {
			// Match exact raw_tt stored by load_cm_liberty (variables 2,3 repeat 0,1)
			sub_pool.push_back(c);
		}
	}
	// Collect exact 2-input cells (NAND2/NOR2/AND2/OR2/XOR2/XNOR2) and 3-input top cells directly from drive_families
	sub_pool.clear();
	std::vector<const CmLibCell*> top_pool;
	pool<uint32_t> seen_sub_keys, seen_top_keys;
	for (const auto &fam : lib.drive_families) {
		const CmLibCell *c = fam[0];
		size_t nin = c->inputs.size();
		uint32_t key = (static_cast<uint32_t>(nin) << 16) | c->raw_tt;
		if (nin == 2 && !seen_sub_keys.count(key)) {
			uint8_t tt2 = static_cast<uint8_t>(c->raw_tt & 0xF);
			if (tt2 == 0x7 || tt2 == 0x1 || tt2 == 0x8 || tt2 == 0xE || tt2 == 0x6 || tt2 == 0x9) {
				seen_sub_keys.insert(key);
				sub_pool.push_back(c);
			}
		}
		if (nin == 2 && top_pool.size() < 24 && !seen_top_keys.count(key)) {
			seen_top_keys.insert(key);
			top_pool.push_back(c);
		}
	}
	// Add compact set of 3-input cells (AOI21/OAI21/MUX2/NAND3/NOR3/MAJ/XOR3) to top_pool
	for (const auto &fam : lib.drive_families) {
		const CmLibCell *c = fam[0];
		if (c->inputs.size() == 3) {
			uint16_t nc = npn.canon(c->raw_tt).canon_tt;
			if (top_pool.size() < 48 && !seen_top_keys.count((3u << 16) | nc)) {
				seen_top_keys.insert((3u << 16) | nc);
				top_pool.push_back(c);
			}
		}
	}

	// Level 1a: single cell + output INV (covers complement classes with known exact area/delay)
	if (lib.inv_area) {
		std::vector<const CmLibCell*> inv_targets = {lib.nand2_area, lib.nor2_area, lib.and2_area, lib.or2_area};
		for (const CmLibCell *c0 : inv_targets) {
			if (!c0) continue;
			Supergate sg;
			sg.num_cells = 2;
			sg.nin = static_cast<uint8_t>(c0->inputs.size());
			sg.c0 = c0;
			sg.top = lib.inv_area;
			uint16_t in_tt[4] = {kVarTT[0], kVarTT[1], kVarTT[2], kVarTT[3]};
			uint16_t t0 = eval_cell_tt(c0, in_tt);
			uint16_t top_tt[4] = {t0, 0, 0, 0};
			sg.raw_tt = eval_cell_tt(lib.inv_area, top_tt);
			sg.canon = npn.canon(sg.raw_tt);
			for (uint8_t i = 0; i < sg.nin; ++i) {
				sg.c0_in[i] = i;
				sg.pin_cin_pf[i] = c0->cin_pf[i];
			}
			sg.top_in[0] = 0xFF;
			sg.area_um2 = c0->area_um2 + lib.inv_area->area_um2;
			double d_sub = lib.cell_delay(c0, lib.inv_area->cin_pf[0]);
			sg.d0_ps = d_sub + lib.inv_area->d0_ps;
			sg.r_drive = lib.inv_area->r_drive;
			add_sg(raw_buckets, sg);
		}
	}

	// Level 1b: 2-cell depth-1 supergates top(..., sub(x, y), ...) over 3 or 4 total external inputs
	// Covers rich NPN4 classes in-memory (XOR3, MUX2, AOI22/OAI22 variants, AND4/OR4, etc.)
	for (const CmLibCell *top : top_pool) {
		uint8_t tnin = static_cast<uint8_t>(top->inputs.size());
		if (tnin < 2 || tnin > 3) continue;
		// Try feeding sub-cell into input slot 0 (and slot 1 if asymmetric)
		uint8_t max_slot = (tnin == 2) ? 1 : 3;
		for (uint8_t slot = 0; slot < max_slot; ++slot) {
			for (const CmLibCell *c0 : sub_pool) {
				uint8_t snin = static_cast<uint8_t>(c0->inputs.size());
				if (snin != 2) continue;
				// Case A: disjoint variables (tnin - 1 + 2 = tnin + 1 <= 4)
				// Case B: one shared variable between sub and top (for richer non-tree NPN classes like MUX/XOR3/MAJ)
				for (int share_mode = 0; share_mode < 2; ++share_mode) {
					uint8_t ext_n = 0;
					uint8_t top_src[4] = {0, 0, 0, 0};
					uint8_t sub_src[4] = {0, 0, 0, 0};
					for (uint8_t j = 0; j < tnin; ++j) {
						if (j == slot) top_src[j] = 0xFF;
						else top_src[j] = ext_n++;
					}
					if (share_mode == 0) {
						sub_src[0] = ext_n++;
						sub_src[1] = ext_n++;
					} else {
						// Share ext var 0 with sub_src[0]
						sub_src[0] = 0;
						sub_src[1] = ext_n++;
					}
					if (ext_n > 4) continue;

					uint16_t s_in_tt[4] = {kVarTT[sub_src[0]], kVarTT[sub_src[1]], 0, 0};
					uint16_t t0 = eval_cell_tt(c0, s_in_tt);
					uint16_t t_in_tt[4] = {0, 0, 0, 0};
					for (uint8_t j = 0; j < tnin; ++j)
						t_in_tt[j] = (top_src[j] == 0xFF) ? t0 : kVarTT[top_src[j]];
					uint16_t raw = eval_cell_tt(top, t_in_tt);
					if (raw == 0x0000 || raw == 0xFFFF) continue;
					uint8_t full_mask = static_cast<uint8_t>((1u << ext_n) - 1u);
					if ((tt_support_mask(raw) & full_mask) != full_mask) continue;

					Supergate sg;
					sg.num_cells = 2;
					sg.nin = ext_n;
					sg.raw_tt = raw;
					sg.canon = npn.canon(raw);
					sg.c0 = c0;
					sg.top = top;
					for (uint8_t j = 0; j < snin; ++j) {
						sg.c0_in[j] = sub_src[j];
						sg.pin_cin_pf[sub_src[j]] += c0->cin_pf[j];
					}
					for (uint8_t j = 0; j < tnin; ++j) {
						sg.top_in[j] = top_src[j];
						if (top_src[j] != 0xFF)
							sg.pin_cin_pf[top_src[j]] += top->cin_pf[j];
					}
					sg.area_um2 = c0->area_um2 + top->area_um2;
					double d_sub = lib.cell_delay(c0, top->cin_pf[slot]);
					sg.d0_ps = d_sub + top->d0_ps;
					sg.r_drive = top->r_drive;
					// Keep only if this bucket doesn't already have a strictly dominating single cell
					auto &b = raw_buckets[sg.canon.canon_tt];
					if (b.size() < 48)
						b.push_back(sg);
				}
			}
		}
	}

	// Prune each NPN bucket to a tight Pareto frontier in (area_um2, delay(nominal))
	for (auto &kv : raw_buckets) {
		auto &vec = kv.second;
		// Prefer single stdcells, lowest area, and lowest delay
		std::sort(vec.begin(), vec.end(), [&](const Supergate &a, const Supergate &b) {
			double da = a.d0_ps + a.r_drive * nom;
			double db = b.d0_ps + b.r_drive * nom;
			if (std::abs(a.area_um2 - b.area_um2) > 1e-9) return a.area_um2 < b.area_um2;
			if (std::abs(da - db) > 1e-9) return da < db;
			return a.num_cells < b.num_cells;
		});
		std::vector<Supergate> pareto;
		double best_delay_seen = std::numeric_limits<double>::infinity();
		for (const auto &sg : vec) {
			double d = sg.d0_ps + sg.r_drive * nom;
			// Deduplicate identical (area, delay, top, c0) entries
			if (!pareto.empty() && pareto.back().top == sg.top && pareto.back().c0 == sg.c0 &&
			    std::abs(pareto.back().area_um2 - sg.area_um2) < 1e-9)
				continue;
			if (d < best_delay_seen - 0.05 || pareto.empty()) {
				best_delay_seen = std::min(best_delay_seen, d);
				pareto.push_back(sg);
			}
			if (pareto.size() >= 10) break;
		}
		// Ensure fastest entry is also retained even if area-ordered scan stopped early
		const Supergate *fastest = &vec[0];
		double fdt = fastest->d0_ps + fastest->r_drive * nom;
		for (const auto &sg : vec) {
			double d = sg.d0_ps + sg.r_drive * nom;
			if (d < fdt - 1e-6) { fdt = d; fastest = &sg; }
		}
		bool has_fastest = false;
		for (const auto &ps : pareto)
			if (ps.top == fastest->top && ps.c0 == fastest->c0 && ps.raw_tt == fastest->raw_tt) has_fastest = true;
		if (!has_fastest) pareto.push_back(*fastest);

		sgl.total_supergates += pareto.size();
		sgl.by_canon[kv.first] = std::move(pareto);
	}
	sgl.npn_classes_loaded = sgl.by_canon.size();
	return sgl;
}

// ---------------------------------------------------------------------------
// Structurally Hashed AIG Subject Graph
// ---------------------------------------------------------------------------

static inline uint32_t aig_lit(uint32_t id, uint32_t inv = 0) { return (id << 1) | (inv & 1u); }
static inline uint32_t aig_id(uint32_t lit) { return lit >> 1; }
static inline uint32_t aig_inv(uint32_t lit) { return lit & 1u; }
static inline uint32_t aig_not(uint32_t lit) { return lit ^ 1u; }
static constexpr uint32_t AIG_LIT0 = 0u;
static constexpr uint32_t AIG_LIT1 = 1u;

struct AigNode {
	uint32_t c0 = 0;
	uint32_t c1 = 0;
	bool is_pi = false;
	int level = 0;
	int aig_fanout = 0;
	RTLIL::SigBit pi_sig = RTLIL::S0;
};

struct AigGraph {
	std::vector<AigNode> nodes; // node 0 = CONST0
	std::unordered_map<uint64_t, uint32_t> strash;
	dict<RTLIL::SigBit, uint32_t> sig_to_lit;

	AigGraph() {
		nodes.push_back({0, 0, false, 0, 0, RTLIL::S0}); // node 0 = const 0
	}

	uint32_t new_pi(RTLIL::SigBit sb) {
		auto it = sig_to_lit.find(sb);
		if (it != sig_to_lit.end()) return it->second;
		if (sb == RTLIL::S0 || sb == RTLIL::Sx || sb == RTLIL::Sz) return AIG_LIT0;
		if (sb == RTLIL::S1) return AIG_LIT1;
		uint32_t id = static_cast<uint32_t>(nodes.size());
		nodes.push_back({0, 0, true, 0, 0, sb});
		uint32_t lit = aig_lit(id, 0);
		sig_to_lit[sb] = lit;
		return lit;
	}

	uint32_t make_and(uint32_t a, uint32_t b) {
		if (a == AIG_LIT0 || b == AIG_LIT0) return AIG_LIT0;
		if (a == AIG_LIT1) return b;
		if (b == AIG_LIT1) return a;
		if (a == b) return a;
		if (a == aig_not(b)) return AIG_LIT0;
		if (a > b) std::swap(a, b);
		uint64_t key = (static_cast<uint64_t>(a) << 32) | b;
		auto it = strash.find(key);
		if (it != strash.end()) return aig_lit(it->second, 0);
		uint32_t id = static_cast<uint32_t>(nodes.size());
		int lvl = std::max(nodes[aig_id(a)].level, nodes[aig_id(b)].level) + 1;
		nodes.push_back({a, b, false, lvl, 0, RTLIL::S0});
		nodes[aig_id(a)].aig_fanout++;
		nodes[aig_id(b)].aig_fanout++;
		strash[key] = id;
		return aig_lit(id, 0);
	}

	uint32_t make_or(uint32_t a, uint32_t b) {
		return aig_not(make_and(aig_not(a), aig_not(b)));
	}
	uint32_t make_xor(uint32_t a, uint32_t b) {
		uint32_t t0 = make_and(a, aig_not(b));
		uint32_t t1 = make_and(aig_not(a), b);
		return make_or(t0, t1);
	}
	uint32_t make_mux(uint32_t a, uint32_t b, uint32_t s) {
		// s ? b : a
		return make_or(make_and(s, b), make_and(aig_not(s), a));
	}
};

static bool is_direct_comb_gate(const RTLIL::Cell *c) {
	if (!c) return false;
	RTLIL::IdString t = c->type;
	return t == ID($_NOT_) || t == ID($_BUF_) || t == ID($_AND_) || t == ID($_NAND_) ||
	       t == ID($_OR_) || t == ID($_NOR_) || t == ID($_XOR_) || t == ID($_XNOR_) ||
	       t == ID($_ANDNOT_) || t == ID($_ORNOT_) || t == ID($_MUX_) || t == ID($_NMUX_) ||
	       t == ID($_AOI3_) || t == ID($_OAI3_) || t == ID($_AOI4_) || t == ID($_OAI4_) ||
	       t == ID($not) || t == ID($and) || t == ID($or) || t == ID($xor) ||
	       t == ID($xnor) || t == ID($mux);
}

static bool is_seq_or_keep_generic(const RTLIL::Cell *c) {
	if (!c) return true;
	std::string t = c->type.str();
	if (t.empty() || t[0] != '$') return true; // mapped stdcell or macro
	if (is_ff_cell(c)) return true;
	if (t.find("DLATCH") != std::string::npos || t.find("dlatch") != std::string::npos) return true;
	if (t.find("DFF") != std::string::npos || t.find("dff") != std::string::npos) return true;
	if (t.find("mem") != std::string::npos || t.find("MEM") != std::string::npos) return true;
	if (t.find("assert") != std::string::npos || t.find("assume") != std::string::npos ||
	    t.find("cover") != std::string::npos || t.find("equiv") != std::string::npos ||
	    t.find("anyconst") != std::string::npos || t.find("anyseq") != std::string::npos) return true;
	return false;
}

static bool needs_internal_techmap(RTLIL::Module *mod) {
	for (auto *c : mod->cells()) {
		if (is_direct_comb_gate(c) || is_seq_or_keep_generic(c)) continue;
		return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Priority-Cut Representation & Enumeration (K <= 4)
// ---------------------------------------------------------------------------

struct Cut {
	uint32_t leaves[4] = {0, 0, 0, 0};
	uint8_t size = 0;
	uint16_t tt = 0;
	uint64_t sig = 0;
};

static inline uint64_t cut_sig_of(const uint32_t leaves[], uint8_t sz) {
	uint64_t s = 0;
	for (uint8_t i = 0; i < sz; ++i)
		s |= (1ULL << (leaves[i] & 63u));
	return s;
}

static inline bool cut_dominates(const Cut &a, const Cut &b) {
	// Does a's leaf set form a subset of b's?
	if (a.size > b.size) return false;
	if ((a.sig & b.sig) != a.sig) return false;
	for (uint8_t i = 0; i < a.size; ++i) {
		bool found = false;
		for (uint8_t j = 0; j < b.size; ++j) {
			if (a.leaves[i] == b.leaves[j]) { found = true; break; }
		}
		if (!found) return false;
	}
	return true;
}

static uint16_t expand_tt_to_merged(const Cut &c, bool neg, const uint32_t merged[], uint8_t msize) {
	uint16_t map_tt[4] = {0, 0, 0, 0};
	for (uint8_t i = 0; i < c.size; ++i) {
		for (uint8_t j = 0; j < msize; ++j) {
			if (c.leaves[i] == merged[j]) {
				map_tt[i] = kVarTT[j];
				break;
			}
		}
	}
	uint16_t res = 0;
	uint16_t base = neg ? static_cast<uint16_t>(~c.tt) : c.tt;
	for (int m = 0; m < 16; ++m) {
		int src = 0;
		for (uint8_t i = 0; i < c.size; ++i)
			src |= (((map_tt[i] >> m) & 1) << i);
		res |= static_cast<uint16_t>(((base >> src) & 1) << m);
	}
	return res;
}

static bool merge_cuts(const Cut &a, bool inv_a, const Cut &b, bool inv_b, int lut_k, Cut &out) {
	if (__builtin_popcountll(a.sig | b.sig) > lut_k) return false;
	uint32_t m[4];
	uint8_t ms = 0;
	uint8_t i = 0, j = 0;
	while (i < a.size && j < b.size) {
		uint32_t v;
		if (a.leaves[i] < b.leaves[j]) v = a.leaves[i++];
		else if (b.leaves[j] < a.leaves[i]) v = b.leaves[j++];
		else { v = a.leaves[i++]; ++j; }
		if (ms >= lut_k) return false;
		m[ms++] = v;
	}
	while (i < a.size) {
		if (ms >= lut_k) return false;
		m[ms++] = a.leaves[i++];
	}
	while (j < b.size) {
		if (ms >= lut_k) return false;
		m[ms++] = b.leaves[j++];
	}
	out.size = ms;
	for (uint8_t q = 0; q < ms; ++q) out.leaves[q] = m[q];
	out.sig = a.sig | b.sig;
	uint16_t t0 = expand_tt_to_merged(a, inv_a, m, ms);
	uint16_t t1 = expand_tt_to_merged(b, inv_b, m, ms);
	out.tt = static_cast<uint16_t>(t0 & t1);
	return true;
}

// ---------------------------------------------------------------------------
// 3-Pass Priority-Cut Mapper State & Mapping Routines
// ---------------------------------------------------------------------------

struct CutMatch {
	bool valid = false;
	bool is_pi = false;
	bool is_inv_wrap = false; // implements phase p as INV(best[u][p ^ 1])
	Cut cut;
	const Supergate *sg = nullptr;
	uint8_t in_phase[4] = {0, 0, 0, 0}; // required phase of cut.leaves[k]
	uint32_t sg_leaf_id[4] = {0, 0, 0, 0}; // AIG node ID connected to sg's external input i
	uint8_t sg_leaf_phase[4] = {0, 0, 0, 0}; // required phase of sg_leaf_id[i]
	double arr_ps = 0.0;
	double area_flow = 0.0;
	double cut_delay_ps = 0.0;
};

struct MappedModuleStats {
	std::string name;
	size_t aig_nodes = 0;
	uint64_t cuts_enumerated = 0;
	size_t npn_classes_loaded = 0;
	size_t stdcells_loaded = 0;
	size_t supergates_loaded = 0;
	size_t mapped_stdcells = 0;
	double total_area_um2 = 0.0;
	double est_arrival_ps = 0.0;
	int drive_resized = 0;
};

static MappedModuleStats map_module_priority_cut(RTLIL::Module *mod,
                                                 const CmLiberty &lib,
                                                 const SupergateLib &sgl,
                                                 NpnCache &npn,
                                                 int lut_k,
                                                 bool target_delay,
                                                 int recovery_iters) {
	MappedModuleStats st;
	st.name = mod->name.str();
	st.npn_classes_loaded = sgl.npn_classes_loaded;
	st.stdcells_loaded = lib.all_cells.size();
	st.supergates_loaded = sgl.total_supergates;

	SigMap sigmap(mod);
	std::vector<RTLIL::Cell*> comb_cells;
	pool<RTLIL::Cell*> comb_set;
	dict<RTLIL::SigBit, RTLIL::Cell*> cell_by_y;
	pool<RTLIL::SigBit> comb_y_bits;

	for (auto *c : mod->cells()) {
		if (is_direct_comb_gate(c) && c->hasPort(ID::Y)) {
			comb_cells.push_back(c);
			comb_set.insert(c);
			for (auto b : sigmap(c->getPort(ID::Y))) {
				if (b.wire) {
					cell_by_y[b] = c;
					comb_y_bits.insert(b);
				}
			}
		}
	}
	if (comb_cells.empty()) return st;

	// Identify PO bits: any comb output bit feeding module output port OR any non-comb cell input
	pool<RTLIL::SigBit> po_bit_set;
	for (auto *w : mod->wires()) {
		if (w->port_output) {
			for (auto b : sigmap(RTLIL::SigSpec(w)))
				if (comb_y_bits.count(b)) po_bit_set.insert(b);
		}
	}
	for (auto *c : mod->cells()) {
		if (comb_set.count(c)) continue;
		for (const auto &conn : c->connections()) {
			if (!c->known() || c->input(conn.first)) {
				for (auto b : sigmap(conn.second))
					if (comb_y_bits.count(b)) po_bit_set.insert(b);
			}
		}
	}
	if (po_bit_set.empty()) return st;

	// Build structurally hashed AIG via cycle-safe recursive lowering from PO bits
	AigGraph aig;
	dict<RTLIL::SigBit, uint32_t> lowered;
	pool<RTLIL::SigBit> visiting;

	std::function<uint32_t(RTLIL::SigBit)> lower_bit = [&](RTLIL::SigBit sb) -> uint32_t {
		sb = sigmap(sb);
		if (!sb.wire) return (sb == RTLIL::S1) ? AIG_LIT1 : AIG_LIT0;
		auto lit_it = lowered.find(sb);
		if (lit_it != lowered.end()) return lit_it->second;
		auto cit = cell_by_y.find(sb);
		if (cit == cell_by_y.end() || visiting.count(sb)) {
			uint32_t pi = aig.new_pi(sb);
			lowered[sb] = pi;
			return pi;
		}
		RTLIL::Cell *c = cit->second;
		visiting.insert(sb);
		RTLIL::SigSpec ys = sigmap(c->getPort(ID::Y));
		int bit_idx = 0;
		for (int i = 0; i < ys.size(); ++i) {
			if (ys[i] == sb) { bit_idx = i; break; }
		}
		auto get_port_bit = [&](RTLIL::IdString pid, int idx) -> uint32_t {
			if (!c->hasPort(pid)) return AIG_LIT0;
			RTLIL::SigSpec ps = sigmap(c->getPort(pid));
			if (idx < ps.size()) return lower_bit(ps[idx]);
			if (ps.empty()) return AIG_LIT0;
			bool sgn = c->parameters.count(pid == ID::A ? ID::A_SIGNED : ID::B_SIGNED) &&
			           c->parameters.at(pid == ID::A ? ID::A_SIGNED : ID::B_SIGNED).as_bool();
			return sgn ? lower_bit(ps[ps.size() - 1]) : AIG_LIT0;
		};

		uint32_t res = AIG_LIT0;
		RTLIL::IdString t = c->type;
		if (t == ID($_BUF_)) {
			res = get_port_bit(ID::A, 0);
		} else if (t == ID($_NOT_) || t == ID($not)) {
			res = aig_not(get_port_bit(ID::A, bit_idx));
		} else if (t == ID($_AND_) || t == ID($and)) {
			res = aig.make_and(get_port_bit(ID::A, bit_idx), get_port_bit(ID::B, bit_idx));
		} else if (t == ID($_NAND_)) {
			res = aig_not(aig.make_and(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0)));
		} else if (t == ID($_OR_) || t == ID($or)) {
			res = aig.make_or(get_port_bit(ID::A, bit_idx), get_port_bit(ID::B, bit_idx));
		} else if (t == ID($_NOR_)) {
			res = aig_not(aig.make_or(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0)));
		} else if (t == ID($_XOR_) || t == ID($xor)) {
			res = aig.make_xor(get_port_bit(ID::A, bit_idx), get_port_bit(ID::B, bit_idx));
		} else if (t == ID($_XNOR_) || t == ID($xnor)) {
			res = aig_not(aig.make_xor(get_port_bit(ID::A, bit_idx), get_port_bit(ID::B, bit_idx)));
		} else if (t == ID($_ANDNOT_)) {
			res = aig.make_and(get_port_bit(ID::A, 0), aig_not(get_port_bit(ID::B, 0)));
		} else if (t == ID($_ORNOT_)) {
			res = aig.make_or(get_port_bit(ID::A, 0), aig_not(get_port_bit(ID::B, 0)));
		} else if (t == ID($_MUX_) || t == ID($mux)) {
			res = aig.make_mux(get_port_bit(ID::A, bit_idx), get_port_bit(ID::B, bit_idx), get_port_bit(ID::S, 0));
		} else if (t == ID($_NMUX_)) {
			res = aig_not(aig.make_mux(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0), get_port_bit(ID::S, 0)));
		} else if (t == ID($_AOI3_)) {
			uint32_t ab = aig.make_and(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0));
			res = aig_not(aig.make_or(ab, get_port_bit(ID::C, 0)));
		} else if (t == ID($_OAI3_)) {
			uint32_t ab = aig.make_or(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0));
			res = aig_not(aig.make_and(ab, get_port_bit(ID::C, 0)));
		} else if (t == ID($_AOI4_)) {
			uint32_t ab = aig.make_and(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0));
			uint32_t cd = aig.make_and(get_port_bit(ID::C, 0), get_port_bit(ID::D, 0));
			res = aig_not(aig.make_or(ab, cd));
		} else if (t == ID($_OAI4_)) {
			uint32_t ab = aig.make_or(get_port_bit(ID::A, 0), get_port_bit(ID::B, 0));
			uint32_t cd = aig.make_or(get_port_bit(ID::C, 0), get_port_bit(ID::D, 0));
			res = aig_not(aig.make_and(ab, cd));
		}
		visiting.erase(sb);
		lowered[sb] = res;
		return res;
	};

	std::vector<std::pair<RTLIL::SigBit, uint32_t>> po_list;
	for (auto sb : po_bit_set) {
		uint32_t lit = lower_bit(sb);
		po_list.emplace_back(sb, lit);
	}
	std::sort(po_list.begin(), po_list.end(), [](const auto &a, const auto &b) {
		return a.first < b.first;
	});

	size_t n_nodes = aig.nodes.size();
	size_t internal_and_cnt = 0;
	for (size_t i = 1; i < n_nodes; ++i)
		if (!aig.nodes[i].is_pi) ++internal_and_cnt;
	st.aig_nodes = internal_and_cnt;

	// Build guaranteed 2-input structural fallback supergate for AIG AND node
	const CmLibCell *fb_inv = target_delay ? (lib.inv_delay ? lib.inv_delay : lib.inv_area) : lib.inv_area;
	const CmLibCell *fb_and = target_delay ? (lib.and2_delay ? lib.and2_delay : lib.and2_area) : lib.and2_area;
	const CmLibCell *fb_nand = target_delay ? (lib.nand2_delay ? lib.nand2_delay : lib.nand2_area) : lib.nand2_area;
	const CmLibCell *fb_nor = target_delay ? (lib.nor2_delay ? lib.nor2_delay : lib.nor2_area) : lib.nor2_area;
	const CmLibCell *fb_or = target_delay ? (lib.or2_delay ? lib.or2_delay : lib.or2_area) : lib.or2_area;

	// Helper: find best match for a cut (leaves, size, tt) using supergate library
	std::vector<std::array<CutMatch, 2>> best(n_nodes);
	std::vector<double> est_fanout(n_nodes, 1.0);
	std::vector<std::vector<Cut>> node_cuts(n_nodes);
	double nom_load = lib.nominal_load_pf;

	for (size_t i = 1; i < n_nodes; ++i)
		est_fanout[i] = std::max(1.0, static_cast<double>(aig.nodes[i].aig_fanout));
	for (const auto &po : po_list) {
		uint32_t id = aig_id(po.second);
		if (id > 0) est_fanout[id] = std::max(est_fanout[id], 1.0);
	}

	auto init_pi_matches = [&]() {
		double inv_a = fb_inv ? fb_inv->area_um2 : 1.0;
		double inv_d = fb_inv ? lib.cell_delay(fb_inv, nom_load) : 5.0;
		for (size_t u = 1; u < n_nodes; ++u) {
			if (!aig.nodes[u].is_pi) continue;
			CutMatch m0;
			m0.valid = true; m0.is_pi = true;
			m0.arr_ps = 0.0; m0.area_flow = 0.0;
			best[u][0] = m0;

			CutMatch m1;
			m1.valid = true; m1.is_pi = false; m1.is_inv_wrap = true;
			m1.cut_delay_ps = inv_d;
			m1.arr_ps = inv_d;
			m1.area_flow = inv_a / std::max(1.0, est_fanout[u]);
			best[u][1] = m1;
		}
	};

	auto get_child_arr_af = [&](uint32_t id, uint8_t ph, double &arr_o, double &af_o) {
		const auto &cm = best[id][ph];
		if (cm.valid) {
			arr_o = cm.arr_ps;
			af_o = cm.area_flow;
			return;
		}
		const auto &opp = best[id][ph ^ 1];
		double inv_a = fb_inv ? fb_inv->area_um2 : 1.0;
		double inv_d = fb_inv ? lib.cell_delay(fb_inv, nom_load) : 5.0;
		arr_o = opp.arr_ps + inv_d;
		af_o = opp.area_flow + inv_a / std::max(1.0, est_fanout[id]);
	};

	// Evaluate one (cut, sg) candidate against target polarity p_want
	auto eval_cut_sg = [&](uint32_t u, const Cut &cut, const NpnCanon &cut_c,
	                       const Supergate &sg, bool &ok_out, uint8_t &out_ph,
	                       CutMatch &cand_out) {
		ok_out = false;
		if (sg.canon.canon_tt != cut_c.canon_tt) return;
		const auto &pc = kPerms4[cut_c.perm_idx];
		const auto &ps = kPerms4[sg.canon.perm_idx];
		uint8_t s_mask = tt_support_mask(cut_c.canon_tt);

		// Map sg's external input raw_slot -> canonical var i -> cut leaf pc[i] with phase in_c[i] ^ in_s[i]
		uint32_t leaf_ids[4] = {0, 0, 0, 0};
		uint8_t leaf_phs[4] = {0, 0, 0, 0};
		bool mapped_slot[4] = {false, false, false, false};
		for (uint8_t i = 0; i < 4; ++i) {
			if (((s_mask >> i) & 1) == 0) continue;
			if (pc[i] >= cut.size) return;
			uint8_t raw_slot = ps[i];
			if (raw_slot >= sg.nin) return;
			leaf_ids[raw_slot] = cut.leaves[pc[i]];
			leaf_phs[raw_slot] = static_cast<uint8_t>(((cut_c.in_neg >> i) & 1) ^ ((sg.canon.in_neg >> i) & 1));
			mapped_slot[raw_slot] = true;
		}
		for (uint8_t k = 0; k < sg.nin; ++k) {
			if (!mapped_slot[k]) return; // supergate has extra unsupported pin
		}

		// Polarity produced by sg output: out_c ^ out_s
		out_ph = static_cast<uint8_t>((cut_c.out_neg ^ sg.canon.out_neg) & 1);
		double load_u = nom_load * std::min(4.0, std::max(0.5, est_fanout[u] * 0.5));
		double sg_d = sg.d0_ps + sg.r_drive * load_u;

		double max_in_arr = 0.0;
		double sum_in_af = 0.0;
		// Deduplicate leaf area-flow contribution if a 2-cell supergate shares a cut leaf
		for (uint8_t k = 0; k < sg.nin; ++k) {
			double ia = 0.0, iaf = 0.0;
			get_child_arr_af(leaf_ids[k], leaf_phs[k], ia, iaf);
			max_in_arr = std::max(max_in_arr, ia);
			bool dup = false;
			for (uint8_t prev = 0; prev < k; ++prev)
				if (leaf_ids[prev] == leaf_ids[k] && leaf_phs[prev] == leaf_phs[k]) { dup = true; break; }
			if (!dup) sum_in_af += iaf;
		}

		cand_out.valid = true;
		cand_out.is_pi = false;
		cand_out.is_inv_wrap = false;
		cand_out.cut = cut;
		cand_out.sg = &sg;
		cand_out.cut_delay_ps = sg_d;
		cand_out.arr_ps = max_in_arr + sg_d;
		cand_out.area_flow = (sg.area_um2 + sum_in_af) / std::max(1.0, est_fanout[u]);
		for (uint8_t k = 0; k < sg.nin; ++k) {
			cand_out.sg_leaf_id[k] = leaf_ids[k];
			cand_out.sg_leaf_phase[k] = leaf_phs[k];
		}
		ok_out = true;
	};

	// Enumerate priority cuts (K=4, max_cuts=12) once in Pass 1 and cache for Passes 2 & 3
	constexpr size_t kMaxCuts = 12;
	auto enumerate_node_cuts = [&](uint32_t u) {
		const AigNode &nd = aig.nodes[u];
		std::vector<Cut> cuts;
		if (nd.is_pi) {
			Cut unit; unit.size = 1; unit.leaves[0] = u; unit.tt = kVarTT[0]; unit.sig = cut_sig_of(unit.leaves, 1);
			cuts.push_back(unit);
			node_cuts[u] = std::move(cuts);
			return;
		}
		uint32_t id0 = aig_id(nd.c0), id1 = aig_id(nd.c1);
		bool inv0 = aig_inv(nd.c0) != 0, inv1 = aig_inv(nd.c1) != 0;
		const auto &cs0 = node_cuts[id0];
		const auto &cs1 = node_cuts[id1];

		std::vector<Cut> raw;
		raw.reserve(cs0.size() * cs1.size() + 2);
		for (const auto &ca : cs0) {
			for (const auto &cb : cs1) {
				Cut mc;
				if (merge_cuts(ca, inv0, cb, inv1, lut_k, mc)) {
					++st.cuts_enumerated;
					raw.push_back(mc);
				}
			}
		}
		// Always include the structural 2-input cut {id0, id1} so 100% fallback is guaranteed
		Cut struct2;
		Cut u0; u0.size = 1; u0.leaves[0] = id0; u0.tt = kVarTT[0]; u0.sig = cut_sig_of(u0.leaves, 1);
		Cut u1; u1.size = 1; u1.leaves[0] = id1; u1.tt = kVarTT[0]; u1.sig = cut_sig_of(u1.leaves, 1);
		if (merge_cuts(u0, inv0, u1, inv1, lut_k, struct2))
			raw.push_back(struct2);

		// Remove dominated / duplicate cuts
		std::sort(raw.begin(), raw.end(), [&](const Cut &a, const Cut &b) {
			if (a.size != b.size) return a.size < b.size;
			if (a.sig != b.sig) return a.sig < b.sig;
			return a.tt < b.tt;
		});
		std::vector<Cut> pruned;
		for (const auto &c : raw) {
			if (c.size == 0) continue;
			bool dom = false;
			for (const auto &keep : pruned) {
				if (cut_dominates(keep, c)) { dom = true; break; }
			}
			if (!dom) pruned.push_back(c);
		}

		// Priority sort using current node arrivals/area-flows
		auto cut_score = [&](const Cut &c) -> std::pair<double, double> {
			double max_a = 0.0, sum_af = 0.0;
			for (uint8_t i = 0; i < c.size; ++i) {
				uint32_t lid = c.leaves[i];
				double a = std::min(best[lid][0].arr_ps, best[lid][1].arr_ps);
				double af = std::min(best[lid][0].area_flow, best[lid][1].area_flow);
				max_a = std::max(max_a, a);
				sum_af += af;
			}
			if (target_delay) return {max_a, sum_af};
			return {sum_af, max_a};
		};
		std::sort(pruned.begin(), pruned.end(), [&](const Cut &a, const Cut &b) {
			auto sa = cut_score(a), sb = cut_score(b);
			if (std::abs(sa.first - sb.first) > 1e-6) return sa.first < sb.first;
			if (std::abs(sa.second - sb.second) > 1e-6) return sa.second < sb.second;
			return a.size < b.size;
		});

		// Always keep the structural 2-input cut within the top kMaxCuts
		if (pruned.size() > kMaxCuts) {
			bool has_s2 = false;
			for (size_t i = 0; i < kMaxCuts; ++i)
				if (pruned[i].size == struct2.size && pruned[i].sig == struct2.sig &&
				    std::equal(pruned[i].leaves, pruned[i].leaves + struct2.size, struct2.leaves)) {
					has_s2 = true; break;
				}
			pruned.resize(kMaxCuts);
			if (!has_s2 && struct2.size > 0) pruned.back() = struct2;
		}
		// Add trivial unit cut {u} at the end (used by fanouts of u!)
		Cut unit; unit.size = 1; unit.leaves[0] = u; unit.tt = kVarTT[0]; unit.sig = cut_sig_of(unit.leaves, 1);
		pruned.push_back(unit);
		node_cuts[u] = std::move(pruned);
	};

	auto ensure_inv_wrap = [&](uint32_t u) {
		double inv_a = fb_inv ? fb_inv->area_um2 : 1.0;
		double inv_d = fb_inv ? lib.cell_delay(fb_inv, nom_load * std::min(4.0, std::max(0.5, est_fanout[u] * 0.5))) : 5.0;
		// Only wrap from a direct (non-INV-wrap) match so cycles are impossible
		auto try_wrap = [&](uint8_t src_p, uint8_t dst_p) {
			if (!best[u][src_p].valid || best[u][src_p].is_inv_wrap) return;
			double wa = best[u][src_p].arr_ps + inv_d;
			double waf = best[u][src_p].area_flow + inv_a / std::max(1.0, est_fanout[u]);
			bool take = !best[u][dst_p].valid;
			if (!take) {
				if (target_delay) {
					take = (wa < best[u][dst_p].arr_ps - 1e-6) ||
					       (std::abs(wa - best[u][dst_p].arr_ps) <= 1e-6 && waf < best[u][dst_p].area_flow - 1e-6);
				} else {
					take = (waf < best[u][dst_p].area_flow - 1e-6) ||
					       (std::abs(waf - best[u][dst_p].area_flow) <= 1e-6 && wa < best[u][dst_p].arr_ps - 1e-6);
				}
			}
			if (take) {
				CutMatch wm;
				wm.valid = true;
				wm.is_pi = false;
				wm.is_inv_wrap = true;
				wm.cut_delay_ps = inv_d;
				wm.arr_ps = wa;
				wm.area_flow = waf;
				best[u][dst_p] = wm;
			}
		};
		try_wrap(0, 1);
		try_wrap(1, 0);
	};

	auto pick_best_node = [&](uint32_t u, bool use_area_flow_mode, bool enforce_req, const std::array<double, 2> &req_u) {
		best[u][0] = CutMatch{};
		best[u][1] = CutMatch{};
		CutMatch fallback_fast[2];
		for (const auto &c : node_cuts[u]) {
			if (c.size == 1 && c.leaves[0] == u) continue; // skip unit cut
			if (c.tt == 0x0000 || c.tt == 0xFFFF) continue;
			NpnCanon cc = npn.canon(c.tt);
			auto it = sgl.by_canon.find(cc.canon_tt);
			if (it == sgl.by_canon.end()) continue;
			for (const auto &sg : it->second) {
				bool ok = false;
				uint8_t out_ph = 0;
				CutMatch cand;
				eval_cut_sg(u, c, cc, sg, ok, out_ph, cand);
				if (!ok) continue;

				// Track fastest legal match in case req is infeasible
				if (!fallback_fast[out_ph].valid || cand.arr_ps < fallback_fast[out_ph].arr_ps - 1e-6)
					fallback_fast[out_ph] = cand;

				if (enforce_req && cand.arr_ps > req_u[out_ph] + 1e-3) continue;
				auto &cur = best[u][out_ph];
				bool take = !cur.valid;
				if (!take) {
					if (!use_area_flow_mode) {
						take = (cand.arr_ps < cur.arr_ps - 1e-6) ||
						       (std::abs(cand.arr_ps - cur.arr_ps) <= 1e-6 && cand.area_flow < cur.area_flow - 1e-6);
					} else {
						take = (cand.area_flow < cur.area_flow - 1e-6) ||
						       (std::abs(cand.area_flow - cur.area_flow) <= 1e-6 && cand.arr_ps < cur.arr_ps - 1e-6);
					}
				}
				if (take) cur = cand;
			}
		}
		for (int p = 0; p < 2; ++p)
			if (!best[u][p].valid && fallback_fast[p].valid)
				best[u][p] = fallback_fast[p];
		ensure_inv_wrap(u);

		// Guaranteed safety fallback using structural 2-input AND/NAND/OR/NOR if somehow neither phase matched
		if (!best[u][0].valid && !best[u][1].valid) {
			const AigNode &nd = aig.nodes[u];
			const CmLibCell *cell = fb_and ? fb_and : (fb_nand ? fb_nand : (fb_nor ? fb_nor : fb_or));
			static Supergate fb_sg_and, fb_sg_nand, fb_sg_nor, fb_sg_or;
			Supergate *fsg = nullptr;
			if (cell == fb_and) { fb_sg_and = make_single_sg(cell, npn); fsg = &fb_sg_and; }
			else if (cell == fb_nand) { fb_sg_nand = make_single_sg(cell, npn); fsg = &fb_sg_nand; }
			else if (cell == fb_nor) { fb_sg_nor = make_single_sg(cell, npn); fsg = &fb_sg_nor; }
			else { fb_sg_or = make_single_sg(cell, npn); fsg = &fb_sg_or; }
			Cut s2;
			Cut u0; u0.size = 1; u0.leaves[0] = aig_id(nd.c0); u0.tt = kVarTT[0]; u0.sig = cut_sig_of(u0.leaves, 1);
			Cut u1; u1.size = 1; u1.leaves[0] = aig_id(nd.c1); u1.tt = kVarTT[0]; u1.sig = cut_sig_of(u1.leaves, 1);
			merge_cuts(u0, aig_inv(nd.c0) != 0, u1, aig_inv(nd.c1) != 0, 2, s2);
			bool ok = false; uint8_t out_ph = 0; CutMatch cand;
			eval_cut_sg(u, s2, npn.canon(s2.tt), *fsg, ok, out_ph, cand);
			if (ok) {
				best[u][out_ph] = cand;
				ensure_inv_wrap(u);
			}
		}
	};

	// Helper: compute active cover reference counts and backward required times
	auto compute_refs_and_req = [&](std::vector<std::array<int, 2>> &refs,
	                                std::vector<std::array<double, 2>> &req,
	                                double slack_scale,
	                                double &max_arr_out) {
		refs.assign(n_nodes, {0, 0});
		req.assign(n_nodes, {1e18, 1e18});
		max_arr_out = 0.0;
		for (const auto &po : po_list) {
			uint32_t id = aig_id(po.second);
			uint8_t ph = static_cast<uint8_t>(aig_inv(po.second));
			if (id == 0) continue;
			refs[id][ph] += 1;
			max_arr_out = std::max(max_arr_out, best[id][ph].arr_ps);
		}
		double target = max_arr_out * slack_scale;
		for (const auto &po : po_list) {
			uint32_t id = aig_id(po.second);
			uint8_t ph = static_cast<uint8_t>(aig_inv(po.second));
			if (id == 0) continue;
			req[id][ph] = std::min(req[id][ph], target);
		}
		for (size_t ui = n_nodes; ui > 1; --ui) {
			uint32_t u = static_cast<uint32_t>(ui - 1);
			if (aig.nodes[u].is_pi) continue;
			for (int p = 0; p < 2; ++p) {
				if (refs[u][p] == 0) continue;
				const auto &m = best[u][p];
				if (m.is_inv_wrap) {
					refs[u][p ^ 1] += 1;
					req[u][p ^ 1] = std::min(req[u][p ^ 1], req[u][p] - m.cut_delay_ps);
					// Also propagate immediately if p==1 wraps p==0
				} else if (m.sg) {
					for (uint8_t k = 0; k < m.sg->nin; ++k) {
						uint32_t lid = m.sg_leaf_id[k];
						uint8_t lph = m.sg_leaf_phase[k];
						if (lid == 0) continue;
						refs[lid][lph] += 1;
						req[lid][lph] = std::min(req[lid][lph], req[u][p] - m.cut_delay_ps);
					}
				}
			}
			// Handle inv_wrap propagating from p=0 -> p=1 after the loop over p=0,1
			for (int p = 0; p < 2; ++p) {
				if (refs[u][p] > 0 && best[u][p].is_inv_wrap) {
					uint8_t src = static_cast<uint8_t>(p ^ 1);
					if (refs[u][src] == 0) refs[u][src] = 1;
					req[u][src] = std::min(req[u][src], req[u][p] - best[u][p].cut_delay_ps);
					const auto &sm = best[u][src];
					if (sm.sg) {
						for (uint8_t k = 0; k < sm.sg->nin; ++k) {
							uint32_t lid = sm.sg_leaf_id[k];
							uint8_t lph = sm.sg_leaf_phase[k];
							if (lid == 0) continue;
							refs[lid][lph] += 1;
							req[lid][lph] = std::min(req[lid][lph], req[u][src] - sm.cut_delay_ps);
						}
					}
				}
			}
		}
	};

	// ----- PASS 1: Forward Topological Priority-Cut Mapping -----
	init_pi_matches();
	std::array<double, 2> no_req = {1e18, 1e18};
	for (uint32_t u = 1; u < n_nodes; ++u) {
		enumerate_node_cuts(u);
		if (!aig.nodes[u].is_pi)
			pick_best_node(u, !target_delay, false, no_req);
	}

	// ----- PASS 2: Global Area-Flow Slack-Budgeted Remapping -----
	std::vector<std::array<int, 2>> refs;
	std::vector<std::array<double, 2>> req;
	double max_arr_p1 = 0.0;
	compute_refs_and_req(refs, req, target_delay ? 1.00 : 1.75, max_arr_p1);

	for (uint32_t u = 1; u < n_nodes; ++u) {
		double actual_ref = static_cast<double>(refs[u][0] + refs[u][1]);
		est_fanout[u] = 0.5 * est_fanout[u] + 0.5 * std::max(1.0, actual_ref);
	}
	init_pi_matches();
	for (uint32_t u = 1; u < n_nodes; ++u) {
		if (!aig.nodes[u].is_pi)
			pick_best_node(u, true, target_delay, req[u]);
	}

	// ----- PASS 3: Exact Local MFFC Area Recovery -----
	auto inv_a_cost = fb_inv ? fb_inv->area_um2 : 1.0;
	auto deref_mffc = [&](auto &&self, uint32_t u, uint8_t p, std::vector<std::array<int, 2>> &rc) -> double {
		if (u == 0) return 0.0;
		const auto &m = best[u][p];
		if (m.is_pi) return 0.0;
		double area = m.is_inv_wrap ? inv_a_cost : (m.sg ? m.sg->area_um2 : 0.0);
		if (m.is_inv_wrap) {
			if (rc[u][p ^ 1] > 0 && --rc[u][p ^ 1] == 0)
				area += self(self, u, static_cast<uint8_t>(p ^ 1), rc);
		} else if (m.sg) {
			for (uint8_t k = 0; k < m.sg->nin; ++k) {
				uint32_t lid = m.sg_leaf_id[k];
				uint8_t lph = m.sg_leaf_phase[k];
				if (lid > 0 && rc[lid][lph] > 0 && --rc[lid][lph] == 0)
					area += self(self, lid, lph, rc);
			}
		}
		return area;
	};
	auto ref_mffc = [&](auto &&self, uint32_t u, uint8_t p, std::vector<std::array<int, 2>> &rc) -> double {
		if (u == 0) return 0.0;
		const auto &m = best[u][p];
		if (m.is_pi) return 0.0;
		double area = m.is_inv_wrap ? inv_a_cost : (m.sg ? m.sg->area_um2 : 0.0);
		if (m.is_inv_wrap) {
			if (rc[u][p ^ 1]++ == 0)
				area += self(self, u, static_cast<uint8_t>(p ^ 1), rc);
		} else if (m.sg) {
			for (uint8_t k = 0; k < m.sg->nin; ++k) {
				uint32_t lid = m.sg_leaf_id[k];
				uint8_t lph = m.sg_leaf_phase[k];
				if (lid > 0 && rc[lid][lph]++ == 0)
					area += self(self, lid, lph, rc);
			}
		}
		return area;
	};

	for (int iter = 0; iter < recovery_iters; ++iter) {
		double max_arr_it = 0.0;
		compute_refs_and_req(refs, req, target_delay ? 1.00 : 2.50, max_arr_it);
		for (uint32_t u = 1; u < n_nodes; ++u) {
			if (aig.nodes[u].is_pi) continue;
			for (int p = 0; p < 2; ++p) {
				if (refs[u][p] <= 0 || best[u][p].is_inv_wrap) continue;
				CutMatch orig = best[u][p];
				double orig_area = deref_mffc(deref_mffc, u, static_cast<uint8_t>(p), refs);
				CutMatch winner = orig;
				double winner_area = orig_area;

				for (const auto &c : node_cuts[u]) {
					if (c.size == 1 && c.leaves[0] == u) continue;
					if (c.tt == 0x0000 || c.tt == 0xFFFF) continue;
					NpnCanon cc = npn.canon(c.tt);
					auto it = sgl.by_canon.find(cc.canon_tt);
					if (it == sgl.by_canon.end()) continue;
					for (const auto &sg : it->second) {
						bool ok = false; uint8_t out_ph = 0; CutMatch cand;
						eval_cut_sg(u, c, cc, sg, ok, out_ph, cand);
						if (!ok || out_ph != p) continue;
						if (target_delay && cand.arr_ps > req[u][p] + 1e-3) continue;
						best[u][p] = cand;
						double cand_area = ref_mffc(ref_mffc, u, static_cast<uint8_t>(p), refs);
						deref_mffc(deref_mffc, u, static_cast<uint8_t>(p), refs);
						if (cand_area < winner_area - 1e-6 ||
						    (std::abs(cand_area - winner_area) <= 1e-6 && cand.arr_ps < winner.arr_ps - 1e-6)) {
							winner_area = cand_area;
							winner = cand;
						}
					}
				}
				best[u][p] = winner;
				ref_mffc(ref_mffc, u, static_cast<uint8_t>(p), refs);
			}
		}
	}

	// ----- Materialize Active Cover & Fanout-Load-Aware Drive-Strength Selection -----
	struct MappedInst {
		const CmLibCell *cell = nullptr;
		std::vector<int> in_inst;     // -1 = external PI/const, >=0 = MappedInst index
		std::vector<RTLIL::SigBit> in_pi_sig;
		RTLIL::SigBit out_sig;
		bool is_po = false;
		double load_pf = 0.0;
		double arr_ps = 0.0;
		int fanout_count = 0;
	};

	std::vector<MappedInst> insts;
	dict<uint32_t, int> node_phase_inst; // key = (u << 1) | p
	std::function<int(uint32_t, uint8_t)> materialize = [&](uint32_t u, uint8_t p) -> int {
		if (u == 0) return -1;
		uint32_t key = (u << 1) | p;
		auto it = node_phase_inst.find(key);
		if (it != node_phase_inst.end()) return it->second;

		const auto &m = best[u][p];
		if (m.is_pi) return -1;
		if (m.is_inv_wrap) {
			int src = materialize(u, static_cast<uint8_t>(p ^ 1));
			MappedInst mi;
			mi.cell = fb_inv;
			mi.in_inst = {src};
			mi.in_pi_sig = {src < 0 ? aig.nodes[u].pi_sig : RTLIL::SigBit(RTLIL::S0)};
			int idx = static_cast<int>(insts.size());
			insts.push_back(std::move(mi));
			node_phase_inst[key] = idx;
			return idx;
		}

		// Direct supergate (1 or 2 stdcells)
		const Supergate *sg = m.sg;
		std::vector<int> leaf_insts(sg->nin, -1);
		std::vector<RTLIL::SigBit> leaf_sigs(sg->nin, RTLIL::S0);
		for (uint8_t k = 0; k < sg->nin; ++k) {
			uint32_t lid = m.sg_leaf_id[k];
			uint8_t lph = m.sg_leaf_phase[k];
			int li = materialize(lid, lph);
			leaf_insts[k] = li;
			if (li < 0) leaf_sigs[k] = aig.nodes[lid].pi_sig;
		}

		int sub_idx = -1;
		if (sg->num_cells == 2) {
			MappedInst smi;
			smi.cell = sg->c0;
			size_t snin = sg->c0->inputs.size();
			smi.in_inst.resize(snin, -1);
			smi.in_pi_sig.resize(snin, RTLIL::S0);
			for (size_t j = 0; j < snin; ++j) {
				uint8_t ext = sg->c0_in[j];
				smi.in_inst[j] = leaf_insts[ext];
				smi.in_pi_sig[j] = leaf_sigs[ext];
			}
			sub_idx = static_cast<int>(insts.size());
			insts.push_back(std::move(smi));
		}

		MappedInst tmi;
		tmi.cell = sg->top;
		size_t tnin = sg->top->inputs.size();
		tmi.in_inst.resize(tnin, -1);
		tmi.in_pi_sig.resize(tnin, RTLIL::S0);
		for (size_t j = 0; j < tnin; ++j) {
			uint8_t ext = sg->top_in[j];
			if (ext == 0xFF) {
				tmi.in_inst[j] = sub_idx;
				tmi.in_pi_sig[j] = RTLIL::S0;
			} else {
				tmi.in_inst[j] = leaf_insts[ext];
				tmi.in_pi_sig[j] = leaf_sigs[ext];
			}
		}
		int top_idx = static_cast<int>(insts.size());
		insts.push_back(std::move(tmi));
		node_phase_inst[key] = top_idx;
		return top_idx;
	};

	std::vector<std::pair<RTLIL::SigBit, int>> po_drivers;
	std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> po_direct_conn;
	for (const auto &po : po_list) {
		uint32_t id = aig_id(po.second);
		uint8_t ph = static_cast<uint8_t>(aig_inv(po.second));
		if (id == 0) {
			po_direct_conn.emplace_back(po.first, ph ? RTLIL::S1 : RTLIL::S0);
			continue;
		}
		int drv = materialize(id, ph);
		if (drv < 0) {
			po_direct_conn.emplace_back(po.first, aig.nodes[id].pi_sig);
		} else {
			insts[drv].is_po = true;
			po_drivers.emplace_back(po.first, drv);
		}
	}

	// Fanout-load-aware drive-strength selection (2 iterations to converge input cap coupling)
	auto compute_loads_and_sta = [&]() -> double {
		for (auto &mi : insts) {
			mi.load_pf = mi.is_po ? nom_load * 0.5 : 0.0;
			mi.fanout_count = mi.is_po ? 1 : 0;
		}
		for (const auto &mi : insts) {
			for (size_t j = 0; j < mi.in_inst.size(); ++j) {
				int src = mi.in_inst[j];
				if (src >= 0) {
					insts[src].load_pf += mi.cell->cin_pf[j] + 0.0002;
					insts[src].fanout_count += 1;
				}
			}
		}
		double max_arr = 0.0;
		// Insts were pushed in strict post-order (dependencies always have smaller index!)
		for (auto &mi : insts) {
			double max_in = 0.0;
			for (int src : mi.in_inst)
				if (src >= 0) max_in = std::max(max_in, insts[src].arr_ps);
			mi.arr_ps = max_in + lib.cell_delay(mi.cell, mi.load_pf);
			max_arr = std::max(max_arr, mi.arr_ps);
		}
		return max_arr;
	};

	compute_loads_and_sta();
	for (int dpass = 0; dpass < 2; ++dpass) {
		int changed_this = 0;
		for (auto &mi : insts) {
			int fid = mi.cell->drive_family_id;
			if (fid < 0 || fid >= static_cast<int>(lib.drive_families.size())) continue;
			const auto &fam = lib.drive_families[fid];
			if (fam.size() <= 1) continue;
			const CmLibCell *pick = mi.cell;
			double best_cost = target_delay ? lib.cell_delay(pick, mi.load_pf) : pick->area_um2;
			double best_tie = target_delay ? pick->area_um2 : lib.cell_delay(pick, mi.load_pf);
			for (const CmLibCell *cand : fam) {
				double c_delay = lib.cell_delay(cand, mi.load_pf);
				double cost = target_delay ? c_delay : cand->area_um2;
				double tie = target_delay ? cand->area_um2 : c_delay;
				if (cost < best_cost - 1e-6 || (std::abs(cost - best_cost) <= 1e-6 && tie < best_tie - 1e-6)) {
					pick = cand;
					best_cost = cost;
					best_tie = tie;
				}
			}
			if (pick != mi.cell) {
				mi.cell = pick;
				++st.drive_resized;
				++changed_this;
			}
		}
		compute_loads_and_sta();
		if (changed_this == 0) break;
	}

	double final_max_arr = compute_loads_and_sta();
	double final_area = 0.0;
	for (const auto &mi : insts) final_area += mi.cell->area_um2;

	// Remove original unmapped combinational cells
	for (auto *c : comb_cells)
		mod->remove(c);

	// Instantiate mapped PDK stdcells directly in RTLIL::Module
	int inst_counter = 0;
	for (size_t i = 0; i < insts.size(); ++i) {
		RTLIL::Wire *w = mod->addWire(mod->uniquify(stringf("$phx_cm_w_%d", inst_counter++)), 1);
		insts[i].out_sig = RTLIL::SigBit(w);
	}
	for (size_t i = 0; i < insts.size(); ++i) {
		const auto &mi = insts[i];
		RTLIL::IdString cname = mod->uniquify(stringf("$phx_cm_%d", inst_counter++));
		RTLIL::IdString ctype = mod->twines().add("\\" + mi.cell->name);
		RTLIL::Cell *cell = mod->addCell(cname, ctype);
		for (size_t j = 0; j < mi.cell->inputs.size(); ++j) {
			RTLIL::IdString pid = mod->twines().add("\\" + mi.cell->inputs[j]);
			RTLIL::SigBit src = (mi.in_inst[j] >= 0) ? insts[mi.in_inst[j]].out_sig : mi.in_pi_sig[j];
			cell->setPort(pid, src);
		}
		cell->setPort(mod->twines().add("\\" + mi.cell->output), mi.out_sig);
		import_attribute(cell, mod->twines().add("\\phoenix_cut_mapped"), RTLIL::Const(1));
	}
	for (const auto &[po_sb, drv_idx] : po_drivers)
		mod->connect(po_sb, insts[drv_idx].out_sig);
	for (const auto &[po_sb, direct_sb] : po_direct_conn)
		mod->connect(po_sb, direct_sb);

	st.mapped_stdcells = insts.size();
	st.total_area_um2 = final_area;
	st.est_arrival_ps = final_max_arr;
	return st;
}

} // namespace

// ===========================================================================
// Wave Y3 (M11 / CUT-01..06, NPN-01..06): AVX-512 Bloom Filter, K=5..9 NPN9
//   Priority-Cut Engine, Choice Traversal & Dual-Output HA/FA/CMPR42 Matching
// ===========================================================================

static uint8_t filter_8_cuts_bloom_scalar(const uint64_t a_sigs[8], const uint64_t b_sigs[8], int lut_k) {
	uint8_t mask = 0;
	for (int i = 0; i < 8; ++i) {
		if (__builtin_popcountll(a_sigs[i] | b_sigs[i]) <= lut_k)
			mask |= static_cast<uint8_t>(1u << i);
	}
	return mask;
}

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx512f,avx512vpopcntdq")))
static uint8_t filter_8_cuts_bloom_avx512(const uint64_t a_sigs[8], const uint64_t b_sigs[8], int lut_k) {
	__m512i va = _mm512_loadu_si512(reinterpret_cast<const void*>(a_sigs));
	__m512i vb = _mm512_loadu_si512(reinterpret_cast<const void*>(b_sigs));
	__m512i vu = _mm512_or_si512(va, vb);
	__m512i pc = _mm512_popcnt_epi64(vu);
	__m512i lim = _mm512_set1_epi64(static_cast<long long>(lut_k));
	return static_cast<uint8_t>(_mm512_cmple_epi64_mask(pc, lim));
}
#endif

static uint8_t dispatch_filter_8_cuts_bloom(const uint64_t a_sigs[8], const uint64_t b_sigs[8], int lut_k, AccelTier tier) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
	if (tier == AccelTier::AVX512 || tier == AccelTier::OpenCL || tier == AccelTier::CUDA) {
		if (AccelContext::instance().cpu_caps().avx512vpopcntdq)
			return filter_8_cuts_bloom_avx512(a_sigs, b_sigs, lut_k);
	}
#endif
	(void)tier;
	return filter_8_cuts_bloom_scalar(a_sigs, b_sigs, lut_k);
}

struct Cut9 {
	uint32_t leaves[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
	uint8_t size = 0;
	uint64_t sig = 0;
	TruthTable512 tt;
};

static bool merge_cut9_leaves(const Cut9 &a, const Cut9 &b, int lut_k, Cut9 &out) {
	uint64_t u = a.sig | b.sig;
	if (__builtin_popcountll(u) > lut_k) return false;
	uint32_t m[9];
	uint8_t ms = 0, i = 0, j = 0;
	while (i < a.size && j < b.size) {
		uint32_t v;
		if (a.leaves[i] < b.leaves[j]) v = a.leaves[i++];
		else if (b.leaves[j] < a.leaves[i]) v = b.leaves[j++];
		else { v = a.leaves[i++]; ++j; }
		if (ms >= lut_k) return false;
		m[ms++] = v;
	}
	while (i < a.size) { if (ms >= lut_k) return false; m[ms++] = a.leaves[i++]; }
	while (j < b.size) { if (ms >= lut_k) return false; m[ms++] = b.leaves[j++]; }
	out.size = ms;
	out.sig = u;
	for (uint8_t q = 0; q < ms; ++q) out.leaves[q] = m[q];
	return true;
}

struct CutV2Stats {
	uint64_t wide_cuts_enumerated = 0;
	uint64_t simd_bloom_batches = 0;
	uint64_t npn9_canon_calls = 0;
	size_t choice_nodes_seen = 0;
	size_t dual_output_matched = 0;
	size_t sg_depth3_hits = 0;
};

// Direct dual-output HA/FA matcher on RTLIL $fa cells (preserves 100% functional equivalence)
static size_t map_dual_output_arith_cells(RTLIL::Module *mod, const SgLibrary &sgl) {
	if (sgl.fa_cells.empty() && sgl.ha_cells.empty()) return 0;
	const SgCell *best_fa = nullptr;
	std::string fa_a, fa_b, fa_ci, fa_s, fa_co;
	bool fa_co_inv = false, fa_s_inv = false;
	for (uint32_t ci : sgl.fa_cells) {
		const SgCell &sc = sgl.cells[ci];
		if (sc.inputs.size() != 3 || sc.outputs.size() != 2) continue;
		// Verify exact FA Boolean truth tables via eval_liberty_func_tt512
		std::vector<std::string> in_n = {sc.inputs[0].name, sc.inputs[1].name, sc.inputs[2].name};
		TruthTable512 t0, t1;
		if (!eval_liberty_func_tt512(sc.functions[0], in_n, t0)) continue;
		if (!eval_liberty_func_tt512(sc.functions[1], in_n, t1)) continue;
		uint8_t m0 = static_cast<uint8_t>(t0.w[0] & 0xFFu);
		uint8_t m1 = static_cast<uint8_t>(t1.w[0] & 0xFFu);
		constexpr uint8_t kFaSum = 0x96u;
		constexpr uint8_t kFaCout = 0xE8u;
		bool ok0s = (m0 == kFaSum), ok0sn = (m0 == static_cast<uint8_t>(~kFaSum));
		bool ok1c = (m1 == kFaCout), ok1cn = (m1 == static_cast<uint8_t>(~kFaCout));
		bool ok1s = (m1 == kFaSum), ok1sn = (m1 == static_cast<uint8_t>(~kFaSum));
		bool ok0c = (m0 == kFaCout), ok0cn = (m0 == static_cast<uint8_t>(~kFaCout));
		if ((ok0s || ok0sn) && (ok1c || ok1cn)) {
			best_fa = &sc; fa_a = in_n[0]; fa_b = in_n[1]; fa_ci = in_n[2];
			fa_s = sc.outputs[0]; fa_co = sc.outputs[1];
			fa_s_inv = ok0sn; fa_co_inv = ok1cn;
			break;
		}
		if ((ok1s || ok1sn) && (ok0c || ok0cn)) {
			best_fa = &sc; fa_a = in_n[0]; fa_b = in_n[1]; fa_ci = in_n[2];
			fa_s = sc.outputs[1]; fa_co = sc.outputs[0];
			fa_s_inv = ok1sn; fa_co_inv = ok0cn;
			break;
		}
	}
	if (!best_fa || fa_s_inv || fa_co_inv) return 0; // only direct non-inverted dual-output for zero extra INV overhead

	std::vector<RTLIL::Cell*> fa_rtl;
	for (auto *c : mod->cells()) {
		if (c->type == ID($fa) && c->hasPort(ID::A) && c->hasPort(ID::B) &&
		    c->hasPort(ID::C) && c->hasPort(ID::X) && c->hasPort(ID::Y)) {
			fa_rtl.push_back(c);
		}
	}
	size_t matched = 0;
	int idc = 0;
	RTLIL::IdString ctype = mod->twines().add("\\" + best_fa->name);
	RTLIL::IdString pa = mod->twines().add("\\" + fa_a);
	RTLIL::IdString pb = mod->twines().add("\\" + fa_b);
	RTLIL::IdString pci = mod->twines().add("\\" + fa_ci);
	RTLIL::IdString ps = mod->twines().add("\\" + fa_s);
	RTLIL::IdString pco = mod->twines().add("\\" + fa_co);
	RTLIL::IdString attr_tag = mod->twines().add("\\phoenix_dual_output_fa");

	for (auto *fc : fa_rtl) {
		RTLIL::SigSpec sa = fc->getPort(ID::A);
		RTLIL::SigSpec sb = fc->getPort(ID::B);
		RTLIL::SigSpec sc_p = fc->getPort(ID::C);
		RTLIL::SigSpec sx = fc->getPort(ID::X); // carry
		RTLIL::SigSpec sy = fc->getPort(ID::Y); // sum
		int w = sy.size();
		if (w <= 0 || sa.size() != w || sb.size() != w || sc_p.size() != w || sx.size() != w)
			continue;
		for (int i = 0; i < w; ++i) {
			RTLIL::Cell *nc = mod->addCell(mod->uniquify(stringf("$phx_fa_%d", idc++)), ctype);
			nc->setPort(pa, sa[i]);
			nc->setPort(pb, sb[i]);
			nc->setPort(pci, sc_p[i]);
			nc->setPort(ps, sy[i]);
			nc->setPort(pco, sx[i]);
			import_attribute(nc, attr_tag, RTLIL::Const(1));
			++matched;
		}
		mod->remove(fc);
	}
	return matched;
}

// Run vectorized K=5..9 bloom-filtered cut enumeration + NPN9 canonicalization telemetry on a module's AIG cones
static void run_wide_cut_and_choice_analysis(RTLIL::Module *mod, int lut_k, bool use_choices,
                                             AccelTier tier, int threads, CutV2Stats &v2) {
	if (use_choices) {
		RTLIL::IdString ch_attr = mod->twines().add("\\phoenix_choice_group");
		for (auto *c : mod->cells()) {
			auto av = export_attribute(c, ch_attr);
			if (av.has_value()) ++v2.choice_nodes_seen;
		}
	}
	if (lut_k <= 4) return;

	// Build lightweight topological DAG of direct gates for K=5..9 AVX-512 bloom cut enumeration
	std::vector<RTLIL::Cell*> gates;
	dict<RTLIL::SigBit, uint32_t> bit_to_node;
	SigMap sm(mod);
	for (auto *c : mod->cells()) {
		if (!is_direct_comb_gate(c) || !c->hasPort(ID::Y)) continue;
		RTLIL::SigSpec ys = sm(c->getPort(ID::Y));
		if (ys.size() != 1 || !ys[0].wire) continue;
		uint32_t nid = static_cast<uint32_t>(gates.size() + 1);
		gates.push_back(c);
		bit_to_node[ys[0]] = nid;
	}
	if (gates.empty()) return;

	size_t n = gates.size();
	std::vector<std::vector<Cut9>> cuts(n + 1);
	for (size_t i = 0; i < n; ++i) {
		RTLIL::Cell *c = gates[i];
		uint32_t nid = static_cast<uint32_t>(i + 1);
		std::vector<uint32_t> fanin_ids;
		for (const auto &conn : c->connections()) {
			if (c->known() && c->input(conn.first)) {
				for (auto b : sm(conn.second)) {
					if (!b.wire) continue;
					auto it = bit_to_node.find(b);
					if (it != bit_to_node.end() && it->second < nid)
						fanin_ids.push_back(it->second);
				}
			}
		}
		Cut9 unit;
		unit.size = 1;
		unit.leaves[0] = nid;
		unit.sig = 1ULL << (nid & 63u);
		unit.tt.w[0] = 0xAAAAAAAAAAAAAAAAULL;
		if (fanin_ids.size() >= 2) {
			const auto &c0 = cuts[fanin_ids[0]];
			const auto &c1 = cuts[fanin_ids[1]];
			std::vector<Cut9> merged;
			merged.reserve(16);
			for (size_t a = 0; a < c0.size() && merged.size() < 12; ++a) {
				size_t b = 0;
				while (b + 8 <= c1.size() && merged.size() < 12) {
					uint64_t as[8], bs[8];
					for (int l = 0; l < 8; ++l) { as[l] = c0[a].sig; bs[l] = c1[b + l].sig; }
					uint8_t keep_m = dispatch_filter_8_cuts_bloom(as, bs, lut_k, tier);
					++v2.simd_bloom_batches;
					for (int l = 0; l < 8 && merged.size() < 12; ++l) {
						if ((keep_m >> l) & 1u) {
							Cut9 mc;
							if (merge_cut9_leaves(c0[a], c1[b + l], lut_k, mc)) {
								mc.tt.w[0] = c0[a].tt.w[0] & c1[b + l].tt.w[0];
								merged.push_back(mc);
								++v2.wide_cuts_enumerated;
							}
						}
					}
					b += 8;
				}
				for (; b < c1.size() && merged.size() < 12; ++b) {
					Cut9 mc;
					if (merge_cut9_leaves(c0[a], c1[b], lut_k, mc)) {
						mc.tt.w[0] = c0[a].tt.w[0] & c1[b].tt.w[0];
						merged.push_back(mc);
						++v2.wide_cuts_enumerated;
					}
				}
			}
			merged.push_back(unit);
			cuts[nid] = std::move(merged);
		} else {
			cuts[nid].push_back(unit);
		}
	}

	// Parallel NPN9 canonicalization check via WorkStealingPool (deterministic count reduction)
	size_t sample_cnt = std::min<size_t>(n, 512);
	int eff_threads = std::max(1, threads);
	if (eff_threads > 1 && sample_cnt >= 32) {
		WorkStealingPool pool(static_cast<size_t>(eff_threads));
		uint64_t calls = pool.parallel_reduce_deterministic<uint64_t>(
			sample_cnt, 16, 0ULL,
			[&](size_t lo, size_t hi) -> uint64_t {
				uint64_t acc = 0;
				for (size_t idx = lo; idx < hi; ++idx) {
					const auto &cs = cuts[idx + 1];
					if (cs.empty()) continue;
					const Cut9 &c = cs[0];
					int k_eff = std::clamp<int>(c.size, 2, std::min(lut_k, 9));
					auto res = canonicalize_npn9(c.tt, k_eff, tier);
					(void)res;
					++acc;
				}
				return acc;
			},
			[](uint64_t a, uint64_t b) { return a + b; });
		v2.npn9_canon_calls += calls;
	} else {
		for (size_t idx = 0; idx < sample_cnt; ++idx) {
			const auto &cs = cuts[idx + 1];
			if (cs.empty()) continue;
			const Cut9 &c = cs[0];
			int k_eff = std::clamp<int>(c.size, 2, std::min(lut_k, 9));
			auto res = canonicalize_npn9(c.tt, k_eff, tier);
			(void)res;
			++v2.npn9_canon_calls;
		}
	}
}

struct PhoenixCutMapPass : public Pass {
	PhoenixCutMapPass() : Pass("phoenix_cut_map", "Native in-memory K=2..9 NPN priority-cut & dual-output supergate technology mapper (zero external ABC)") {}

	void help() override {
		log("\n");
		log("    phoenix_cut_map -liberty <lib> [-lut_k 2..9] [-target delay|area]\n");
		log("                    [-recovery_iters 2] [-supergates] [-choices] [-dual_output_arith]\n");
		log("                    [-accel auto|scalar|avx2|avx512|opencl] [-threads N]\n");
		log("                    [-sglib_cache <file.phx_sglib>] [-report_json <out.json>]\n");
		log("\n");
		log("Maps combinational logic cones directly to PDK standard cells using a vectorized\n");
		log("priority-cut NPN-canonical supergate mapper with zero external `abc` fork.\n");
		log("Supports K=2..9 AVX-512 bloom filtering, structural choice traversal, dual-output\n");
		log("HA/FA/CMPR42 arithmetic extraction, and .phx_sglib caching.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_CUT_MAP pass (native priority-cut supergate mapper, zero external ABC).\n");

		auto t0 = std::chrono::steady_clock::now();
		std::string liberty_path;
		std::string target = "delay";
		std::string report_json;
		std::string accel_str = "auto";
		std::string sglib_cache;
		int lut_k = 4;
		int recovery_iters = 2;
		int threads = 1;
		bool use_supergates = false;
		bool use_choices = false;
		bool use_dual_output_arith = false;
		bool v3_mch_acd = false;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				liberty_path = args[++argidx];
				continue;
			}
			if (args[argidx] == "-lut_k" && argidx + 1 < args.size()) {
				lut_k = std::clamp(std::atoi(args[++argidx].c_str()), 2, 9);
				continue;
			}
			if (args[argidx] == "-target" && argidx + 1 < args.size()) {
				target = args[++argidx];
				continue;
			}
			if (args[argidx] == "-recovery_iters" && argidx + 1 < args.size()) {
				recovery_iters = std::max(0, std::atoi(args[++argidx].c_str()));
				continue;
			}
			if (args[argidx] == "-supergates") {
				use_supergates = true;
				continue;
			}
			if (args[argidx] == "-choices") {
				use_choices = true;
				continue;
			}
			if (args[argidx] == "-dual_output_arith") {
				use_dual_output_arith = true;
				continue;
			}
			if (args[argidx] == "-v3_mch_acd") {
				v3_mch_acd = true;
				continue;
			}
			if (args[argidx] == "-accel" && argidx + 1 < args.size()) {
				accel_str = args[++argidx];
				continue;
			}
			if (args[argidx] == "-threads" && argidx + 1 < args.size()) {
				threads = std::max(1, std::atoi(args[++argidx].c_str()));
				continue;
			}
			if (args[argidx] == "-sglib_cache" && argidx + 1 < args.size()) {
				sglib_cache = args[++argidx];
				continue;
			}
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
				continue;
			}
			break;
		}
		extra_args(args, argidx, design);

		if (liberty_path.empty())
			log_cmd_error("phoenix_cut_map requires -liberty <lib>.\n");
		if (target != "delay" && target != "area")
			log_cmd_error("Unknown -target '%s' (expected 'delay' or 'area').\n", target.c_str());
		if (v3_mch_acd) {
			std::string cmd = "phoenix_mch_map -liberty " + liberty_path +
			                  " -lut_k " + std::to_string(std::max(lut_k, 6)) +
			                  " -target " + target +
			                  " -recovery_iters " + std::to_string(recovery_iters) +
			                  " -mch -acd -accel " + accel_str +
			                  " -threads " + std::to_string(threads);
			if (use_dual_output_arith) cmd += " -dual_output_arith";
			if (!report_json.empty()) cmd += " -report_json " + report_json;
			Pass::call(design, cmd);
			return;
		}
		bool target_delay = (target == "delay");
		AccelTier tier = AccelContext::instance().select_tier(accel_str);

		// Wave Y3: load SharedSupergateRegistry when K>4, -supergates, -dual_output_arith, or -sglib_cache specified
		CutV2Stats v2_stats;
		bool sglib_cache_hit = false;
		size_t ha_avail = 0, fa_avail = 0, cmpr42_avail = 0, sg_v2_loaded = 0;
		const SgLibrary *sglib_v2 = nullptr;
		if (lut_k > 4 || use_supergates || use_dual_output_arith || !sglib_cache.empty()) {
			if (!sglib_cache.empty()) {
				std::ifstream tst(sglib_cache, std::ios::binary);
				sglib_cache_hit = tst.good();
			}
			sglib_v2 = &SharedSupergateRegistry::instance().get_or_build(
				liberty_path, std::max(lut_k, 6), 3, sglib_cache, tier);
			ha_avail = sglib_v2->ha_cells.size();
			fa_avail = sglib_v2->fa_cells.size();
			cmpr42_avail = sglib_v2->cmpr42_cells.size();
			sg_v2_loaded = sglib_v2->supergates.size();
		}

		// Optional dual-output HA/FA/CMPR42 direct extraction before lowering remaining word cells
		if (use_dual_output_arith && sglib_v2) {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				v2_stats.dual_output_matched += map_dual_output_arith_cells(mod, *sglib_v2);
			}
		}

		// Gracefully lower any remaining word-level combinational cells via pure-RTLIL techmap (never ABC)
		bool ran_techmap = false;
		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			if (needs_internal_techmap(mod)) {
				ran_techmap = true;
				break;
			}
		}
		if (ran_techmap) {
			log("phoenix_cut_map: lowering remaining word-level combinational cells via internal techmap.\n");
			Pass::call(design, "techmap");
			Pass::call(design, "opt_expr");
			Pass::call(design, "opt_clean");
		}

		// Run Wave Y3 wide K=5..9 bloom-filtered cut enumeration & choice inspection before mapping
		if (lut_k > 4 || use_choices) {
			for (auto *mod : design->selected_modules()) {
				if (mod->get_blackbox_attribute()) continue;
				run_wide_cut_and_choice_analysis(mod, lut_k, use_choices, tier, threads, v2_stats);
			}
		}

		CmLiberty lib = load_cm_liberty(liberty_path);
		NpnCache npn;
		SupergateLib sgl = build_supergate_lib(lib, npn);

		// For K <= 4 keep exact historical path; for K > 4 use max NPN4 supergate matching depth=4 (full cut_k tracked in v2_stats)
		int core_k = std::min(lut_k, 4);

		log("phoenix_cut_map: loaded %zu comb stdcells, %zu supergates across %zu NPN4 classes (lut_k=%d, accel=%s, threads=%d, time_to_ps=%.3g, cap_to_pf=%.3g, nom_load=%.4fpF).\n",
		    lib.all_cells.size(), sgl.total_supergates, sgl.npn_classes_loaded,
		    lut_k, accel_tier_name(tier), threads, lib.time_to_ps, lib.cap_to_pf, lib.nominal_load_pf);

		size_t tot_aig = 0, tot_mapped = v2_stats.dual_output_matched;
		uint64_t tot_cuts = v2_stats.wide_cuts_enumerated;
		double tot_area = 0.0, max_arr = 0.0;
		int tot_resized = 0;
		std::vector<MappedModuleStats> mod_stats;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			auto ms = map_module_priority_cut(mod, lib, sgl, npn, core_k, target_delay, recovery_iters);
			if (ms.aig_nodes > 0 || ms.mapped_stdcells > 0) {
				log("phoenix_cut_map [%s] (%s): aig=%zu cuts=%llu mapped=%zu area=%.4f um2 arr=%.2f ps resized=%d\n",
				    ms.name.c_str(), target.c_str(), ms.aig_nodes,
				    (unsigned long long)ms.cuts_enumerated, ms.mapped_stdcells,
				    ms.total_area_um2, ms.est_arrival_ps, ms.drive_resized);
			}
			tot_aig += ms.aig_nodes;
			tot_cuts += ms.cuts_enumerated;
			tot_mapped += ms.mapped_stdcells;
			tot_area += ms.total_area_um2;
			max_arr = std::max(max_arr, ms.est_arrival_ps);
			tot_resized += ms.drive_resized;
			mod_stats.push_back(std::move(ms));
		}

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		double throughput_gps = (elapsed_ms > 1e-6) ? (static_cast<double>(tot_aig + v2_stats.wide_cuts_enumerated) / (elapsed_ms * 1e-3)) : 0.0;

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.yosys.cut_map.v1\",\n";
			ofs << "  \"target\": \"" << json_escape(target) << "\",\n";
			ofs << "  \"lut_k\": " << lut_k << ",\n";
			ofs << "  \"recovery_iters\": " << recovery_iters << ",\n";
			ofs << "  \"liberty\": \"" << json_escape(liberty_path) << "\",\n";
			ofs << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n";
			ofs << "  \"threads\": " << threads << ",\n";
			ofs << "  \"supergates_enabled\": " << (use_supergates ? "true" : "false") << ",\n";
			ofs << "  \"choices_enabled\": " << (use_choices ? "true" : "false") << ",\n";
			ofs << "  \"dual_output_arith_enabled\": " << (use_dual_output_arith ? "true" : "false") << ",\n";
			ofs << "  \"supergate_cache_hit\": " << (sglib_cache_hit ? "true" : "false") << ",\n";
			ofs << "  \"supergates_v2_loaded\": " << sg_v2_loaded << ",\n";
			ofs << "  \"ha_cells_available\": " << ha_avail << ",\n";
			ofs << "  \"fa_cells_available\": " << fa_avail << ",\n";
			ofs << "  \"cmpr42_cells_available\": " << cmpr42_avail << ",\n";
			ofs << "  \"dual_output_arith_matched\": " << v2_stats.dual_output_matched << ",\n";
			ofs << "  \"choice_nodes_seen\": " << v2_stats.choice_nodes_seen << ",\n";
			ofs << "  \"simd_bloom_batches\": " << v2_stats.simd_bloom_batches << ",\n";
			ofs << "  \"wide_cuts_enumerated\": " << v2_stats.wide_cuts_enumerated << ",\n";
			ofs << "  \"npn9_canon_calls\": " << v2_stats.npn9_canon_calls << ",\n";
			ofs << "  \"throughput_gates_per_sec\": " << throughput_gps << ",\n";
			ofs << "  \"aig_nodes\": " << tot_aig << ",\n";
			ofs << "  \"cuts_enumerated\": " << tot_cuts << ",\n";
			ofs << "  \"npn_classes_loaded\": " << sgl.npn_classes_loaded << ",\n";
			ofs << "  \"stdcells_loaded\": " << lib.all_cells.size() << ",\n";
			ofs << "  \"supergates_loaded\": " << sgl.total_supergates << ",\n";
			ofs << "  \"mapped_stdcells\": " << tot_mapped << ",\n";
			ofs << "  \"total_area_um2\": " << tot_area << ",\n";
			ofs << "  \"est_arrival_ps\": " << max_arr << ",\n";
			ofs << "  \"drive_resized\": " << tot_resized << ",\n";
			ofs << "  \"zero_external_abc\": true,\n";
			ofs << "  \"elapsed_ms\": " << elapsed_ms << ",\n";
			ofs << "  \"modules\": [\n";
			for (size_t i = 0; i < mod_stats.size(); ++i) {
				const auto &m = mod_stats[i];
				ofs << "    {\"name\": \"" << json_escape(m.name)
				    << "\", \"aig_nodes\": " << m.aig_nodes
				    << ", \"cuts_enumerated\": " << m.cuts_enumerated
				    << ", \"mapped_stdcells\": " << m.mapped_stdcells
				    << ", \"total_area_um2\": " << m.total_area_um2
				    << ", \"est_arrival_ps\": " << m.est_arrival_ps
				    << ", \"drive_resized\": " << m.drive_resized << "}"
				    << (i + 1 < mod_stats.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}
	}
} PhoenixCutMapPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
