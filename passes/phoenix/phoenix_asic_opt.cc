/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y4: Incremental Lagrangian Relaxation (`LR`) Simultaneous Gate Sizing
 *             & Multi-Vt Assignment with ETM Temperature/CTE Stress Derate (`phoenix_asic_opt`),
 *             plus GUI Scene Graph Exporter (`phoenix_gui_export`).
 *  References:
 *    - Flach et al., "Effective Method for Simultaneous Gate Sizing and Vth Assignment
 *      Using Lagrangian Relaxation," ICCAD 2014
 *    - Puget, Flach, Reis, & Johann / Dimitrakopoulos, "Incremental Lagrangian Relaxation
 *      Based Discrete Gate Sizing and Threshold Voltage Assignment," Electronics 2021
 *    - Smith, Phys. Rev. 1954 & Ryu et al., IEEE TDMR 2012 (piezoresistive timing derate)
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/techmap/libparse.h"
#include "kernel/gzip.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <queue>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

struct LibCellInfo {
	std::string name;
	std::string vt_class = "RVT";
	std::string family_key;      // pin-signature + base cell name stripped of Vt & drive suffix
	double area_um2 = 1.0;
	double leakage_nw = 1.0;
	double cin_pf = 0.002;
	double r_drive_kohm = 1.0;
	double d0_ps = 10.0;
	std::vector<std::string> inputs;
	std::vector<std::string> outputs;
	std::string pin_sig;         // sorted inputs|outputs for pin-identical swapping
	bool is_seq = false;
	bool dont_use = false;
	double drive_strength = 1.0;
};

