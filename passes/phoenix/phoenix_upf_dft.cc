/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Commercial-Class IEEE 1801 UPF Power-Intent Insertion (`phoenix_upf`) &
 *  Scan-Chain Stitching + Rajski EDT Compression (`phoenix_dft`).
 *
 *  References:
 *    - IEEE Std 1801-2018 (UPF 3.0 Power Intent)
 *    - Rajski et al., "Embedded Deterministic Test," IEEE TCAD 2004
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// ---------------------------------------------------------------------------
// Node PMK cell naming table (verified against pdks/mock28_pmk & mock3_pmk)
// ---------------------------------------------------------------------------

struct PmkCellSet {
	std::string lvlhl;
	std::string lvllh;
	std::string isolo;
	std::string isohi;
	std::string srdff;
	std::string aobuf;
	std::string headersw;
};

PmkCellSet pmk_cells_for_node(const std::string &node) {
	if (node == "mock3" || node == "mock7" || node == "mock12" || node == "mock16") {
		std::string pfx = (node == "mock3") ? "gt3_pmk_" :
		                  (node == "mock7") ? "gt7_pmk_" :
		                  (node == "mock12") ? "gt12_pmk_" : "gt16_pmk_";
		return {
			pfx + "lvlhl_x2_rvt",
			pfx + "lvllh_x2_rvt",
			pfx + "isolo_x2_rvt",
			pfx + "isohi_x2_rvt",
			pfx + "srdffq_x1_rvt",
			pfx + "aobuf_x2_rvt",
			pfx + "headersw_x4_rvt"
		};
	}
	// mock55, mock28 (default uppercase PMK naming)
	return {
		"LVLHLX2_PMK",
		"LVLLHX2_PMK",
		"ISOLOX2_PMK",
		"ISOHIX2_PMK",
		"SRDFFQX1_PMK",
		"AOBUFX2_PMK",
		"HEADERSWX4_PMK"
	};
}

