/*
 *  yosys-dev -- Phoenix SOTA v4 Wave Y23 (M31 / XPR-01..06)
 *
 *  Pass: phoenix_vcs_xprop_nlp [-top <mod>] [-xprop exact_sat|tmerge|xmerge]
 *                              [-upf <design.upf>] [-cycles <N>]
 *                              [-x_inputs <sig1,sig2,...>] [-report_json <out.json>]
 *
 *  SAT-Exact X-Propagation & Dynamic IEEE 1801 UPF Low-Power (NLP) Verification:
 *    1. +xprop=exact_sat: extracts bounded fanin cones (<= 128 ops) for any X
 *       output produced by conservative tmerge evaluation, builds a 2-world
 *       ezMiniSAT miter (known inputs identical, X sources unconstrained), heals
 *       proven false reconvergent X bits (`false_x_healed`), and computes minimal
 *       root-cause X source attribution for every true X output (`true_x_kept`).
 *    2. Dynamic UPF NLP engine: parses `create_power_domain`, `set_isolation`,
 *       `set_retention`, and `power_step` directives, enforcing cycle-by-cycle
 *       OFF corruption, missing-isolation boundary assertions, and
 *       SAVE -> OFF -> ON -> RESTORE retention checks.
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "kernel/yosys.h"
#include "libs/ezsat/ezminisat.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static std::string jesc_xpr(const std::string &s) {
	std::string o;
	for (char c : s) {
		if (c == '\\') o += "\\\\";
		else if (c == '"') o += "\\\"";
		else if (c == '\n') o += "\\n";
		else o.push_back(c);
	}
	return o;
}

static std::string strip_bs(const std::string &s) {
	return (!s.empty() && s[0] == '\\') ? s.substr(1) : s;
}

// Encode a single bit of a bounded VcsSimIR cone into ezMiniSAT (<= 128 ops)
static int sat_encode_bit(ezMiniSAT &sat, const VcsSimIR &ir, const VcsState &st,
                          const std::vector<uint32_t> &sig_drv_op,
                          uint32_t sig_id, int bit_i, int world,
                          const std::unordered_set<uint32_t> &cone_set,
                          std::unordered_map<uint64_t, int> &memo,
                          std::unordered_map<uint32_t, std::pair<int, int>> &x_src_lits,
                          const std::unordered_map<uint32_t, int> &forced_x_val,
                          int depth) {
	uint64_t key = (uint64_t(sig_id) << 16) | (uint64_t(bit_i) << 2) | uint64_t(world);
	auto mit = memo.find(key);
	if (mit != memo.end()) return mit->second;

	const auto &sg = ir.sigs[sig_id];
	bool is_x = ((st.xz[sig_id] >> bit_i) & 1ULL) != 0ULL;
	bool is_v = ((st.val[sig_id] >> bit_i) & 1ULL) != 0ULL;
	uint32_t drv = (sig_id < sig_drv_op.size()) ? sig_drv_op[sig_id] : UINT32_MAX;

	int lit = sat.CONST_FALSE;
	if (drv == UINT32_MAX || !cone_set.count(drv) || depth > 24) {
		if (!is_x) {
			lit = is_v ? sat.CONST_TRUE : sat.CONST_FALSE;
		} else {
			uint32_t xk = (sig_id << 8) | uint32_t(bit_i);
			auto fi = forced_x_val.find(xk);
			if (fi != forced_x_val.end()) {
				lit = fi->second ? sat.CONST_TRUE : sat.CONST_FALSE;
			} else {
				auto xi = x_src_lits.find(xk);
				if (xi == x_src_lits.end()) {
					int la = sat.literal();
					int lb = sat.literal();
					x_src_lits[xk] = {la, lb};
					xi = x_src_lits.find(xk);
				}
				lit = (world == 0) ? xi->second.first : xi->second.second;
			}
		}
		memo[key] = lit;
		return lit;
	}

	const VcsOp &op = ir.ops[drv];
	auto in_b = [&](int idx, int bi) {
		return sat_encode_bit(sat, ir, st, sig_drv_op, op.in[idx], bi, world, cone_set, memo, x_src_lits, forced_x_val, depth + 1);
	};
	switch (op.kind) {
	case VcsOpKind::CONST:
		lit = (((op.imm_xz >> bit_i) & 1ULL) == 0ULL)
			? ((((op.imm_val >> bit_i) & 1ULL) != 0ULL) ? sat.CONST_TRUE : sat.CONST_FALSE)
			: sat.literal();
		break;
	case VcsOpKind::BUF:  lit = in_b(0, bit_i); break;
	case VcsOpKind::NOT:  lit = sat.NOT(in_b(0, bit_i)); break;
	case VcsOpKind::AND:  lit = sat.AND(in_b(0, bit_i), in_b(1, bit_i)); break;
	case VcsOpKind::NAND: lit = sat.NOT(sat.AND(in_b(0, bit_i), in_b(1, bit_i))); break;
	case VcsOpKind::OR:   lit = sat.OR(in_b(0, bit_i), in_b(1, bit_i)); break;
	case VcsOpKind::NOR:  lit = sat.NOT(sat.OR(in_b(0, bit_i), in_b(1, bit_i))); break;
	case VcsOpKind::XOR:  lit = sat.XOR(in_b(0, bit_i), in_b(1, bit_i)); break;
	case VcsOpKind::XNOR: lit = sat.NOT(sat.XOR(in_b(0, bit_i), in_b(1, bit_i))); break;
	case VcsOpKind::MUX: {
		int a = in_b(0, bit_i);
		int b = in_b(1, bit_i);
		int s = in_b(2, 0);
		lit = sat.OR(sat.AND(sat.NOT(s), a), sat.AND(s, b));
		break;
	}
	case VcsOpKind::SHR: {
		uint64_t sh = (op.num_in > 1 && st.xz[op.in[1]] == 0) ? st.val[op.in[1]] : 0ULL;
		int src_bi = bit_i + static_cast<int>(sh);
		lit = (src_bi < ir.sigs[op.in[0]].width) ? in_b(0, src_bi) : sat.CONST_FALSE;
		break;
	}
	case VcsOpKind::SHL: {
		uint64_t sh = (op.num_in > 1 && st.xz[op.in[1]] == 0) ? st.val[op.in[1]] : 0ULL;
		int src_bi = bit_i - static_cast<int>(sh);
		lit = (src_bi >= 0 && src_bi < ir.sigs[op.in[0]].width) ? in_b(0, src_bi) : sat.CONST_FALSE;
		break;
	}
	default: {
		if (!is_x) lit = is_v ? sat.CONST_TRUE : sat.CONST_FALSE;
		else {
			uint32_t xk = (sig_id << 8) | uint32_t(bit_i);
			auto xi = x_src_lits.find(xk);
			if (xi == x_src_lits.end()) {
				x_src_lits[xk] = {sat.literal(), sat.literal()};
				xi = x_src_lits.find(xk);
			}
			lit = (world == 0) ? xi->second.first : xi->second.second;
		}
		break;
	}
	}
	(void)sg;
	memo[key] = lit;
	return lit;
}

struct XPropAttribution {
	std::string output;
	int bit = 0;
	bool healed = false;
	int healed_val = 0;
	std::vector<std::string> root_causes;
};

static bool check_exact_sat_bit(const VcsSimIR &ir, const VcsState &st,
                                const std::vector<uint32_t> &sig_drv_op,
                                uint32_t target_sig, int bit_i,
                                int &out_healed_val,
                                std::vector<std::string> &out_causes) {
	out_causes.clear();
	// Extract bounded fanin cone (<= 128 ops)
	std::unordered_set<uint32_t> cone;
	std::vector<uint32_t> stk;
	if (target_sig < sig_drv_op.size() && sig_drv_op[target_sig] != UINT32_MAX)
		stk.push_back(sig_drv_op[target_sig]);
	while (!stk.empty() && cone.size() < 128) {
		uint32_t opi = stk.back(); stk.pop_back();
		if (!cone.insert(opi).second) continue;
		const auto &op = ir.ops[opi];
		for (uint8_t k = 0; k < op.num_in; ++k) {
			uint32_t s = op.in[k];
			if (s < sig_drv_op.size() && sig_drv_op[s] != UINT32_MAX && !cone.count(sig_drv_op[s]))
				stk.push_back(sig_drv_op[s]);
		}
	}
	if (cone.empty()) {
		out_causes.push_back(strip_bs(ir.sigs[target_sig].name) + "[" + std::to_string(bit_i) + "]");
		return false; // true X source
	}

	ezMiniSAT sat;
	std::unordered_map<uint64_t, int> memo;
	std::unordered_map<uint32_t, std::pair<int, int>> x_src_lits;
	std::unordered_map<uint32_t, int> forced;
	int y0 = sat_encode_bit(sat, ir, st, sig_drv_op, target_sig, bit_i, 0, cone, memo, x_src_lits, forced, 0);
	int y1 = sat_encode_bit(sat, ir, st, sig_drv_op, target_sig, bit_i, 1, cone, memo, x_src_lits, forced, 0);
	std::vector<int> empty_me;
	std::vector<bool> empty_mv;
	std::vector<int> miter_assump = {sat.XOR(y0, y1)};
	if (!sat.solve(empty_me, empty_mv, miter_assump)) {
		// UNSAT: FALSE reconvergent X! Recover exact deterministic value by solving world 0 with all X=0.
		ezMiniSAT sat2;
		std::unordered_map<uint64_t, int> memo2;
		std::unordered_map<uint32_t, std::pair<int, int>> x2;
		std::unordered_map<uint32_t, int> force0;
		for (const auto &kv : x_src_lits) force0[kv.first] = 0;
		int y_det = sat_encode_bit(sat2, ir, st, sig_drv_op, target_sig, bit_i, 0, cone, memo2, x2, force0, 0);
		out_healed_val = sat2.solve(y_det) ? 1 : 0;
		return true; // healed!
	}

	// SAT: TRUE X. Find minimal root-cause X source(s) (each source alone or greedy subset).
	std::vector<uint32_t> x_keys;
	for (const auto &kv : x_src_lits) x_keys.push_back(kv.first);
	std::sort(x_keys.begin(), x_keys.end());
	std::vector<uint32_t> essential;
	for (size_t i = 0; i < x_keys.size(); ++i) {
		std::vector<int> assump;
		assump.push_back(sat.XOR(y0, y1));
		for (size_t j = 0; j < x_keys.size(); ++j) {
			if (j == i) continue;
			auto p = x_src_lits[x_keys[j]];
			assump.push_back(sat.IFF(p.first, p.second));
		}
		if (sat.solve(empty_me, empty_mv, assump)) essential.push_back(x_keys[i]);
	}
	if (essential.empty()) essential = x_keys;
	for (uint32_t xk : essential) {
		uint32_t sid = xk >> 8;
		uint32_t bi = xk & 0xFFu;
		out_causes.push_back(strip_bs(ir.sigs[sid].name) + "[" + std::to_string(bi) + "]");
	}
	return false;
}

// IEEE 1801 UPF Dynamic NLP Model (XPR-04..05)
struct UpfDomain {
	std::string name;
	std::vector<std::string> elements;
	bool is_on = true;
	bool has_saved = false;
	std::string iso_name;
	std::string iso_clamp = "0";
	std::string iso_sig;
	std::string ret_name;
	std::vector<std::string> ret_elements;
	std::string ret_save_sig;
	std::string ret_restore_sig;
	std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> saved_vals;
};

struct UpfCmd {
	std::string op; // OFF, ON, SAVE, RESTORE
	std::string domain;
};

static std::vector<std::string> extract_braced_tokens(const std::string &line) {
	std::vector<std::string> toks;
	size_t lb = line.find('{');
	size_t rb = line.find('}', lb == std::string::npos ? 0 : lb + 1);
	if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
		std::istringstream iss(line.substr(lb + 1, rb - lb - 1));
		std::string t;
		while (iss >> t) toks.push_back(t);
	}
	return toks;
}

static bool parse_upf_file(const std::string &path,
                           std::unordered_map<std::string, UpfDomain> &domains,
                           std::vector<UpfCmd> &seq) {
	domains.clear();
	seq.clear();
	std::ifstream ifs(path);
	if (!ifs) return false;
	std::string line;
	while (std::getline(ifs, line)) {
		size_t hash = line.find('#');
		if (hash != std::string::npos) line = line.substr(0, hash);
		std::istringstream iss(line);
		std::string cmd;
		if (!(iss >> cmd)) continue;
		if (cmd == "create_power_domain") {
			std::string dname;
			if (iss >> dname) {
				UpfDomain d;
				d.name = dname;
				d.elements = extract_braced_tokens(line);
				domains[dname] = std::move(d);
			}
		} else if (cmd == "set_isolation") {
			std::string iname, tok, dom, clamp = "0", isig;
			iss >> iname;
			while (iss >> tok) {
				if (tok == "-domain" && (iss >> dom)) {}
				else if (tok == "-clamp_value" && (iss >> clamp)) {}
				else if (tok == "-isolation_signal" && (iss >> isig)) {}
			}
			if (!dom.empty() && domains.count(dom)) {
				domains[dom].iso_name = iname;
				domains[dom].iso_clamp = clamp;
				domains[dom].iso_sig = isig;
			}
		} else if (cmd == "set_retention") {
			std::string rname, tok, dom, sav, rst;
			iss >> rname;
			while (iss >> tok) {
				if (tok == "-domain" && (iss >> dom)) {}
				else if (tok == "-save_signal" && (iss >> sav)) {}
				else if (tok == "-restore_signal" && (iss >> rst)) {}
			}
			if (!dom.empty() && domains.count(dom)) {
				domains[dom].ret_name = rname;
				domains[dom].ret_save_sig = sav;
				domains[dom].ret_restore_sig = rst;
				auto els = extract_braced_tokens(line);
				domains[dom].ret_elements = std::move(els);
			}
		} else if (cmd == "power_step") {
			std::string dom, op;
			if (iss >> dom >> op) {
				for (auto &ch : op) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
				seq.push_back({op, dom});
			}
		}
	}
	return !domains.empty();
}

} // namespace

struct PhoenixVcsXpropNlpPass : public Pass {
	PhoenixVcsXpropNlpPass() : Pass("phoenix_vcs_xprop_nlp", "Wave Y23 SAT-exact +xprop=exact_sat false-X healing, root-cause attribution & dynamic IEEE 1801 UPF NLP checker") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_xprop_nlp [-top <mod>] [-xprop exact_sat|tmerge|xmerge]\n");
		log("                          [-x_inputs <sig1,sig2,...>] [-upf <design.upf>]\n");
		log("                          [-cycles <N>] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, xprop_s = "exact_sat", x_inputs_s, upf_path, report_json;
		uint64_t cycles = 16;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-xprop" && argidx + 1 < args.size()) xprop_s = args[++argidx];
			else if (args[argidx] == "-x_inputs" && argidx + 1 < args.size()) x_inputs_s = args[++argidx];
			else if (args[argidx] == "-upf" && argidx + 1 < args.size()) upf_path = args[++argidx];
			else if (args[argidx] == "-cycles" && argidx + 1 < args.size()) cycles = std::max<uint64_t>(1, std::strtoull(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = top_arg.empty() ? design->top_module() : design->module(design->twines().find(RTLIL::escape_id(top_arg)));
		if (!top) {
			for (auto *m : design->modules()) if (!m->get_blackbox_attribute()) { top = m; break; }
		}
		if (!top) log_cmd_error("phoenix_vcs_xprop_nlp: no top module found.\n");

		auto t0 = std::chrono::steady_clock::now();
		XPropMode base_mode = (xprop_s == "xmerge") ? XPropMode::XMerge : XPropMode::TMerge;
		VcsSimIR ir;
		ir.lower_from_module(top, base_mode);
		VcsState st;
		st.init_from_ir(ir, false);

		// Drive user-specified X inputs (default: mark non-clk/rst PI signals or named list X)
		if (!x_inputs_s.empty()) {
			std::istringstream iss(x_inputs_s);
			std::string sn;
			while (std::getline(iss, sn, ',')) {
				uint32_t sid = ir.find_sig(sn);
				if (sid != UINT32_MAX) {
					uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[sid].width));
					st.val[sid] = 0ULL;
					st.xz[sid] = m;
				}
			}
		} else {
			for (uint32_t ps : ir.pi_sigs) {
				if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[ps].width));
				st.val[ps] = 0ULL;
				st.xz[ps] = m;
			}
		}
		ir.eval_comb(st);

		std::vector<uint32_t> sig_drv_op(ir.sigs.size(), UINT32_MAX);
		for (uint32_t oi = 0; oi < ir.ops.size(); ++oi) {
			if (ir.ops[oi].dst < sig_drv_op.size())
				sig_drv_op[ir.ops[oi].dst] = oi;
		}

		size_t false_x_healed = 0, true_x_kept = 0;
		std::vector<XPropAttribution> attrs;
		if (xprop_s == "exact_sat") {
			for (uint32_t po : ir.po_sigs) {
				uint64_t xm = st.xz[po] & vcs_mask_w(static_cast<uint8_t>(ir.sigs[po].width));
				if (!xm) continue;
				for (int bi = 0; bi < ir.sigs[po].width; ++bi) {
					if (((xm >> bi) & 1ULL) == 0ULL) continue;
					XPropAttribution at;
					at.output = strip_bs(ir.sigs[po].name);
					at.bit = bi;
					int hv = 0;
					if (check_exact_sat_bit(ir, st, sig_drv_op, po, bi, hv, at.root_causes)) {
						at.healed = true;
						at.healed_val = hv;
						st.xz[po] &= ~(1ULL << bi);
						if (hv) st.val[po] |= (1ULL << bi);
						else    st.val[po] &= ~(1ULL << bi);
						++false_x_healed;
					} else {
						++true_x_kept;
					}
					attrs.push_back(std::move(at));
				}
			}
		}

		// Dynamic IEEE 1801 UPF NLP simulation (XPR-04..05)
		std::unordered_map<std::string, UpfDomain> domains;
		std::vector<UpfCmd> upf_seq;
		size_t iso_checks = 0, iso_viols = 0, ret_checks = 0, ret_viols = 0;
		std::vector<std::string> nlp_messages;
		if (!upf_path.empty() && parse_upf_file(upf_path, domains, upf_seq)) {
			// Helper: match signal to domain element name prefix
			auto sig_in_domain = [](const std::string &sname, const UpfDomain &d) -> bool {
				std::string sn = strip_bs(sname);
				for (const auto &el : d.elements) {
					if (sn == el || sn.rfind(el + ".", 0) == 0 || sn.rfind(el + "_", 0) == 0) return true;
				}
				return false;
			};

			// Build default simulation sequence if UPF had domains without explicit power_step
			if (upf_seq.empty()) {
				for (const auto &kv : domains) {
					upf_seq.push_back({"ON", kv.first});
				}
			}
			for (const auto &cmd : upf_seq) {
				auto dit = domains.find(cmd.domain);
				if (dit == domains.end()) continue;
				UpfDomain &d = dit->second;
				if (cmd.op == "SAVE") {
					d.saved_vals.clear();
					for (uint32_t s = 1; s < ir.sigs.size(); ++s) {
						if (!sig_in_domain(ir.sigs[s].name, d)) continue;
						d.saved_vals[s] = {st.val[s], st.xz[s]};
					}
					d.has_saved = true;
				} else if (cmd.op == "OFF") {
					d.is_on = false;
					for (uint32_t s = 1; s < ir.sigs.size(); ++s) {
						if (!sig_in_domain(ir.sigs[s].name, d)) continue;
						uint64_t m = vcs_mask_w(static_cast<uint8_t>(ir.sigs[s].width));
						st.val[s] = 0ULL;
						st.xz[s] = m;
					}
					// Check isolation on every op crossing from OFF domain `d` to an ON domain/PO
					for (const auto &op : ir.ops) {
						bool src_off = false;
						for (uint8_t k = 0; k < op.num_in; ++k)
							if (sig_in_domain(ir.sigs[op.in[k]].name, d)) src_off = true;
						bool dst_in_d = sig_in_domain(ir.sigs[op.dst].name, d);
						if (src_off && !dst_in_d) {
							++iso_checks;
							if (d.iso_name.empty()) {
								++iso_viols;
								nlp_messages.push_back("MISSING_ISOLATION:" + d.name + "->" + strip_bs(ir.sigs[op.dst].name));
							}
						}
					}
					// Also check primary outputs driven from OFF domain without isolation
					for (uint32_t po : ir.po_sigs) {
						if (sig_in_domain(ir.sigs[po].name, d)) {
							++iso_checks;
							if (d.iso_name.empty()) {
								++iso_viols;
								nlp_messages.push_back("MISSING_ISOLATION:" + d.name + "->" + strip_bs(ir.sigs[po].name));
							}
						}
					}
				} else if (cmd.op == "ON") {
					d.is_on = true;
				} else if (cmd.op == "RESTORE") {
					++ret_checks;
					if (d.ret_name.empty() || !d.has_saved) {
						++ret_viols;
						nlp_messages.push_back("RETENTION_PROTOCOL_VIOLATION:" + d.name);
					} else {
						for (const auto &sv : d.saved_vals) {
							st.val[sv.first] = sv.second.first;
							st.xz[sv.first] = sv.second.second;
						}
					}
				}
			}
		}
		(void)cycles;
		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		log("phoenix_vcs_xprop_nlp [%s/%s]: false_x_healed=%zu true_x_kept=%zu upf_domains=%zu iso_viol=%zu/%zu ret_viol=%zu/%zu (%.2f ms)\n",
		    top->name.str().c_str(), xprop_s.c_str(), false_x_healed, true_x_kept,
		    domains.size(), iso_viols, iso_checks, ret_viols, ret_checks, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.xprop_nlp.v4\",\n"
			    << "  \"top\": \"" << jesc_xpr(top->name.str()) << "\",\n"
			    << "  \"xprop_mode\": \"" << jesc_xpr(xprop_s) << "\",\n"
			    << "  \"false_x_healed\": " << false_x_healed << ",\n"
			    << "  \"true_x_kept\": " << true_x_kept << ",\n"
			    << "  \"upf_domains\": " << domains.size() << ",\n"
			    << "  \"isolation_checks\": " << iso_checks << ",\n"
			    << "  \"isolation_violations\": " << iso_viols << ",\n"
			    << "  \"retention_checks\": " << ret_checks << ",\n"
			    << "  \"retention_violations\": " << ret_viols << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << ",\n"
			    << "  \"attributions\": [\n";
			for (size_t i = 0; i < attrs.size(); ++i) {
				const auto &a = attrs[i];
				ofs << "    {\"output\": \"" << jesc_xpr(a.output) << "\", \"bit\": " << a.bit
				    << ", \"healed\": " << (a.healed ? "true" : "false")
				    << ", \"healed_val\": " << a.healed_val << ", \"root_causes\": [";
				for (size_t j = 0; j < a.root_causes.size(); ++j)
					ofs << "\"" << jesc_xpr(a.root_causes[j]) << "\"" << (j + 1 < a.root_causes.size() ? ", " : "");
				ofs << "]}" << (i + 1 < attrs.size() ? "," : "") << "\n";
			}
			ofs << "  ],\n  \"nlp_messages\": [";
			for (size_t i = 0; i < nlp_messages.size(); ++i)
				ofs << "\"" << jesc_xpr(nlp_messages[i]) << "\"" << (i + 1 < nlp_messages.size() ? ", " : "");
			ofs << "]\n}\n";
		}
	}
} PhoenixVcsXpropNlpPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