std::string detect_vt_class(const std::string &lib_name, const std::string &cell_name) {
	auto up = [](std::string s) {
		for (auto &ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
		return s;
	};
	std::string lc = up(cell_name);
	std::string ln = up(lib_name);
	if (lc.find("SLVT") != std::string::npos || lc.ends_with("_SL") || ln.find("SLVT") != std::string::npos) return "SLVT";
	if (lc.find("LVT") != std::string::npos || lc.ends_with("_L") || ln.find("LVT") != std::string::npos) return "LVT";
	if (lc.find("HVT") != std::string::npos || lc.ends_with("_H") || ln.find("HVT") != std::string::npos) return "HVT";
	if (lc.find("SVT") != std::string::npos || ln.find("SVT") != std::string::npos) return "SVT";
	return "RVT";
}

double vt_delay_factor(const std::string &vt) {
	if (vt == "SLVT") return 0.78;
	if (vt == "LVT")  return 0.87;
	if (vt == "SVT" || vt == "RVT") return 1.00;
	if (vt == "HVT")  return 1.24;
	return 1.00;
}

double vt_leakage_factor(const std::string &vt) {
	if (vt == "SLVT") return 8.00;
	if (vt == "LVT")  return 3.20;
	if (vt == "SVT" || vt == "RVT") return 1.00;
	if (vt == "HVT")  return 0.24;
	return 1.00;
}

std::string parse_drive_and_stem(const std::string &cell_name, double &drive_out) {
	drive_out = 1.0;
	// Strip known Vt suffixes across mock55/28 (_9TSVT/_9THVT/_9TLVT), mock16/12/7 (_R/_H/_L/_SL), mock3 (_rvt/_hvt/_lvt)
	static const std::regex vt_re(R"((_9T(SVT|HVT|LVT)|_(SL|H|R|L)|_(slvt|lvt|rvt|svt|hvt))$)", std::regex::icase);
	std::string stem = std::regex_replace(cell_name, vt_re, "");
	static const std::regex drv_re(R"(([Xx])(\d+(?:p\d+)?)$)");
	std::smatch m;
	if (std::regex_search(stem, m, drv_re)) {
		std::string num = m[2].str();
		for (auto &ch : num) if (ch == 'p') ch = '.';
		drive_out = std::max(0.25, std::atof(num.c_str()));
		stem = stem.substr(0, static_cast<size_t>(m.position()));
	}
	return stem;
}

double parse_node_base_fo4_ps(const std::string &node) {
	if (node == "mock55") return 40.4;
	if (node == "mock28") return 19.9;
	if (node == "mock16") return 11.2;
	if (node == "mock12") return 9.7;
	if (node == "mock7")  return 7.0;
	if (node == "mock3")  return 5.1;
	return 15.0;
}

double compute_etm_delay_derate(double temp_c, double cte_stress_mpa, const std::string &node) {
	// Combined temperature mobility/Vth + Smith/Ryu piezoresistive stress factor
	// Note: FinFET/GAA (mock16..mock3) exhibit reduced / inverted temp sensitivity at low VDD
	bool is_3d = (node == "mock16" || node == "mock12" || node == "mock7" || node == "mock3");
	double dt = temp_c - 25.0;
	double temp_fac = is_3d ? (1.0 + 0.00055 * dt) : (1.0 + 0.00145 * dt);
	// Effective biaxial piezoresistance coefficient (~0.025 % / MPa worst-case timing shift)
	double cte_fac = 1.0 + 0.00025 * std::max(0.0, std::abs(cte_stress_mpa));
	return std::clamp(temp_fac * cte_fac, 0.70, 1.85);
}

void load_liberty_cells(const std::string &path,
                        double base_fo4_ps,
                        dict<std::string, LibCellInfo> &cells_by_name,
                        dict<std::string, std::vector<std::string>> &families) {
	std::istream *ifs = uncompressed(path);
	if (!ifs)
		log_error("phoenix_asic_opt: cannot open liberty '%s'\n", path.c_str());

	LibertyParser parser(*ifs, path, LibertyFilter::all());
	delete ifs;
	if (!parser.ast || parser.ast->id != "library")
		return;

	std::string lib_name = parser.ast->args.empty() ? path : parser.ast->args[0];
	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id != "cell" || ch->args.empty()) continue;
		LibCellInfo info;
		info.name = ch->args[0];
		info.vt_class = detect_vt_class(lib_name, info.name);
		std::string stem = parse_drive_and_stem(info.name, info.drive_strength);

		double cap_sum = 0.0;
		int cap_cnt = 0;
		double area = 0.0;
		double leak = 0.0;
		for (const LibertyAst *cc : ch->children) {
			if (cc->id == "area" && !cc->value.empty()) {
				area = std::atof(cc->value.c_str());
			} else if (cc->id == "cell_leakage_power" && !cc->value.empty()) {
				leak = std::atof(cc->value.c_str());
			} else if (cc->id == "dont_use" && (cc->value == "true" || cc->value == "1")) {
				info.dont_use = true;
			} else if (cc->id == "ff" || cc->id == "latch") {
				info.is_seq = true;
			} else if (cc->id == "pin" && !cc->args.empty()) {
				std::string pname = cc->args[0];
				std::string dir;
				double cval = 0.0;
				for (const LibertyAst *pc : cc->children) {
					if (pc->id == "direction") dir = pc->value;
					else if (pc->id == "capacitance") cval = std::atof(pc->value.c_str());
				}
				if (dir == "output") {
					info.outputs.push_back(pname);
				} else if (dir == "input") {
					info.inputs.push_back(pname);
					if (cval > 0.0) { cap_sum += cval; ++cap_cnt; }
				}
			}
		}
		std::sort(info.inputs.begin(), info.inputs.end());
		std::sort(info.outputs.begin(), info.outputs.end());
		std::ostringstream psig;
		for (const auto &p : info.inputs) psig << "I:" << p << ",";
		psig << "|";
		for (const auto &p : info.outputs) psig << "O:" << p << ",";
		info.pin_sig = psig.str();
		info.family_key = stem + "#" + info.pin_sig;
		info.area_um2 = area > 0.0 ? area : (0.5 + 0.35 * info.drive_strength);
		double avg_c = cap_cnt > 0 ? (cap_sum / cap_cnt) : (0.0012 * info.drive_strength);
		info.cin_pf = std::max(0.0002, avg_c);
		// Intrinsic delay & drive resistance anchored to node FO4 and Vt/drive
		double vtf = vt_delay_factor(info.vt_class);
		info.d0_ps = base_fo4_ps * 0.28 * vtf * (1.0 + 0.04 * std::log2(std::max(1.0, info.drive_strength)));
		info.r_drive_kohm = (base_fo4_ps * 0.18 * vtf) / (info.drive_strength * std::max(0.001, avg_c * 100.0));
		info.leakage_nw = leak > 0.0 ? leak : (info.area_um2 * vt_leakage_factor(info.vt_class));

		if (!cells_by_name.count(info.name)) {
			cells_by_name[info.name] = info;
			if (!info.dont_use && !info.is_seq && !info.outputs.empty())
				families[info.family_key].push_back(info.name);
		}
	}
}