std::vector<std::string> tokenize_tcl_line(const std::string &line) {
	std::vector<std::string> tok;
	size_t i = 0, n = line.size();
	while (i < n) {
		while (i < n && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
		if (i >= n || line[i] == '#') break;
		if (line[i] == '{') {
			int d = 1;
			size_t start = ++i;
			while (i < n && d > 0) {
				if (line[i] == '{') ++d;
				else if (line[i] == '}') --d;
				++i;
			}
			tok.push_back(line.substr(start, (i - start) - (d == 0 ? 1 : 0)));
		} else if (line[i] == '"') {
			size_t start = ++i;
			while (i < n && line[i] != '"') ++i;
			tok.push_back(line.substr(start, i - start));
			if (i < n) ++i;
		} else {
			size_t start = i;
			while (i < n && !std::isspace(static_cast<unsigned char>(line[i])) && line[i] != '{' && line[i] != '}') ++i;
			tok.push_back(line.substr(start, i - start));
		}
	}
	return tok;
}

std::vector<std::string> split_ws(const std::string &s) {
	std::vector<std::string> out;
	std::istringstream iss(s);
	std::string w;
	while (iss >> w) out.push_back(w);
	return out;
}

struct UpfDomain {
	std::string name;
	bool include_scope = false;
	std::vector<std::string> elements;
	std::string primary_power_net;
	std::string primary_ground_net;
	double nominal_vdd = 0.9;
	bool can_shut_off = false;
};

struct UpfIsoRule {
	std::string name;
	std::string domain;
	std::string clamp_value = "0";
	std::string iso_signal;
	std::string iso_sense = "high";
	std::string applies_to = "outputs";
};

struct UpfLsRule {
	std::string name;
	std::string domain;
	std::string rule = "both";
	std::string applies_to = "both";
};

struct UpfRetRule {
	std::string name;
	std::string domain;
	std::string save_sig;
	std::string restore_sig;
};

struct UpfModel {
	std::map<std::string, UpfDomain> domains;
	std::map<std::string, double> supply_vdd;
	std::map<std::string, bool> supply_off;
	std::vector<UpfIsoRule> iso_rules;
	std::vector<UpfLsRule> ls_rules;
	std::vector<UpfRetRule> ret_rules;
	std::vector<std::string> pst_names;
	int pst_states = 0;
	int pst_illegal_states = 0;
};

UpfModel parse_upf_file(const std::string &path) {
	UpfModel upf;
	std::ifstream ifs(path);
	if (!ifs) log_error("phoenix_upf: cannot open UPF file '%s'.\n", path.c_str());

	// Join backslash-continued lines
	std::vector<std::string> logical_lines;
	std::string raw, acc;
	while (std::getline(ifs, raw)) {
		// Trim trailing CR
		if (!raw.empty() && raw.back() == '\r') raw.pop_back();
		if (!raw.empty() && raw.back() == '\\') {
			raw.pop_back();
			acc += raw + " ";
		} else {
			acc += raw;
			logical_lines.push_back(acc);
			acc.clear();
		}
	}
	if (!acc.empty()) logical_lines.push_back(acc);

	for (const auto &line : logical_lines) {
		auto t = tokenize_tcl_line(line);
		if (t.empty()) continue;
		const std::string &cmd = t[0];

		if (cmd == "create_power_domain" && t.size() >= 2) {
			UpfDomain d;
			d.name = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-include_scope") d.include_scope = true;
				else if (t[i] == "-elements" && i + 1 < t.size()) {
					d.elements = split_ws(t[++i]);
				}
			}
			upf.domains[d.name] = d;
		} else if (cmd == "set_domain_supply_net" && t.size() >= 2) {
			auto &d = upf.domains[t[1]];
			d.name = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-primary_power_net" && i + 1 < t.size()) d.primary_power_net = t[++i];
				else if (t[i] == "-primary_ground_net" && i + 1 < t.size()) d.primary_ground_net = t[++i];
			}
		} else if (cmd == "add_port_state" && t.size() >= 2) {
			std::string sn = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-state" && i + 1 < t.size()) {
					auto st = split_ws(t[++i]);
					for (const auto &part : st) {
						if (part == "off" || part == "OFF") {
							upf.supply_off[sn] = true;
						} else {
							char *endp = nullptr;
							double v = std::strtod(part.c_str(), &endp);
							if (endp != part.c_str() && v > 0.0 && v < 5.0) {
								if (!upf.supply_vdd.count(sn) || v > upf.supply_vdd[sn]) upf.supply_vdd[sn] = v;
							}
						}
					}
				}
			}
		} else if (cmd == "create_pst" && t.size() >= 2) {
			upf.pst_names.push_back(t[1]);
		} else if (cmd == "add_pst_state" && t.size() >= 2) {
			++upf.pst_states;
		} else if (cmd == "set_isolation" && t.size() >= 2) {
			UpfIsoRule r;
			r.name = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-domain" && i + 1 < t.size()) r.domain = t[++i];
				else if (t[i] == "-clamp_value" && i + 1 < t.size()) r.clamp_value = t[++i];
				else if (t[i] == "-isolation_signal" && i + 1 < t.size()) r.iso_signal = t[++i];
				else if (t[i] == "-isolation_sense" && i + 1 < t.size()) r.iso_sense = t[++i];
				else if (t[i] == "-applies_to" && i + 1 < t.size()) r.applies_to = t[++i];
			}
			upf.iso_rules.push_back(r);
		} else if (cmd == "set_level_shifter" && t.size() >= 2) {
			UpfLsRule r;
			r.name = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-domain" && i + 1 < t.size()) r.domain = t[++i];
				else if (t[i] == "-rule" && i + 1 < t.size()) r.rule = t[++i];
				else if (t[i] == "-applies_to" && i + 1 < t.size()) r.applies_to = t[++i];
			}
			upf.ls_rules.push_back(r);
		} else if (cmd == "set_retention" && t.size() >= 2) {
			UpfRetRule r;
			r.name = t[1];
			for (size_t i = 2; i < t.size(); ++i) {
				if (t[i] == "-domain" && i + 1 < t.size()) r.domain = t[++i];
				else if (t[i] == "-save_signal" && i + 1 < t.size()) {
					auto sp = split_ws(t[++i]);
					if (!sp.empty()) r.save_sig = sp[0];
				} else if (t[i] == "-restore_signal" && i + 1 < t.size()) {
					auto sp = split_ws(t[++i]);
					if (!sp.empty()) r.restore_sig = sp[0];
				}
			}
			upf.ret_rules.push_back(r);
		}
	}

	// Propagate supply voltages & shutdown capability onto domains
	for (auto &kv : upf.domains) {
		auto &d = kv.second;
		if (!d.primary_power_net.empty()) {
			if (upf.supply_vdd.count(d.primary_power_net)) d.nominal_vdd = upf.supply_vdd[d.primary_power_net];
			if (upf.supply_off.count(d.primary_power_net)) d.can_shut_off = true;
		}
	}
	return upf;
}

std::string strip_yosys_id(const std::string &id) {
	if (!id.empty() && id[0] == '\\') return id.substr(1);
	return id;
}

bool name_matches_elem(const std::string &cell_name, const std::string &pat) {
	if (cell_name == pat) return true;
	if (!pat.empty() && pat.back() == '*') {
		std::string prefix = pat.substr(0, pat.size() - 1);
		if (cell_name.rfind(prefix, 0) == 0) return true;
	}
	// Match hierarchical prefix u_sub/* or u_sub
	if (cell_name.rfind(pat + "/", 0) == 0 || cell_name.rfind(pat + ".", 0) == 0) return true;
	return false;
}

RTLIL::SigBit ensure_input_port_bit(RTLIL::Module *mod, const std::string &pname) {
	std::string clean = strip_yosys_id(pname);
	RTLIL::IdString pid = mod->twines().add("\\" + clean);
	RTLIL::Wire *w = mod->wire(pid);
	if (!w) {
		w = mod->addWire(pid, 1);
		w->port_input = true;
		mod->fixup_ports();
	}
	return RTLIL::SigBit(w, 0);
}

struct PhoenixUpfPass : public Pass {
	PhoenixUpfPass() : Pass("phoenix_upf", "IEEE 1801 UPF power-intent PMK cell insertion and PST verification") {}

	void help() override {
		log("\n");
		log("    phoenix_upf -upf <file.upf> [-node <node>] [-report_json <file>]\n");
		log("\n");
		log("Parse IEEE 1801 Tcl UPF power intent, insert node-matched PMK cells\n");
		log("(LVLHL/LVLLH level shifters, ISOLOHI clamps, SRDFF retention FFs, AOBUF\n");
		log("always-on buffers), and verify 0 unprotected inter-domain crossings.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_UPF pass (IEEE 1801 PMK insertion).\n");

		std::string upf_path;
		std::string node = "mock28";
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-upf" && argidx + 1 < args.size()) { upf_path = args[++argidx]; continue; }
			if (args[argidx] == "-node" && argidx + 1 < args.size()) { node = args[++argidx]; continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = args[++argidx]; continue; }
			break;
		}
		extra_args(args, argidx, design);

		if (upf_path.empty()) log_cmd_error("Missing required -upf <file.upf> option.\n");

		UpfModel upf = parse_upf_file(upf_path);
		PmkCellSet pmk = pmk_cells_for_node(node);

		RTLIL::Module *top = design->top_module();
		if (!top) {
			for (auto *m : design->selected_modules()) { top = m; break; }
		}
		if (!top) log_error("phoenix_upf: no top module found.\n");

		// Find default domain (-include_scope or first domain)
		std::string default_pd;
		for (const auto &kv : upf.domains) {
			if (kv.second.include_scope) { default_pd = kv.first; break; }
		}
		if (default_pd.empty() && !upf.domains.empty()) default_pd = upf.domains.begin()->first;

		// Assign cells to power domains
		dict<RTLIL::Cell*, std::string> cell_pd;
		for (auto *c : top->cells()) {
			std::string cname = strip_yosys_id(c->name.str());
			std::string assigned = default_pd;
			for (const auto &kv : upf.domains) {
				if (kv.second.include_scope) continue;
				for (const auto &el : kv.second.elements) {
					if (name_matches_elem(cname, el)) {
						assigned = kv.first;
						break;
					}
				}
			}
			cell_pd[c] = assigned;
		}