struct TimingNode {
	RTLIL::Cell *cell = nullptr;
	std::string orig_type;
	std::string cur_type;
	std::string family_key;
	bool is_seq = false;
	std::vector<int> fanin;
	std::vector<int> fanout;
	double at_ps = 0.0;
	double rt_ps = 0.0;
	double slack_ps = 0.0;
	double delay_ps = 0.0;
	double load_pf = 0.001;
	double lm = 1.0; // Lagrange multiplier
};

struct StaResult {
	double wns_ps = 0.0;
	double tns_ps = 0.0;
	double total_leakage = 0.0;
	double total_area = 0.0;
	std::vector<int> crit_path;
};

const LibCellInfo *lookup_cell(const dict<std::string, LibCellInfo> &lib, const std::string &name) {
	std::string k = name;
	if (!k.empty() && k[0] == '\\') k = k.substr(1);
	auto it = lib.find(k);
	return it == lib.end() ? nullptr : &it->second;
}

double cell_stage_delay_ps(const LibCellInfo *info, double load_pf, double derate) {
	if (!info) return 10.0 * derate;
	return (info->d0_ps + info->r_drive_kohm * load_pf * 1000.0) * derate;
}

StaResult run_static_timing(std::vector<TimingNode> &nodes,
                            const std::vector<int> &topo,
                            const dict<std::string, LibCellInfo> &lib,
                            double clock_period_ps,
                            double derate,
                            double wire_cap_pf_per_fo) {
	StaResult res;
	// 1. Load & stage delay evaluation
	for (auto &n : nodes) {
		const auto *info = lookup_cell(lib, n.cur_type);
		double c_load = wire_cap_pf_per_fo * std::max<size_t>(1, n.fanout.size());
		for (int v : n.fanout) {
			const auto *vi = lookup_cell(lib, nodes[v].cur_type);
			c_load += vi ? vi->cin_pf : 0.0015;
		}
		n.load_pf = c_load;
		n.delay_ps = n.is_seq ? 0.0 : cell_stage_delay_ps(info, c_load, derate);
		if (info) {
			res.total_leakage += info->leakage_nw;
			res.total_area += info->area_um2;
		}
	}

	// 2. Forward arrival propagation
	std::vector<int> pred(nodes.size(), -1);
	for (int u : topo) {
		auto &nu = nodes[u];
		double arr = 0.0;
		for (int p : nu.fanin) {
			if (!nodes[p].is_seq) {
				double cand = nodes[p].at_ps + nodes[p].delay_ps;
				if (cand > arr) {
					arr = cand;
					pred[u] = p;
				}
			}
		}
		nu.at_ps = arr;
	}

	// 3. Backward required time propagation & slack
	double max_at = 0.0;
	int worst_node = -1;
	for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
		double ep_at = nodes[i].at_ps + nodes[i].delay_ps;
		if (!nodes[i].is_seq && ep_at > max_at) {
			max_at = ep_at;
			worst_node = i;
		}
		nodes[i].rt_ps = clock_period_ps;
	}
	for (auto it = topo.rbegin(); it != topo.rend(); ++it) {
		int u = *it;
		auto &nu = nodes[u];
		if (nu.is_seq) {
			nu.rt_ps = clock_period_ps;
			nu.slack_ps = clock_period_ps - nu.at_ps;
			continue;
		}
		double req = clock_period_ps;
		for (int v : nu.fanout) {
			if (!nodes[v].is_seq)
				req = std::min(req, nodes[v].rt_ps);
			else
				req = std::min(req, clock_period_ps);
		}
		nu.rt_ps = req;
		nu.slack_ps = nu.rt_ps - (nu.at_ps + nu.delay_ps);
	}

	res.wns_ps = std::numeric_limits<double>::infinity();
	for (const auto &n : nodes) {
		if (!n.is_seq && n.fanout.empty()) {
			if (n.slack_ps < res.wns_ps) res.wns_ps = n.slack_ps;
			if (n.slack_ps < 0.0) res.tns_ps += n.slack_ps;
		}
	}
	if (!std::isfinite(res.wns_ps))
		res.wns_ps = clock_period_ps - max_at;

	// Reconstruct worst critical path
	int cur = worst_node;
	int guard = 0;
	while (cur >= 0 && guard++ < static_cast<int>(nodes.size()) + 2) {
		res.crit_path.push_back(cur);
		cur = pred[cur];
	}
	std::reverse(res.crit_path.begin(), res.crit_path.end());
	return res;
}