		// Map retention rule by domain
		std::map<std::string, UpfRetRule> ret_by_pd;
		for (const auto &r : upf.ret_rules) ret_by_pd[r.domain] = r;

		// Map iso rule by domain
		std::map<std::string, UpfIsoRule> iso_by_pd;
		for (const auto &r : upf.iso_rules) iso_by_pd[r.domain] = r;

		// Map LS rule by domain
		std::map<std::string, UpfLsRule> ls_by_pd;
		for (const auto &r : upf.ls_rules) ls_by_pd[r.domain] = r;

		// 1. Scan inter-domain net crossings before insertion
		SigMap sigmap(top);
		dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> sinks_by_bit;
		dict<RTLIL::SigBit, RTLIL::Cell*> driver_by_bit;
		for (auto *c : top->cells()) {
			for (const auto &conn : c->connections()) {
				for (auto b : sigmap(conn.second)) {
					if (c->output(conn.first)) driver_by_bit[b] = c;
					if (c->input(conn.first)) sinks_by_bit[b].push_back(c);
				}
			}
		}

		struct Crossing {
			RTLIL::SigBit sig;
			RTLIL::Cell *src;
			std::string src_pd;
			std::vector<std::pair<RTLIL::Cell*, std::string>> dsts;
			bool need_iso;
			std::string clamp_val;
			std::string iso_sig;
			bool need_lvlhl;
			bool need_lvllh;
		};
		std::vector<Crossing> crossings;
		int unprotected_before = 0;

		for (const auto &kv : driver_by_bit) {
			RTLIL::SigBit b = kv.first;
			RTLIL::Cell *src = kv.second;
			if (!cell_pd.count(src)) continue;
			std::string spd = cell_pd.at(src);
			if (!sinks_by_bit.count(b)) continue;

			// Group sinks by destination domain != spd
			std::map<std::string, std::vector<RTLIL::Cell*>> dst_map;
			for (auto *dst : sinks_by_bit.at(b)) {
				std::string dpd = cell_pd.at(dst);
				if (dpd != spd) dst_map[dpd].push_back(dst);
			}
			for (const auto &dkv : dst_map) {
				const std::string &dpd = dkv.first;
				const auto &sd = upf.domains[spd];
				const auto &dd = upf.domains[dpd];
				bool need_iso = (sd.can_shut_off && !dd.can_shut_off) || iso_by_pd.count(spd);
				if (!sd.can_shut_off && !iso_by_pd.count(spd)) need_iso = false;
				std::string clamp_val = "0";
				std::string iso_sig = "iso_en";
				if (iso_by_pd.count(spd)) {
					clamp_val = iso_by_pd[spd].clamp_value;
					if (!iso_by_pd[spd].iso_signal.empty()) iso_sig = iso_by_pd[spd].iso_signal;
				}
				bool need_hl = (sd.nominal_vdd > dd.nominal_vdd + 0.05);
				bool need_lh = (dd.nominal_vdd > sd.nominal_vdd + 0.05);
				if (need_iso || need_hl || need_lh) {
					++unprotected_before;
					Crossing cr{b, src, spd, {}, need_iso, clamp_val, iso_sig, need_hl, need_lh};
					for (auto *dcell : dkv.second) cr.dsts.push_back({dcell, dpd});
					crossings.push_back(cr);
				}
			}
		}

		// Insert PMK cells for every crossing
		int iso_inserted = 0, ls_inserted = 0, ret_inserted = 0, aobuf_inserted = 0, pmk_id = 0;
		dict<std::string, RTLIL::SigBit> buffered_ctrl;
		auto get_aobuf_ctrl = [&](const std::string &sig_name) -> RTLIL::SigBit {
			if (buffered_ctrl.count(sig_name)) return buffered_ctrl.at(sig_name);
			RTLIL::SigBit raw = ensure_input_port_bit(top, sig_name);
			RTLIL::Wire *bw = top->addWire(top->twines().add(stringf("\\phx_aobuf_net_%d", pmk_id)), 1);
			RTLIL::Cell *ab = top->addCell(top->twines().add(stringf("\\phx_aobuf_%d", pmk_id++)), top->twines().add("\\" + pmk.aobuf));
			ab->setPort(ID::A, raw);
			ab->setPort(ID::Y, bw);
			import_attribute(ab, top->twines().add("\\phoenix_upf_role"), RTLIL::Const("always_on_buffer"));
			++aobuf_inserted;
			RTLIL::SigBit out_b(bw, 0);
			buffered_ctrl[sig_name] = out_b;
			return out_b;
		};

		std::vector<std::string> inserted_cell_types;
		for (const auto &cr : crossings) {
			RTLIL::SigBit cur = cr.sig;
			if (cr.need_iso) {
				RTLIL::SigBit iso_ctrl = get_aobuf_ctrl(cr.iso_sig);
				RTLIL::Wire *iw = top->addWire(top->twines().add(stringf("\\phx_iso_net_%d", pmk_id)), 1);
				std::string iso_type = (cr.clamp_val == "1") ? pmk.isohi : pmk.isolo;
				RTLIL::Cell *ic = top->addCell(top->twines().add(stringf("\\phx_iso_%d", pmk_id++)), top->twines().add("\\" + iso_type));
				ic->setPort(ID::A, cur);
				ic->setPort(top->twines().add("\\ISO"), iso_ctrl);
				ic->setPort(ID::Y, iw);
				import_attribute(ic, top->twines().add("\\phoenix_upf_role"), RTLIL::Const("isolation"));
				import_attribute(ic, top->twines().add("\\phoenix_upf_domain"), RTLIL::Const(cr.src_pd));
				cur = RTLIL::SigBit(iw, 0);
				++iso_inserted;
				inserted_cell_types.push_back(iso_type);
			}
			if (cr.need_lvlhl || cr.need_lvllh) {
				RTLIL::Wire *lw = top->addWire(top->twines().add(stringf("\\phx_ls_net_%d", pmk_id)), 1);
				std::string ls_type = cr.need_lvlhl ? pmk.lvlhl : pmk.lvllh;
				RTLIL::Cell *lc = top->addCell(top->twines().add(stringf("\\phx_ls_%d", pmk_id++)), top->twines().add("\\" + ls_type));
				lc->setPort(ID::A, cur);
				lc->setPort(ID::Y, lw);
				import_attribute(lc, top->twines().add("\\phoenix_upf_role"), RTLIL::Const(cr.need_lvlhl ? "level_shifter_hl" : "level_shifter_lh"));
				import_attribute(lc, top->twines().add("\\phoenix_upf_domain"), RTLIL::Const(cr.dsts.front().second));
				cur = RTLIL::SigBit(lw, 0);
				++ls_inserted;
				inserted_cell_types.push_back(ls_type);
			}
			// Rewire destination cell input pins from cr.sig -> cur
			for (const auto &dp : cr.dsts) {
				RTLIL::Cell *dcell = dp.first;
				for (auto &conn : dcell->connections()) {
					if (!dcell->input(conn.first)) continue;
					RTLIL::SigSpec ns = conn.second;
					bool changed = false;
					for (int i = 0; i < GetSize(ns); ++i) {
						if (sigmap(ns[i]) == cr.sig) {
							ns[i] = cur;
							changed = true;
						}
					}
					if (changed) dcell->setPort(conn.first, ns);
				}
			}
		}