void build_timing_graph(RTLIL::Module *mod,
                        const dict<std::string, LibCellInfo> &lib,
                        std::vector<TimingNode> &nodes,
                        std::vector<int> &topo) {
	SigMap sigmap(mod);
	nodes.clear();
	dict<RTLIL::SigBit, int> bit_driver;
	std::vector<RTLIL::Cell*> cells;
	for (auto *c : mod->cells()) cells.push_back(c);
	std::sort(cells.begin(), cells.end(), [](const RTLIL::Cell *a, const RTLIL::Cell *b) {
		return a->name.str() < b->name.str();
	});

	nodes.reserve(cells.size());
	for (auto *c : cells) {
		TimingNode tn;
		tn.cell = c;
		tn.orig_type = c->type.str();
		if (!tn.orig_type.empty() && tn.orig_type[0] == '\\')
			tn.orig_type = tn.orig_type.substr(1);
		tn.cur_type = tn.orig_type;
		const auto *info = lookup_cell(lib, tn.cur_type);
		tn.is_seq = is_ff_cell(c) || (info && info->is_seq);
		if (info) tn.family_key = info->family_key;
		int idx = static_cast<int>(nodes.size());
		nodes.push_back(std::move(tn));
		if (!nodes[idx].is_seq) {
			for (const auto &kv : c->connections()) {
				if (is_cell_comb_driver(c, kv.first)) {
					for (auto b : sigmap(kv.second))
						if (b.wire) bit_driver[b] = idx;
				}
			}
		}
	}

	for (int v = 0; v < static_cast<int>(nodes.size()); ++v) {
		if (nodes[v].is_seq) continue;
		RTLIL::Cell *c = nodes[v].cell;
		for (const auto &kv : c->connections()) {
			if (!is_cell_comb_driver(c, kv.first)) {
				for (auto b : sigmap(kv.second)) {
					auto it = bit_driver.find(b);
					if (it != bit_driver.end() && it->second != v) {
						nodes[v].fanin.push_back(it->second);
						nodes[it->second].fanout.push_back(v);
					}
				}
			}
		}
	}

	std::vector<int> indeg(nodes.size(), 0);
	for (int u = 0; u < static_cast<int>(nodes.size()); ++u) {
		std::sort(nodes[u].fanin.begin(), nodes[u].fanin.end());
		nodes[u].fanin.erase(std::unique(nodes[u].fanin.begin(), nodes[u].fanin.end()), nodes[u].fanin.end());
		std::sort(nodes[u].fanout.begin(), nodes[u].fanout.end());
		nodes[u].fanout.erase(std::unique(nodes[u].fanout.begin(), nodes[u].fanout.end()), nodes[u].fanout.end());
		indeg[u] = static_cast<int>(nodes[u].fanin.size());
	}

	topo.clear();
	topo.reserve(nodes.size());
	std::queue<int> q;
	for (int u = 0; u < static_cast<int>(nodes.size()); ++u)
		if (indeg[u] == 0) q.push(u);
	while (!q.empty()) {
		int u = q.front();
		q.pop();
		topo.push_back(u);
		for (int v : nodes[u].fanout) {
			if (--indeg[v] == 0) q.push(v);
		}
	}
}

} // namespace

struct PhoenixAsicOptPass : public Pass {
	PhoenixAsicOptPass() : Pass("phoenix_asic_opt", "Incremental Lagrangian Relaxation gate sizing & multi-Vt ETM optimizer") {}