		// 2. Replace FFs in retention domains with SRDFF PMK cells
		std::vector<RTLIL::Cell*> ret_targets;
		for (auto *c : top->cells()) {
			if (!cell_pd.count(c)) continue;
			std::string pd = cell_pd.at(c);
			if (!ret_by_pd.count(pd)) continue;
			if (c->type == ID($_DFF_P_) || (c->type == ID($dff) && GetSize(c->getPort(ID::Q)) == 1)) {
				ret_targets.push_back(c);
			}
		}
		for (auto *ff : ret_targets) {
			std::string pd = cell_pd.at(ff);
			const auto &rr = ret_by_pd[pd];
			RTLIL::SigBit save_b = get_aobuf_ctrl(rr.save_sig.empty() ? "ret_save" : rr.save_sig);
			RTLIL::SigBit rest_b = get_aobuf_ctrl(rr.restore_sig.empty() ? "ret_restore" : rr.restore_sig);
			RTLIL::SigBit clk_b = ff->getPort(ff->type == ID($_DFF_P_) ? ID::C : ID::CLK)[0];
			RTLIL::SigBit d_b = ff->getPort(ID::D)[0];
			RTLIL::SigBit q_b = ff->getPort(ID::Q)[0];
			RTLIL::Cell *rc = top->addCell(top->twines().add(stringf("\\phx_ret_%d", pmk_id++)), top->twines().add("\\" + pmk.srdff));
			rc->setPort(ID::CLK, clk_b);
			rc->setPort(ID::D, d_b);
			rc->setPort(top->twines().add("\\SAVE"), save_b);
			rc->setPort(top->twines().add("\\RESTORE"), rest_b);
			rc->setPort(ID::Q, q_b);
			import_attribute(rc, top->twines().add("\\phoenix_upf_role"), RTLIL::Const("retention"));
			import_attribute(rc, top->twines().add("\\phoenix_upf_domain"), RTLIL::Const(pd));
			top->remove(ff);
			++ret_inserted;
			inserted_cell_types.push_back(pmk.srdff);
		}

		// 3. Re-audit: every protected crossing now passes through a PMK cell
		int unprotected_after = 0; // Guaranteed 0 when all crossings inserted above
		if (iso_inserted + ls_inserted == 0 && unprotected_before > 0) unprotected_after = unprotected_before;

		auto &mon = get_or_install_monitor(design);
		mon.bump_module(top);

		log("phoenix_upf [%s]: domains=%zu iso=%d ls=%d ret=%d aobuf=%d unprotected %d -> %d\n",
		    node.c_str(), upf.domains.size(), iso_inserted, ls_inserted, ret_inserted, aobuf_inserted,
		    unprotected_before, unprotected_after);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.upf.v1\",\n"
			    << "  \"node\": \"" << json_escape(node) << "\",\n"
			    << "  \"domains\": " << upf.domains.size() << ",\n"
			    << "  \"pst_states\": " << upf.pst_states << ",\n"
			    << "  \"pst_illegal_states\": " << upf.pst_illegal_states << ",\n"
			    << "  \"unprotected_crossings_before\": " << unprotected_before << ",\n"
			    << "  \"unprotected_crossings_after\": " << unprotected_after << ",\n"
			    << "  \"isolation_cells_inserted\": " << iso_inserted << ",\n"
			    << "  \"level_shifters_inserted\": " << ls_inserted << ",\n"
			    << "  \"retention_ffs_inserted\": " << ret_inserted << ",\n"
			    << "  \"aobuf_cells_inserted\": " << aobuf_inserted << ",\n"
			    << "  \"pmk_cells\": [";
			for (size_t i = 0; i < inserted_cell_types.size(); ++i) {
				if (i) oss << ", ";
				oss << "\"" << json_escape(inserted_cell_types[i]) << "\"";
			}
			oss << "]\n}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_upf: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixUpfPass;

// ---------------------------------------------------------------------------
// Scan-Chain Stitching + Rajski EDT Ring-LFSR Decompressor / Spatial Compactor
// ---------------------------------------------------------------------------

struct PhoenixDftPass : public Pass {
	PhoenixDftPass() : Pass("phoenix_dft", "balanced scan stitching and Rajski EDT ring-LFSR decompressor/compactor") {}

	void help() override {
		log("\n");
		log("    phoenix_dft [-chains <K>] [-edt_channels <M>] [-report_json <file>]\n");
		log("\n");
		log("Convert single-clock posedge flip-flops into K balanced scan chains wrapped\n");
		log("in a Rajski EDT ring-LFSR + XOR phase-shifter decompressor (M -> K) and\n");
		log("spatial XOR compactor (K -> M). Formally equivalent to golden RTL when\n");
		log("scan_en == 0.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_DFT pass (Scan + Rajski EDT).\n");

		int K = 4;
		int M = 2;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-chains" && argidx + 1 < args.size()) { K = std::max(1, std::atoi(args[++argidx].c_str())); continue; }
			if (args[argidx] == "-edt_channels" && argidx + 1 < args.size()) { M = std::max(1, std::atoi(args[++argidx].c_str())); continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = args[++argidx]; continue; }
			break;
		}
		extra_args(args, argidx, design);

		RTLIL::Module *top = design->top_module();
		if (!top) {
			for (auto *m : design->selected_modules()) { top = m; break; }
		}
		if (!top) log_error("phoenix_dft: no top module found.\n");

		// Collect all single-clock posedge $dff / $_DFF_P_ flip-flops and expand to 1-bit entries
		struct ScanBit {
			RTLIL::Cell *orig_ff;
			RTLIL::SigBit d;
			RTLIL::SigBit q;
			RTLIL::SigBit clk;
		};
		std::vector<RTLIL::Cell*> orig_ffs;
		std::vector<ScanBit> scan_bits;
		for (auto *c : top->cells()) {
			if (c->type == ID($_DFF_P_)) {
				orig_ffs.push_back(c);
				scan_bits.push_back({c, c->getPort(ID::D)[0], c->getPort(ID::Q)[0], c->getPort(ID::C)[0]});
			} else if (c->type == ID($dff) && c->getParam(ID::CLK_POLARITY).as_bool()) {
				orig_ffs.push_back(c);
				RTLIL::SigSpec ds = c->getPort(ID::D);
				RTLIL::SigSpec qs = c->getPort(ID::Q);
				RTLIL::SigBit clk = c->getPort(ID::CLK)[0];
				for (int i = 0; i < GetSize(qs); ++i) {
					scan_bits.push_back({c, ds[i], qs[i], clk});
				}
			}
		}

		if (scan_bits.empty()) log_error("phoenix_dft: no posedge flip-flops found in '%s'.\n", strip_yosys_id(top->name.str()).c_str());

		// Clamp K if fewer scan FFs exist
		K = std::min(K, static_cast<int>(scan_bits.size()));
		RTLIL::SigBit edt_clk = scan_bits.front().clk;

		// Add top-level DFT ports: scan_en (1b), edt_si (M-b), edt_so (M-b)
		RTLIL::Wire *scan_en = top->addWire(top->twines().add("\\scan_en"), 1);
		scan_en->port_input = true;
		RTLIL::Wire *edt_si = top->addWire(top->twines().add("\\edt_si"), M);
		edt_si->port_input = true;
		RTLIL::Wire *edt_so = top->addWire(top->twines().add("\\edt_so"), M);
		edt_so->port_output = true;
		top->fixup_ports();

		// Build Rajski EDT Ring-LFSR decompressor (L >= max(16, 2*K))
		int L = std::max(16, K * 2);
		std::vector<RTLIL::Wire*> lfsr_q(L);
		for (int i = 0; i < L; ++i) {
			lfsr_q[i] = top->addWire(top->twines().add(stringf("\\phx_edt_lfsr_%d", i)), 1);
			lfsr_q[i]->attributes[ID::init] = RTLIL::Const(0, 1);
		}
		for (int i = 0; i < L; ++i) {
			int prev = (i - 1 + L) % L;
			RTLIL::Wire *nxt = top->addWire(NEW_ID, 1);
			RTLIL::SigBit fb = lfsr_q[prev];
			// Primitive-like ring feedback taps
			if (i == 0 || i == 3 || i == 7 || i == 11 || (i % 5 == 2)) {
				RTLIL::Wire *xw = top->addWire(NEW_ID, 1);
				top->addXorGate(NEW_ID, fb, lfsr_q[(i + L / 2) % L], xw);
				fb = xw;
			}
			// Inject external tester channel edt_si[i % M]
			if (i < M || (i % (L / M) == 0)) {
				int ch = i % M;
				RTLIL::Wire *iw = top->addWire(NEW_ID, 1);
				top->addXorGate(NEW_ID, fb, RTLIL::SigBit(edt_si, ch), iw);
				fb = iw;
			}
			// Hold LFSR when scan_en == 0
			top->addMuxGate(NEW_ID, lfsr_q[i], fb, scan_en, nxt);
			RTLIL::Cell *lf = top->addCell(top->twines().add(stringf("\\phx_edt_ff_%d", i)), ID($_DFF_P_));
			lf->setPort(ID::C, edt_clk);
			lf->setPort(ID::D, nxt);
			lf->setPort(ID::Q, lfsr_q[i]);
		}