	void help() override {
		log("\n");
		log("    phoenix_asic_opt -liberty <default_lib> [-extra_vt_lib <lib>...]\n");
		log("                     [-clock_period_ps <T>] [-lr_iters <K>] [-temp_c <T>]\n");
		log("                     [-cte_stress_mpa <S>] [-node <mock55..mock3>] [-report_json <file>]\n");
		log("\n");
		log("Implements Incremental Lagrangian Relaxation (Flach ICCAD 2014 / Puget 2021) simultaneous\n");
		log("discrete gate sizing and multi-Vt assignment with ETM temperature and CTE piezoresistive\n");
		log("stress derating. Swaps strictly pin-identical footprint-equivalent cells.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string def_lib;
		std::vector<std::string> extra_libs;
		std::string node = "mock28";
		std::string report_json;
		double clock_ps = 0.0;
		double temp_c = 25.0;
		double cte_stress_mpa = 0.0;
		int lr_iters = 6;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				def_lib = args[++argidx];
			} else if (args[argidx] == "-extra_vt_lib" && argidx + 1 < args.size()) {
				extra_libs.push_back(args[++argidx]);
			} else if (args[argidx] == "-clock_period_ps" && argidx + 1 < args.size()) {
				clock_ps = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-lr_iters" && argidx + 1 < args.size()) {
				lr_iters = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-temp_c" && argidx + 1 < args.size()) {
				temp_c = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-cte_stress_mpa" && argidx + 1 < args.size()) {
				cte_stress_mpa = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-node" && argidx + 1 < args.size()) {
				node = args[++argidx];
			} else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, true);

		if (def_lib.empty())
			log_cmd_error("Missing required -liberty <default_lib>!\n");

		double base_fo4 = parse_node_base_fo4_ps(node);
		double derate = compute_etm_delay_derate(temp_c, cte_stress_mpa, node);
		double wire_cap = 0.00035;

		dict<std::string, LibCellInfo> lib;
		dict<std::string, std::vector<std::string>> families;
		load_liberty_cells(def_lib, base_fo4, lib, families);
		for (const auto &el : extra_libs)
			load_liberty_cells(el, base_fo4, lib, families);

		auto &tel = get_telemetry(design);
		tel.etm_temp_c = temp_c;
		tel.etm_cte_stress_mpa = cte_stress_mpa;
		tel.etm_delay_derate = derate;