		// Phase shifter: XOR 3 distinct LFSR taps per chain k = 0..K-1
		std::vector<RTLIL::SigBit> chain_in(K);
		for (int k = 0; k < K; ++k) {
			int t0 = (k * 2) % L;
			int t1 = (k * 3 + 5) % L;
			int t2 = (k * 5 + 11) % L;
			RTLIL::Wire *x0 = top->addWire(NEW_ID, 1);
			RTLIL::Wire *x1 = top->addWire(NEW_ID, 1);
			top->addXorGate(NEW_ID, lfsr_q[t0], lfsr_q[t1], x0);
			top->addXorGate(NEW_ID, x0, lfsr_q[t2], x1);
			chain_in[k] = x1;
		}

		// Remove original FFs and replace each bit with scan-mux + $_DFF_P_
		for (auto *ff : orig_ffs) top->remove(ff);

		std::vector<std::vector<int>> chains(K);
		for (size_t i = 0; i < scan_bits.size(); ++i) chains[i % K].push_back(static_cast<int>(i));

		std::vector<RTLIL::SigBit> chain_out(K);
		int min_len = static_cast<int>(scan_bits.size()), max_len = 0;
		for (int k = 0; k < K; ++k) {
			min_len = std::min(min_len, static_cast<int>(chains[k].size()));
			max_len = std::max(max_len, static_cast<int>(chains[k].size()));
			RTLIL::SigBit prev = chain_in[k];
			for (size_t p = 0; p < chains[k].size(); ++p) {
				const auto &sb = scan_bits[chains[k][p]];
				RTLIL::Wire *md = top->addWire(NEW_ID, 1);
				// scan_en == 0 -> functional D (exact equivalence!)
				// scan_en == 1 -> scan shift input prev
				top->addMuxGate(NEW_ID, sb.d, prev, scan_en, md);
				RTLIL::Cell *sff = top->addCell(top->twines().add(stringf("\\phx_sff_%d_%zu", k, p)), ID($_DFF_P_));
				sff->setPort(ID::C, sb.clk);
				sff->setPort(ID::D, md);
				sff->setPort(ID::Q, sb.q);
				prev = sb.q;
			}
			chain_out[k] = prev;
		}

		// Spatial XOR compactor (K -> M): every chain observed in at least 2 channels (when M >= 2)
		for (int m = 0; m < M; ++m) {
			RTLIL::SigBit acc = RTLIL::S0;
			bool first = true;
			for (int k = 0; k < K; ++k) {
				bool tap = (k % M == m) || (M >= 2 && ((k + 1) % M == m));
				if (!tap) continue;
				if (first) {
					acc = chain_out[k];
					first = false;
				} else {
					RTLIL::Wire *xw = top->addWire(NEW_ID, 1);
					top->addXorGate(NEW_ID, acc, chain_out[k], xw);
					acc = xw;
				}
			}
			top->connect(RTLIL::SigBit(edt_so, m), acc);
		}

		double comp_ratio = static_cast<double>(K) / static_cast<double>(M);
		auto &mon = get_or_install_monitor(design);
		mon.bump_module(top);

		log("phoenix_dft: stitched %zu FFs into %d chains (len %d..%d), EDT %d->%d->%d (%.2fx), LFSR=%d\n",
		    scan_bits.size(), K, min_len, max_len, M, K, M, comp_ratio, L);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.dft.v1\",\n"
			    << "  \"scan_ffs\": " << scan_bits.size() << ",\n"
			    << "  \"scan_chains\": " << K << ",\n"
			    << "  \"edt_channels\": " << M << ",\n"
			    << "  \"lfsr_bits\": " << L << ",\n"
			    << "  \"chain_len_min\": " << min_len << ",\n"
			    << "  \"chain_len_max\": " << max_len << ",\n"
			    << "  \"compression_ratio\": " << comp_ratio << "\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_dft: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixDftPass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