		double total_leak_before = 0.0, total_leak_after = 0.0;
		double total_area_before = 0.0, total_area_after = 0.0;
		double worst_wns_before = std::numeric_limits<double>::infinity();
		double worst_wns_after = std::numeric_limits<double>::infinity();
		uint64_t total_swapped = 0;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute() || mod->cells_.empty()) continue;
			std::vector<TimingNode> nodes;
			std::vector<int> topo;
			build_timing_graph(mod, lib, nodes, topo);
			if (nodes.empty()) continue;

			// Auto-pick tight target clock period if unspecified so LR exercises both timing & leakage recovery
			StaResult init_probe = run_static_timing(nodes, topo, lib, 1e6, derate, wire_cap);
			double target_clk = clock_ps > 0.0 ? clock_ps : std::max(base_fo4 * 2.0, (1e6 - init_probe.wns_ps) * 0.96);
			StaResult before = run_static_timing(nodes, topo, lib, target_clk, derate, wire_cap);

			total_leak_before += before.total_leakage;
			total_area_before += before.total_area;
			worst_wns_before = std::min(worst_wns_before, before.wns_ps);

			// Initialize Lagrange multipliers (Puget/Flach 2021 incremental exponential initialization)
			for (auto &n : nodes) {
				double norm_sl = n.slack_ps / std::max(1.0, target_clk);
				n.lm = std::clamp(std::exp(-3.0 * norm_sl), 0.05, 50.0);
			}

			// Incremental Lagrangian Relaxation loop
			for (int it = 0; it < lr_iters; ++it) {
				for (int u : topo) {
					auto &nu = nodes[u];
					if (nu.is_seq || nu.family_key.empty() || !families.count(nu.family_key)) continue;
					const auto &cands = families.at(nu.family_key);
					if (cands.size() <= 1) continue;

					double best_cost = std::numeric_limits<double>::infinity();
					std::string best_name = nu.cur_type;
					double lam_sum = nu.lm;
					for (int v : nu.fanout) lam_sum += 0.5 * nodes[v].lm;

					for (const auto &cname : cands) {
						const auto *ci = lookup_cell(lib, cname);
						if (!ci || ci->dont_use) continue;
						double d_self = cell_stage_delay_ps(ci, nu.load_pf, derate);
						double d_fanin_pen = 0.0;
						for (int p : nu.fanin) {
							const auto *pi = lookup_cell(lib, nodes[p].cur_type);
							if (pi) d_fanin_pen += nodes[p].lm * pi->r_drive_kohm * ci->cin_pf * 1000.0 * derate;
						}
						// Local Lagrangian: leakage + lambda * local delay impact
						double lcost = ci->leakage_nw + 0.15 * lam_sum * d_self + 0.15 * d_fanin_pen;
						if (lcost < best_cost) {
							best_cost = lcost;
							best_name = cname;
						}
					}
					nu.cur_type = best_name;
				}
				StaResult st = run_static_timing(nodes, topo, lib, target_clk, derate, wire_cap);
				// Subgradient dual multiplier update with KKT projection (>= 0.01)
				for (auto &n : nodes) {
					if (n.is_seq) continue;
					double ratio = (n.at_ps + n.delay_ps) / std::max(1.0, n.rt_ps);
					ratio = std::clamp(ratio, 0.70, 1.45);
					n.lm = std::clamp(n.lm * std::pow(ratio, 1.8), 0.01, 500.0);
				}
				(void)st;
			}

			// Commit strictly pin-identical swaps to RTLIL
			uint64_t mod_swapped = 0;
			for (const auto &n : nodes) {
				if (n.cur_type != n.orig_type && n.cell != nullptr) {
					const auto *oi = lookup_cell(lib, n.orig_type);
					const auto *ni = lookup_cell(lib, n.cur_type);
					if (oi && ni && oi->pin_sig == ni->pin_sig) {
						n.cell->type = design->twines().add(RTLIL::escape_id(n.cur_type));
						++mod_swapped;
					}
				}
			}
			total_swapped += mod_swapped;
			StaResult after = run_static_timing(nodes, topo, lib, target_clk, derate, wire_cap);
			total_leak_after += after.total_leakage;
			total_area_after += after.total_area;
			worst_wns_after = std::min(worst_wns_after, after.wns_ps);

			log("phoenix_asic_opt [%s]: node=%s T=%.1fC sig=%.1fMPa derate=%.4f swapped=%llu WNS %.2f->%.2f ps leak %.3f->%.3f\n",
			    mod->name.str().c_str(), node.c_str(), temp_c, cte_stress_mpa, derate,
			    (unsigned long long)mod_swapped, before.wns_ps, after.wns_ps,
			    before.total_leakage, after.total_leakage);
		}

		if (!std::isfinite(worst_wns_before)) worst_wns_before = 0.0;
		if (!std::isfinite(worst_wns_after)) worst_wns_after = 0.0;

		tel.lr_iters_run = lr_iters;
		tel.lr_cells_swapped += total_swapped;
		tel.lr_wns_before_ps = worst_wns_before;
		tel.lr_wns_after_ps = worst_wns_after;
		tel.lr_leakage_before = total_leak_before;
		tel.lr_leakage_after = total_leak_after;

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.yosys.lr_sizer.v1\",\n";
			ofs << "  \"node\": \"" << json_escape(node) << "\",\n";
			ofs << "  \"temp_c\": " << temp_c << ",\n";
			ofs << "  \"cte_stress_mpa\": " << cte_stress_mpa << ",\n";
			ofs << "  \"etm_delay_derate\": " << derate << ",\n";
			ofs << "  \"lr_iters\": " << lr_iters << ",\n";
			ofs << "  \"cells_swapped\": " << total_swapped << ",\n";
			ofs << "  \"wns_before_ps\": " << worst_wns_before << ",\n";
			ofs << "  \"wns_after_ps\": " << worst_wns_after << ",\n";
			ofs << "  \"leakage_before\": " << total_leak_before << ",\n";
			ofs << "  \"leakage_after\": " << total_leak_after << ",\n";
			ofs << "  \"area_before_um2\": " << total_area_before << ",\n";
			ofs << "  \"area_after_um2\": " << total_area_after << ",\n";
			ofs << "  \"liberty_cells_loaded\": " << lib.size() << ",\n";
			ofs << "  \"pin_equivalent_families\": " << families.size() << "\n";
			ofs << "}\n";
		}
	}
} PhoenixAsicOptPass;

struct PhoenixGuiExportPass : public Pass {
	PhoenixGuiExportPass() : Pass("phoenix_gui_export", "Export GUI-ready synthesis hierarchy, timing cones, and telemetry JSON") {}

	void help() override {
		log("\n");
		log("    phoenix_gui_export -json <file> [-max_cones <K>] [-node <mock55..mock3>]\n");
		log("\n");
		log("Exports a machine-validated phoenix.gui.synth_scene.v1 JSON document containing\n");
		log("module hierarchy, fanout/depth stats, Vt distribution, critical-path cones, and\n");
		log("e-graph / map-cache / LR-sizer telemetry for a future GUI frontend.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string json_out;
		std::string node = "mock28";
		int max_cones = 16;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-json" && argidx + 1 < args.size()) {
				json_out = args[++argidx];
			} else if (args[argidx] == "-max_cones" && argidx + 1 < args.size()) {
				max_cones = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-node" && argidx + 1 < args.size()) {
				node = args[++argidx];
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);
		if (json_out.empty())
			log_cmd_error("Missing required -json <file>!\n");

		auto summaries = refresh_design_analysis(design, 4, false);
		auto &mon = get_or_install_monitor(design);
		auto &tel = get_telemetry(design);

		dict<std::string, uint64_t> vt_hist;
		for (auto *m : design->modules()) {
			if (m->get_blackbox_attribute()) continue;
			for (auto *c : m->cells()) {
				std::string ct = c->type.str();
				if (!ct.empty() && ct[0] == '\\') ct = ct.substr(1);
				vt_hist[detect_vt_class("", ct)]++;
			}
		}

		// Export lightweight cone graph nodes & edges from top/largest module
		RTLIL::Module *top = design->top_module();
		if (!top) {
			for (auto *m : design->modules()) {
				if (!m->get_blackbox_attribute()) {
					if (!top || m->cells_.size() > top->cells_.size()) top = m;
				}
			}
		}

		std::ofstream ofs(json_out);
		if (!ofs) log_error("Cannot open %s for writing.\n", json_out.c_str());

		ofs << "{\n";
		ofs << "  \"schema\": \"phoenix.gui.synth_scene.v1\",\n";
		ofs << "  \"node\": \"" << json_escape(node) << "\",\n";
		ofs << "  \"yosys_version\": \"" << json_escape(yosys_version_str) << "\",\n";
		ofs << "  \"design_revision\": " << mon.design_revision << ",\n";
		ofs << "  \"telemetry\": {\n";
		ofs << "    \"egraph_nodes_peak\": " << tel.egraph_nodes_peak << ",\n";
		ofs << "    \"egraph_classes_peak\": " << tel.egraph_classes_peak << ",\n";
		ofs << "    \"egraph_rewrites\": " << tel.egraph_rewrites_applied << ",\n";
		ofs << "    \"egraph_cost_before\": " << tel.egraph_cost_before << ",\n";
		ofs << "    \"egraph_cost_after\": " << tel.egraph_cost_after << ",\n";
		ofs << "    \"map_cache_hits\": " << tel.map_cache_hits << ",\n";
		ofs << "    \"map_cache_misses\": " << tel.map_cache_misses << ",\n";
		ofs << "    \"map_cache_cold_ms\": " << tel.map_cache_cold_ms << ",\n";
		ofs << "    \"map_cache_hit_ms\": " << tel.map_cache_hit_ms << ",\n";
		ofs << "    \"lr_iters\": " << tel.lr_iters_run << ",\n";
		ofs << "    \"lr_cells_swapped\": " << tel.lr_cells_swapped << ",\n";
		ofs << "    \"lr_wns_before_ps\": " << tel.lr_wns_before_ps << ",\n";
		ofs << "    \"lr_wns_after_ps\": " << tel.lr_wns_after_ps << ",\n";
		ofs << "    \"lr_leakage_before\": " << tel.lr_leakage_before << ",\n";
		ofs << "    \"lr_leakage_after\": " << tel.lr_leakage_after << ",\n";
		ofs << "    \"etm_temp_c\": " << tel.etm_temp_c << ",\n";
		ofs << "    \"etm_cte_stress_mpa\": " << tel.etm_cte_stress_mpa << ",\n";
		ofs << "    \"etm_delay_derate\": " << tel.etm_delay_derate << "\n";
		ofs << "  },\n";

		ofs << "  \"vt_histogram\": {";
		bool first_vt = true;
		for (const auto &kv : vt_hist) {
			if (!first_vt) ofs << ", ";
			first_vt = false;
			ofs << "\"" << json_escape(kv.first) << "\": " << kv.second;
		}
		ofs << "},\n";

		ofs << "  \"modules\": [\n";
		for (size_t i = 0; i < summaries.size(); ++i) {
			const auto &s = summaries[i];
			ofs << "    {\"name\": \"" << json_escape(design->twines().str(s.name))
			    << "\", \"cells\": " << s.num_cells
			    << ", \"ffs\": " << s.num_ffs
			    << ", \"wires\": " << s.num_wires
			    << ", \"max_cone_depth\": " << s.max_cone_depth
			    << ", \"max_fanout\": " << s.max_fanout
			    << ", \"sha256\": \"" << s.sha256_digest << "\"}"
			    << (i + 1 < summaries.size() ? "," : "") << "\n";
		}
		ofs << "  ],\n";

		// Build synthetic node/edge sample for critical-cone viewport (capped at max_cones * 6 nodes)
		ofs << "  \"cone_graph\": {\n";
		if (top) {
			dict<std::string, LibCellInfo> empty_lib;
			std::vector<TimingNode> nodes;
			std::vector<int> topo;
			build_timing_graph(top, empty_lib, nodes, topo);
			double base_fo4 = parse_node_base_fo4_ps(node);
			StaResult st = run_static_timing(nodes, topo, empty_lib, std::max(base_fo4 * 6.0, 200.0), tel.etm_delay_derate, 0.00035);

			size_t cap = std::min<size_t>(nodes.size(), static_cast<size_t>(max_cones) * 6);
			pool<int> keep;
			for (int ci : st.crit_path) if (keep.size() < cap) keep.insert(ci);
			for (int ci : topo) {
				if (keep.size() >= cap) break;
				keep.insert(ci);
			}
			std::vector<int> klist(keep.begin(), keep.end());
			std::sort(klist.begin(), klist.end());

			ofs << "    \"top_module\": \"" << json_escape(top->name.str()) << "\",\n";
			ofs << "    \"wns_ps\": " << st.wns_ps << ",\n";
			ofs << "    \"nodes\": [\n";
			for (size_t i = 0; i < klist.size(); ++i) {
				const auto &tn = nodes[klist[i]];
				std::string vt = detect_vt_class("", tn.cur_type);
				ofs << "      {\"id\": " << klist[i]
				    << ", \"cell\": \"" << json_escape(tn.cell->name.str())
				    << "\", \"type\": \"" << json_escape(tn.cur_type)
				    << "\", \"vt\": \"" << vt
				    << "\", \"at_ps\": " << tn.at_ps
				    << ", \"rt_ps\": " << tn.rt_ps
				    << ", \"slack_ps\": " << tn.slack_ps
				    << ", \"fanout\": " << tn.fanout.size()
				    << ", \"is_seq\": " << (tn.is_seq ? "true" : "false") << "}"
				    << (i + 1 < klist.size() ? "," : "") << "\n";
			}
			ofs << "    ],\n    \"edges\": [\n";
			bool first_e = true;
			for (int u : klist) {
				for (int v : nodes[u].fanout) {
					if (!keep.count(v)) continue;
					if (!first_e) ofs << ",\n";
					first_e = false;
					ofs << "      {\"src\": " << u << ", \"dst\": " << v << "}";
				}
			}
			ofs << "\n    ]\n";
		} else {
			ofs << "    \"top_module\": \"\", \"wns_ps\": 0.0, \"nodes\": [], \"edges\": []\n";
		}
		ofs << "  }\n}\n";
		log("phoenix_gui_export: wrote %s\n", json_out.c_str());
	}
} PhoenixGuiExportPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
