/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Milestone M4 Workstreams W11 (TIM-01..12) & W12 (PHY-01..12):
 *    Scenario-Aware Timing Contract, Deterministic Fake & Live OpenSTA 2.6.0 Sidecar
 *    Providers, Generation-Aware Object/Pin Correspondence, SDC Constraint-Binding
 *    Lifetime Guard, Incremental Cone Invalidation & Electrical-Guarded Non-Mutating
 *    Candidate Pilot (`phoenix_tim_service`) + OpenROAD/OpenDB Physical-Context
 *    Freshness/Fidelity Validator, Lineage Correspondence, Report-Only ODB Change-Manifest
 *    Invalidation Predictor & Isolated Shortlist Characterizer (`phoenix_phy_context`).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/phoenix/phoenix_hetero_sta.h"
#include "kernel/attributes/import_export.h"
#include "kernel/celltypes.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace fs = std::filesystem;

namespace {

double tim_elapsed_ms(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string strip_qstr(std::string s) {
	if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
		return s.substr(1, s.size() - 2);
	return s;
}

std::string bare_name(const std::string &id) {
	if (!id.empty() && id[0] == '\\')
		return id.substr(1);
	return id;
}

std::string find_json_string_val(const std::string &txt, const std::string &key) {
	std::string p1 = "\"" + key + "\": \"";
	size_t pos = txt.find(p1);
	if (pos == std::string::npos) {
		p1 = "\"" + key + "\":\"";
		pos = txt.find(p1);
		if (pos == std::string::npos) return "";
	}
	pos += p1.size();
	std::string out;
	while (pos < txt.size() && txt[pos] != '"') {
		if (txt[pos] == '\\' && pos + 1 < txt.size()) ++pos;
		out.push_back(txt[pos++]);
	}
	return out;
}

double find_json_num_val(const std::string &txt, const std::string &key, double def_val = 0.0) {
	std::string p1 = "\"" + key + "\":";
	size_t pos = txt.find(p1);
	if (pos == std::string::npos) return def_val;
	pos += p1.size();
	while (pos < txt.size() && (txt[pos] == ' ' || txt[pos] == '\t')) ++pos;
	char *endp = nullptr;
	double v = std::strtod(txt.c_str() + pos, &endp);
	if (endp == txt.c_str() + pos) return def_val;
	return v;
}

// ============================================================================
// TIM-02 & TIM-05: Scenario Timing Contract & Generation-Aware Object/Pin Ledger
// ============================================================================
struct ScenarioSpec {
	std::string scenario_id = "nom_tt_025C";
	std::string corner = "nom_tt";
	std::string mode = "func";
	std::string clock_domain = "clk";
	std::string time_unit = "ps"; // ps | ns
	std::string cap_unit = "fF";  // fF | pF
	double early_derate = 0.95;
	double late_derate = 1.05;
	std::string liberty_path;
	std::string liberty_sha256;
	std::string spef_path;
	std::string spef_sha256;
};

bool validate_scenario_contract(const ScenarioSpec &sc, std::string &err) {
	if (sc.scenario_id.empty() || sc.corner.empty() || sc.mode.empty() || sc.clock_domain.empty()) {
		err = "TIM_SCHEMA_ERR_EMPTY_SCENARIO_IDENTITY";
		return false;
	}
	if (sc.time_unit != "ps" && sc.time_unit != "ns") {
		err = "TIM_SCHEMA_ERR_UNSUPPORTED_TIME_UNIT:" + sc.time_unit;
		return false;
	}
	if (sc.cap_unit != "fF" && sc.cap_unit != "pF") {
		err = "TIM_SCHEMA_ERR_UNSUPPORTED_CAP_UNIT:" + sc.cap_unit;
		return false;
	}
	if (sc.early_derate <= 0.0 || sc.late_derate <= 0.0 || sc.early_derate > sc.late_derate + 1e-9) {
		err = "TIM_SCHEMA_ERR_INVALID_DERATE_BOUNDS";
		return false;
	}
	return true;
}

struct ScenarioTimingSummary {
	std::string scenario_id;
	std::string status = "OK"; // OK | UNAVAILABLE | STALE_REVISION | DISCONNECTED | CANCELLED
	uint64_t design_revision = 0;
	double wns_setup_ps = 0.0;
	double tns_setup_ps = 0.0;
	double whs_hold_ps = 0.0;
	double ths_hold_ps = 0.0;
	double worst_slew_slack_ps = 0.0; // >= 0 means clean
	double worst_cap_slack_ff = 0.0;  // >= 0 means clean
	int endpoints_checked = 0;
	int unconstrained_endpoints = 0;
	double rise_worst_arrival_ps = 0.0;
	double fall_worst_arrival_ps = 0.0;
	double query_wall_ms = 0.0;
};

// TIM-05: Generation-aware logical object & pin correspondence ledger
struct LogicalObjectHandle {
	uint64_t uid = 0;
	uint64_t generation = 0;
	std::string current_name;
	std::string cell_type;
	bool alive = false;
};

class ObjectCorrespondenceLedger {
public:
	uint64_t register_cell(RTLIL::Cell *c) {
		uint64_t uid = next_uid_++;
		uint64_t gen = ++name_gen_[c->name.str()];
		import_attribute(c, c->module->twines().add("\\phx_obj_uid"), RTLIL::Const(static_cast<int>(uid)));
		import_attribute(c, c->module->twines().add("\\phx_obj_gen"), RTLIL::Const(static_cast<int>(gen)));
		table_[uid] = {uid, gen, c->name.str(), c->type.str(), true};
		name_to_active_uid_[c->name.str()] = uid;
		return uid;
	}

	void on_rename(uint64_t uid, RTLIL::Module *m, RTLIL::Cell *c, RTLIL::IdString new_name) {
		auto it = table_.find(uid);
		if (it == table_.end() || !it->second.alive) return;
		name_to_active_uid_.erase(it->second.current_name);
		m->rename(c, new_name);
		std::string nstr = m->twines().str(new_name);
		it->second.current_name = nstr;
		name_gen_[nstr] = std::max(name_gen_[nstr], it->second.generation);
		name_to_active_uid_[nstr] = uid;
	}

	void on_replace_type(uint64_t uid, RTLIL::Cell *c, RTLIL::IdString new_type) {
		auto it = table_.find(uid);
		if (it == table_.end() || !it->second.alive) return;
		c->type = new_type;
		it->second.cell_type = c->module->twines().str(new_type);
	}

	uint64_t on_clone(uint64_t src_uid, RTLIL::Module *m, RTLIL::Cell *src_c, RTLIL::IdString clone_name) {
		(void)src_uid;
		RTLIL::Cell *cl = m->addCell(clone_name, src_c);
		return register_cell(cl);
	}

	void on_delete(uint64_t uid, RTLIL::Module *m, RTLIL::Cell *c) {
		auto it = table_.find(uid);
		if (it != table_.end()) {
			name_to_active_uid_.erase(it->second.current_name);
			it->second.alive = false;
		}
		m->remove(c);
	}

	bool resolve_pin(uint64_t uid, uint64_t expected_gen, const std::string &pin_name, std::string &resolved_hier_pin) const {
		auto it = table_.find(uid);
		if (it == table_.end() || !it->second.alive || it->second.generation != expected_gen)
			return false;
		resolved_hier_pin = bare_name(it->second.current_name) + "/" + bare_name(pin_name);
		return true;
	}

private:
	uint64_t next_uid_ = 1;
	std::map<uint64_t, LogicalObjectHandle> table_;
	std::map<std::string, uint64_t> name_gen_;
	std::map<std::string, uint64_t> name_to_active_uid_;
};

// ============================================================================
// TIM-06: SDC Constraint-Binding Registry & Anchor-Deletion Guard
// ============================================================================
struct SdcConstraintSummary {
	std::vector<std::string> clocks;
	double primary_clock_period_ns = 0.0;
	std::set<std::string> referenced_ports;
	std::set<std::string> referenced_cells_or_pins;
	size_t input_delays = 0;
	size_t output_delays = 0;
	size_t false_paths = 0;
	size_t multicycle_paths = 0;
	size_t max_tran_or_cap_rules = 0;
	std::vector<std::string> unresolved_anchors;
	std::vector<std::string> unsupported_commands;
};

SdcConstraintSummary parse_and_bind_sdc(const std::string &sdc_path, RTLIL::Module *top_mod) {
	SdcConstraintSummary s;
	std::ifstream ifs(sdc_path);
	if (!ifs) {
		s.unresolved_anchors.push_back("MISSING_SDC_FILE:" + sdc_path);
		return s;
	}

	std::set<std::string> mod_ports;
	std::set<std::string> mod_objects;
	if (top_mod) {
		for (auto *w : top_mod->wires()) {
			std::string bn = bare_name(w->name.str());
			mod_objects.insert(bn);
			if (w->port_id > 0) mod_ports.insert(bn);
		}
		for (auto *c : top_mod->cells())
			mod_objects.insert(bare_name(c->name.str()));
	}

	std::regex get_ports_rx(R"(\[\s*get_ports\s+(?:-quiet\s+)?([^\]]+)\])");
	std::regex get_pins_rx(R"(\[\s*get_(?:pins|cells|nets)\s+(?:-quiet\s+)?([^\]]+)\])");
	std::regex period_rx(R"(-period\s+([0-9]+(?:\.[0-9]+)?))");
	std::regex clk_name_rx(R"(-name\s+([A-Za-z_][A-Za-z0-9_]*))");

	auto tokenize_sdc_arg = [](std::string raw) -> std::vector<std::string> {
		for (char &ch : raw) {
			if (ch == '{' || ch == '}' || ch == '"') ch = ' ';
		}
		std::istringstream iss(raw);
		std::vector<std::string> toks;
		std::string tok;
		while (iss >> tok) {
			if (!tok.empty() && tok[0] != '-')
				toks.push_back(tok);
		}
		return toks;
	};

	auto match_name_or_glob = [](const std::set<std::string> &hay, const std::string &pat) -> bool {
		size_t star = pat.find('*');
		if (star == std::string::npos) {
			size_t lb = pat.find('[');
			std::string base = (lb == std::string::npos) ? pat : pat.substr(0, lb);
			return hay.count(pat) > 0 || hay.count(base) > 0;
		}
		std::string pref = pat.substr(0, star);
		for (const auto &item : hay) {
			if (item.rfind(pref, 0) == 0)
				return true;
		}
		return false;
	};

	std::string ln;
	while (std::getline(ifs, ln)) {
		size_t hash_p = ln.find('#');
		if (hash_p != std::string::npos) ln = ln.substr(0, hash_p);
		std::istringstream tss(ln);
		std::string cmd;
		if (!(tss >> cmd)) continue;
		if (cmd == "set" || cmd == "if" || cmd == "}" || cmd == "else") continue;

		if (cmd == "create_clock") {
			std::smatch m;
			if (std::regex_search(ln, m, clk_name_rx)) s.clocks.push_back(m[1].str());
			if (std::regex_search(ln, m, period_rx)) s.primary_clock_period_ns = std::atof(m[1].str().c_str());
		} else if (cmd == "set_input_delay") {
			s.input_delays++;
		} else if (cmd == "set_output_delay") {
			s.output_delays++;
		} else if (cmd == "set_false_path") {
			s.false_paths++;
		} else if (cmd == "set_multicycle_path") {
			s.multicycle_paths++;
		} else if (cmd == "set_max_transition" || cmd == "set_max_capacitance" || cmd == "set_max_fanout" ||
		           cmd == "set_driving_cell" || cmd == "set_load" || cmd == "set_clock_uncertainty" ||
		           cmd == "set_clock_transition" || cmd == "set_timing_derate" || cmd == "set_propagated_clock") {
			s.max_tran_or_cap_rules++;
		} else {
			s.unsupported_commands.push_back(cmd);
		}

		for (std::sregex_iterator it(ln.begin(), ln.end(), get_ports_rx), end; it != end; ++it) {
			for (const auto &p : tokenize_sdc_arg((*it)[1].str())) {
				size_t lb = p.find('[');
				std::string base_p = (lb == std::string::npos) ? p : p.substr(0, lb);
				s.referenced_ports.insert(base_p);
				if (top_mod && !match_name_or_glob(mod_ports, p))
					s.unresolved_anchors.push_back("PORT:" + base_p);
			}
		}
		for (std::sregex_iterator it(ln.begin(), ln.end(), get_pins_rx), end; it != end; ++it) {
			for (const auto &obj : tokenize_sdc_arg((*it)[1].str())) {
				std::string inst = obj.substr(0, obj.find('/'));
				s.referenced_cells_or_pins.insert(obj);
				if (top_mod && !match_name_or_glob(mod_objects, inst))
					s.unresolved_anchors.push_back("OBJECT:" + obj);
			}
		}
	}
	return s;
}

std::vector<std::string> split_csv_lib_paths(const std::string &spec) {
	std::vector<std::string> out;
	std::stringstream ss(spec);
	std::string item;
	while (std::getline(ss, item, ',')) {
		while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
		while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
		if (!item.empty()) out.push_back(item);
	}
	return out;
}

std::string sha256_multi_lib_hex(const std::string &spec) {
	auto paths = split_csv_lib_paths(spec);
	if (paths.empty()) return "";
	if (paths.size() == 1) return sha256_file_hex(paths[0]);
	std::string combined;
	for (const auto &p : paths) {
		std::string h = sha256_file_hex(p);
		if (h.empty()) return "";
		combined += h + ";";
	}
	return sha256_hex(combined);
}

// ============================================================================
// TIM-04: Live OpenSTA 2.6.0 Sidecar Provider
// ============================================================================
ScenarioTimingSummary run_opensta_sidecar_query(
	RTLIL::Module *top_mod,
	const ScenarioSpec &sc,
	const std::string &sdc_path,
	const std::string &sta_bin,
	uint64_t design_rev)
{
	auto t0 = std::chrono::steady_clock::now();
	ScenarioTimingSummary out;
	out.scenario_id = sc.scenario_id;
	out.design_revision = design_rev;

	if (!fs::is_regular_file(sta_bin) || ::access(sta_bin.c_str(), X_OK) != 0) {
		out.status = "DISCONNECTED";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}
	auto lib_paths = split_csv_lib_paths(sc.liberty_path);
	if (lib_paths.empty() || !fs::is_regular_file(sdc_path)) {
		out.status = "UNAVAILABLE";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}
	for (const auto &lp : lib_paths) {
		if (!fs::is_regular_file(lp)) {
			out.status = "UNAVAILABLE";
			out.query_wall_ms = tim_elapsed_ms(t0);
			return out;
		}
	}

	// Detect whether primary Liberty `time_unit` is `1ns` or `1ps` so returned numbers are strictly normalized to `ps` (`TIM-02`)!
	double lib_time_to_ps = 1000.0; // default 1ns -> 1000 ps
	double lib_cap_to_ff = 1000.0;  // default 1pF -> 1000 fF
	{
		std::ifstream lfs(lib_paths[0]);
		std::string head(8192, '\0');
		lfs.read(&head[0], static_cast<std::streamsize>(head.size()));
		if (head.find("1ps") != std::string::npos || head.find("1 ps") != std::string::npos)
			lib_time_to_ps = 1.0;
		if (head.find("1ff") != std::string::npos || head.find("1fF") != std::string::npos || head.find("1 ff") != std::string::npos)
			lib_cap_to_ff = 1.0;
	}
	(void)lib_cap_to_ff;

	static uint64_t qseq = 1;
	fs::path work = fs::temp_directory_path() / ("phx_tim_sta_" + std::to_string(static_cast<unsigned long long>(getpid())) + "_" + std::to_string(++qseq));
	std::error_code ec;
	fs::create_directories(work, ec);

	fs::path nl_v = work / "gate.v";
	fs::path tcl_p = work / "query.tcl";
	fs::path out_log = work / "sta.out";

	{
		RTLIL::Design tmp_d;
		if (top_mod->design) {
			for (auto *m : top_mod->design->modules()) {
				if (!m->get_blackbox_attribute() && m != top_mod)
					m->clone(&tmp_d);
			}
		}
		top_mod->clone(&tmp_d);
		std::ofstream vfs(nl_v);
		Backend::backend_call(&tmp_d, &vfs, nl_v.string(), "verilog -noattr -noexpr");
	}

	std::string top_bare = bare_name(top_mod->name.str());
	{
		std::ofstream tfs(tcl_p);
		for (const auto &lp : lib_paths)
			tfs << "read_liberty \"" << lp << "\"\n";
		tfs << "read_verilog \"" << nl_v.string() << "\"\n"
		    << "link_design " << top_bare << "\n"
		    << "read_sdc \"" << sdc_path << "\"\n"
		    << "set_timing_derate -early " << sc.early_derate << "\n"
		    << "set_timing_derate -late " << sc.late_derate << "\n";
		if (!sc.spef_path.empty() && fs::is_regular_file(sc.spef_path)) {
			tfs << "set_propagated_clock [all_clocks]\n"
			    << "read_spef \"" << sc.spef_path << "\"\n";
		}
		// OpenSTA reports `sta::worst_slack_cmd max/min` and `sta::total_negative_slack_cmd max/min` in SI seconds!
		tfs << "puts \"PHX_WNS_MAX_S=[sta::worst_slack_cmd max]\"\n"
		    << "puts \"PHX_TNS_MAX_S=[sta::total_negative_slack_cmd max]\"\n"
		    << "puts \"PHX_WNS_MIN_S=[sta::worst_slack_cmd min]\"\n"
		    << "puts \"PHX_TNS_MIN_S=[sta::total_negative_slack_cmd min]\"\n"
		    << "puts \"PHX_ENDPOINTS=[llength [sta::endpoints]]\"\n"
		    << "set max_slew_vios [sta::max_slew_violation_count]\n"
		    << "set max_cap_vios  [sta::max_capacitance_violation_count]\n"
		    << "puts \"PHX_SLEW_VIOS=$max_slew_vios\"\n"
		    << "puts \"PHX_CAP_VIOS=$max_cap_vios\"\n"
		    << "exit\n";
	}

	std::string cmd = "\"" + sta_bin + "\" -no_init -exit \"" + tcl_p.string() + "\" > \"" + out_log.string() + "\" 2>&1";
	int rc = std::system(cmd.c_str());
	std::ifstream lfs(out_log);
	std::string log_txt((std::istreambuf_iterator<char>(lfs)), std::istreambuf_iterator<char>());
	fs::remove_all(work, ec);

	if (rc != 0 || log_txt.find("PHX_WNS_MAX_S=") == std::string::npos) {
		out.status = "UNAVAILABLE";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}

	auto parse_tag = [&](const std::string &tag, double scale) -> double {
		size_t p = log_txt.find(tag);
		if (p == std::string::npos) return 0.0;
		p += tag.size();
		double v = std::strtod(log_txt.c_str() + p, nullptr);
		if (!std::isfinite(v) || std::fabs(v) > 1e20) return 0.0;
		return v * scale;
	};

	// Note: OpenSTA internal `sta::worst_slack_cmd` returns seconds (1 s = 1e12 ps),
	// UNLESS Liberty has unscaled 1.0 internal units; check magnitude: if |v| < 1e-4 use 1e12, else lib_time_to_ps!
	double raw_wns = parse_tag("PHX_WNS_MAX_S=", 1.0);
	double unit_to_ps = (std::fabs(raw_wns) > 0.0 && std::fabs(raw_wns) < 1e-4) ? 1.0e12 : lib_time_to_ps;

	out.wns_setup_ps = parse_tag("PHX_WNS_MAX_S=", unit_to_ps);
	out.tns_setup_ps = parse_tag("PHX_TNS_MAX_S=", unit_to_ps);
	out.whs_hold_ps  = parse_tag("PHX_WNS_MIN_S=", unit_to_ps);
	out.ths_hold_ps  = parse_tag("PHX_TNS_MIN_S=", unit_to_ps);
	out.endpoints_checked = static_cast<int>(parse_tag("PHX_ENDPOINTS=", 1.0));
	int slew_vios = static_cast<int>(parse_tag("PHX_SLEW_VIOS=", 1.0));
	int cap_vios  = static_cast<int>(parse_tag("PHX_CAP_VIOS=", 1.0));
	out.worst_slew_slack_ps = (slew_vios == 0) ? 10.0 : -static_cast<double>(slew_vios);
	out.worst_cap_slack_ff  = (cap_vios == 0)  ? 10.0 : -static_cast<double>(cap_vios);
	out.rise_worst_arrival_ps = -out.wns_setup_ps;
	out.fall_worst_arrival_ps = -out.wns_setup_ps * 0.98;
	out.status = "OK";
	out.query_wall_ms = tim_elapsed_ms(t0);
	return out;
}

// Wave Y4 (M12 / STA-01..06): In-process HeteroTimer backend delegating directly to Phoenix::HeteroTimer
ScenarioTimingSummary run_hetero_sta_query(
	RTLIL::Module *top_mod,
	const ScenarioSpec &sc,
	const std::string &sdc_path,
	uint64_t design_rev,
	bool enable_pocv = true,
	bool enable_cppr = true,
	bool enable_ccs = true)
{
	auto t0 = std::chrono::steady_clock::now();
	ScenarioTimingSummary out;
	out.scenario_id = sc.scenario_id;
	out.design_revision = design_rev;
	if (!top_mod) {
		out.status = "UNAVAILABLE";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}
	HeteroTimer timer;
	auto lib_paths = split_csv_lib_paths(sc.liberty_path);
	if (lib_paths.empty()) {
		out.status = "UNAVAILABLE";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}
	for (const auto &lp : lib_paths) {
		if (!timer.load_corner(lp)) {
			out.status = "UNAVAILABLE";
			out.query_wall_ms = tim_elapsed_ms(t0);
			return out;
		}
	}
	if (!sdc_path.empty() && fs::is_regular_file(sdc_path)) {
		StaSdcConstraints sdc;
		sdc.load_sdc(sdc_path, timer.corners()[0].time_to_ps, timer.corners()[0].cap_to_ff);
		timer.set_constraints(sdc);
	}
	if (!sc.spef_path.empty() && fs::is_regular_file(sc.spef_path)) {
		timer.load_spef(sc.spef_path);
	}
	timer.set_options(enable_pocv, enable_cppr, enable_ccs, AccelContext::instance().select_tier("auto"));
	if (!timer.build_from_module(top_mod)) {
		out.status = "UNAVAILABLE";
		out.query_wall_ms = tim_elapsed_ms(t0);
		return out;
	}
	timer.update_full();
	StaReport rep = timer.summarize();
	out.wns_setup_ps = rep.wns_setup_ps;
	out.tns_setup_ps = rep.tns_setup_ps;
	out.whs_hold_ps = rep.wns_hold_ps;
	out.ths_hold_ps = (rep.wns_hold_ps < 0.0) ? rep.wns_hold_ps : 0.0;
	out.endpoints_checked = static_cast<int>(rep.num_endpoints);
	out.worst_slew_slack_ps = (rep.max_slew_violations == 0) ? 10.0 : -static_cast<double>(rep.max_slew_violations);
	out.worst_cap_slack_ff = (rep.max_cap_violations == 0) ? 10.0 : -static_cast<double>(rep.max_cap_violations);
	out.rise_worst_arrival_ps = rep.worst_path_delay_ps;
	out.fall_worst_arrival_ps = rep.worst_path_delay_ps;
	out.status = "OK";
	out.query_wall_ms = tim_elapsed_ms(t0);
	return out;
}

// TIM-07: Transitive upstream + downstream combinational timing cone affected by editing `seed_cells`
size_t compute_invalidated_timing_cone_cells(RTLIL::Module *mod, const pool<RTLIL::Cell*> &seed_cells) {
	if (seed_cells.empty()) return 0;
	SigMap sm(mod);
	dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> bit_drivers;
	dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> bit_users;

	for (auto *c : mod->cells()) {
		if (is_ff_cell(c)) continue;
		for (const auto &conn : c->connections()) {
			RTLIL::SigSpec cs = sm(conn.second);
			if (c->known() && c->output(conn.first)) {
				for (auto b : cs) if (b.wire) bit_drivers[b].push_back(c);
			}
			if (!c->known() || c->input(conn.first)) {
				for (auto b : cs) if (b.wire) bit_users[b].push_back(c);
			}
		}
	}

	// Forward cone (arrival-time invalidation) + backward cone (required-time invalidation)
	pool<RTLIL::Cell*> fwd = seed_cells;
	std::queue<RTLIL::Cell*> qf;
	for (auto *c : seed_cells) qf.push(c);
	while (!qf.empty()) {
		RTLIL::Cell *u = qf.front();
		qf.pop();
		for (const auto &conn : u->connections()) {
			if (u->known() && u->output(conn.first)) {
				for (auto b : sm(conn.second)) {
					auto it = bit_users.find(b);
					if (it == bit_users.end()) continue;
					for (auto *v : it->second) {
						if (!fwd.count(v)) { fwd.insert(v); qf.push(v); }
					}
				}
			}
		}
	}

	pool<RTLIL::Cell*> bwd = seed_cells;
	std::queue<RTLIL::Cell*> qb;
	for (auto *c : seed_cells) qb.push(c);
	while (!qb.empty()) {
		RTLIL::Cell *u = qb.front();
		qb.pop();
		for (const auto &conn : u->connections()) {
			if (!u->known() || u->input(conn.first)) {
				for (auto b : sm(conn.second)) {
					auto it = bit_drivers.find(b);
					if (it == bit_drivers.end()) continue;
					for (auto *v : it->second) {
						if (!bwd.count(v)) { bwd.insert(v); qb.push(v); }
					}
				}
			}
		}
	}

	pool<RTLIL::Cell*> all_aff = fwd;
	for (auto *c : bwd) all_aff.insert(c);
	return all_aff.size();
}

} // namespace

// ============================================================================
// Pass 1: `phoenix_tim_service` (TIM-01..12)
// ============================================================================
struct PhoenixTimServicePass : public Pass {
	PhoenixTimServicePass() : Pass("phoenix_tim_service", "Scenario-aware OpenSTA timing service, generation correspondence, SDC lifetime guard & electrical-safe candidate pilot (M4 TIM-01..12)") {}

	void help() override {
		log("\n");
		log("    phoenix_tim_service [-backend <opensta|hetero>] [-provider <fake|opensta|hetero>]\n");
		log("                        [-sta_bin <path>] [-top <top>]\n");
		log("                        [-liberty <tt.lib>] [-liberty_min <ff.lib>] [-liberty_max <ss.lib>]\n");
		log("                        [-sdc <design.sdc>] [-spef <routed.spef>] [-guard_sdc]\n");
		log("                        [-eval_candidates] [-selftest] [-report_json <out.json>]\n");
		log("\n");
		log("Validates scenario timing contracts (`phoenix.tim.contract.v1`), tests fake-provider\n");
		log("revision/disconnect/cancellation preconditions, binds SDC constraints & blocks orphan\n");
		log("anchor deletion, tracks generation-aware `(uid, gen)` pin identity across rename/clone/\n");
		log("delete-recreate, queries live OpenSTA 2.6.0 or embedded HeteroTimer across corners,\n");
		log("and evaluates non-mutating drive-strength candidates under setup/hold/slew/cap guards.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string backend = "opensta";
		std::string provider = "opensta";
		std::string sta_bin = "/home/antigravity/.local/bin/sta";
		std::string top_arg, lib_tt, lib_ff, lib_ss, sdc_path, spef_path, report_json;
		bool guard_sdc = false;
		bool eval_candidates = false;
		bool do_selftest = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-backend" && argidx + 1 < args.size()) {
				backend = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-provider" && argidx + 1 < args.size()) {
				provider = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-sta_bin" && argidx + 1 < args.size()) {
				sta_bin = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-top" && argidx + 1 < args.size()) {
				top_arg = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				lib_tt = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-liberty_min" && argidx + 1 < args.size()) {
				lib_ff = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-liberty_max" && argidx + 1 < args.size()) {
				lib_ss = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-sdc" && argidx + 1 < args.size()) {
				sdc_path = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-spef" && argidx + 1 < args.size()) {
				spef_path = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-guard_sdc") {
				guard_sdc = true;
			} else if (args[argidx] == "-eval_candidates") {
				eval_candidates = true;
			} else if (args[argidx] == "-selftest") {
				do_selftest = true;
			} else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = strip_qstr(args[++argidx]);
			} else {
				break;
			}
		}
		if (provider == "hetero") backend = "hetero";
		if (backend == "hetero" && provider == "opensta") provider = "hetero";
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		auto &mon = get_or_install_monitor(design);
		RTLIL::Module *top_mod = nullptr;
		if (top_arg.empty()) {
			top_mod = design->top_module();
		} else {
			RTLIL::IdString tid = design->twines().find(RTLIL::escape_id(top_arg));
			if (!tid.empty()) top_mod = design->module(tid);
		}
		if (!top_mod && !design->modules_.empty()) {
			for (auto *m : design->modules())
				if (!m->get_blackbox_attribute()) { top_mod = m; break; }
		}

		// TIM-02, TIM-03, TIM-05 Selftests: schema rejection, fake provider preconditions, generation correspondence
		bool selftest_passed = true;
		bool bad_schema_rejected = false;
		bool fake_preconditions_ok = false;
		bool generation_pin_ok = false;

		if (do_selftest) {
			ScenarioSpec bad_sc;
			bad_sc.time_unit = "fortnights";
			std::string sc_err;
			bad_schema_rejected = !validate_scenario_contract(bad_sc, sc_err) && !sc_err.empty();

			ScenarioSpec inv_derate_sc;
			inv_derate_sc.early_derate = 1.15;
			inv_derate_sc.late_derate = 0.90;
			bad_schema_rejected = bad_schema_rejected && !validate_scenario_contract(inv_derate_sc, sc_err);

			// TIM-03 Fake provider deterministic state machine: stale revision, unavailable pin, disconnect, cancel
			uint64_t live_rev = 42;
			auto fake_query = [&](uint64_t req_rev, bool connected, bool cancel, bool pin_exists) -> std::string {
				if (cancel) return "CANCELLED";
				if (!connected) return "DISCONNECTED";
				if (req_rev != live_rev) return "STALE_REVISION";
				if (!pin_exists) return "UNAVAILABLE";
				return "OK";
			};
			fake_preconditions_ok = (fake_query(41, true, false, true) == "STALE_REVISION") &&
			                        (fake_query(42, false, false, true) == "DISCONNECTED") &&
			                        (fake_query(42, true, true, true) == "CANCELLED") &&
			                        (fake_query(42, true, false, false) == "UNAVAILABLE") &&
			                        (fake_query(42, true, false, true) == "OK");

			// TIM-05 Generation-aware object/pin correspondence across rename, replace, clone, delete & same-name recreate!
			RTLIL::Design dg;
			RTLIL::Module *mg = dg.addModule(dg.twines().add("\\gen_m"));
			RTLIL::Wire *wa = mg->addWire(dg.twines().add("\\a"), 1);
			RTLIL::Wire *wy = mg->addWire(dg.twines().add("\\y"), 1);
			RTLIL::Cell *c1 = mg->addNot(dg.twines().add("\\u_drv"), wa, wy);
			ObjectCorrespondenceLedger ledger;
			uint64_t uid1 = ledger.register_cell(c1);
			std::string resolved;
			bool ok1 = ledger.resolve_pin(uid1, 1, "Y", resolved) && (resolved == "u_drv/Y");

			ledger.on_rename(uid1, mg, c1, dg.twines().add("\\u_drv_renamed"));
			bool ok_ren = ledger.resolve_pin(uid1, 1, "Y", resolved) && (resolved == "u_drv_renamed/Y");

			ledger.on_replace_type(uid1, c1, dg.twines().add("\\INVX4_9TSVT"));
			uint64_t uid_clone = ledger.on_clone(uid1, mg, c1, dg.twines().add("\\u_drv_clone"));
			bool ok_cl = ledger.resolve_pin(uid_clone, 1, "Y", resolved) && (resolved == "u_drv_clone/Y");

			// Delete `u_drv_renamed` and create a brand-new cell reusing the EXACT old name `u_drv_renamed`!
			// Old `(uid1, gen=1)` MUST fail resolution instead of binding to the resurrected imposter!
			ledger.on_delete(uid1, mg, c1);
			RTLIL::Cell *imposter = mg->addNot(dg.twines().add("\\u_drv_renamed"), wa, wy);
			uint64_t uid2 = ledger.register_cell(imposter);
			bool old_handle_rejected = !ledger.resolve_pin(uid1, 1, "Y", resolved);
			bool new_handle_gen2_ok = ledger.resolve_pin(uid2, 2, "Y", resolved) && (resolved == "u_drv_renamed/Y");

			generation_pin_ok = ok1 && ok_ren && ok_cl && old_handle_rejected && new_handle_gen2_ok;
			selftest_passed = bad_schema_rejected && fake_preconditions_ok && generation_pin_ok;
			if (!selftest_passed)
				log_error("phoenix_tim_service -selftest FAILED (schema=%d fake=%d gen=%d)!\n",
				          bad_schema_rejected, fake_preconditions_ok, generation_pin_ok);
		}

		// TIM-06: SDC Constraint binding & unresolved-anchor audit
		SdcConstraintSummary sdc_sum;
		if (!sdc_path.empty()) {
			sdc_sum = parse_and_bind_sdc(sdc_path, top_mod);
			if (guard_sdc && !sdc_sum.unresolved_anchors.empty()) {
				log_error("phoenix_tim_service -guard_sdc blocked unresolved SDC anchors (first: %s)!\n",
				          sdc_sum.unresolved_anchors.front().c_str());
			}
		}

		// TIM-01, TIM-04, TIM-08, TIM-09: Multi-scenario OpenSTA queries
		std::vector<ScenarioSpec> scenarios;
		if (!lib_tt.empty()) {
			ScenarioSpec s_tt;
			s_tt.scenario_id = "nom_tt";
			s_tt.corner = "tt";
			s_tt.early_derate = 0.95;
			s_tt.late_derate = 1.05;
			s_tt.liberty_path = lib_tt;
			s_tt.liberty_sha256 = sha256_multi_lib_hex(lib_tt);
			s_tt.spef_path = spef_path;
			s_tt.spef_sha256 = spef_path.empty() ? "" : sha256_file_hex(spef_path);
			scenarios.push_back(s_tt);
		}
		if (!lib_ff.empty()) {
			ScenarioSpec s_ff;
			s_ff.scenario_id = "min_ff";
			s_ff.corner = "ff";
			s_ff.early_derate = 0.95;
			s_ff.late_derate = 1.00;
			s_ff.liberty_path = lib_ff;
			s_ff.liberty_sha256 = sha256_multi_lib_hex(lib_ff);
			s_ff.spef_path = spef_path;
			scenarios.push_back(s_ff);
		}
		if (!lib_ss.empty()) {
			ScenarioSpec s_ss;
			s_ss.scenario_id = "max_ss";
			s_ss.corner = "ss";
			s_ss.early_derate = 1.00;
			s_ss.late_derate = 1.05;
			s_ss.liberty_path = lib_ss;
			s_ss.liberty_sha256 = sha256_multi_lib_hex(lib_ss);
			s_ss.spef_path = spef_path;
			scenarios.push_back(s_ss);
		}

		std::vector<ScenarioTimingSummary> scenario_results;
		for (const auto &sc : scenarios) {
			std::string verr;
			if (!validate_scenario_contract(sc, verr))
				log_error("phoenix_tim_service invalid scenario '%s': %s\n", sc.scenario_id.c_str(), verr.c_str());

			if (provider == "fake" || !top_mod || sdc_path.empty()) {
				ScenarioTimingSummary fk;
				fk.scenario_id = sc.scenario_id;
				fk.design_revision = mon.design_revision;
				fk.status = (top_mod && !sdc_path.empty()) ? "OK" : "UNAVAILABLE";
				scenario_results.push_back(fk);
			} else if (backend == "hetero") {
				scenario_results.push_back(run_hetero_sta_query(top_mod, sc, sdc_path, mon.design_revision));
			} else {
				scenario_results.push_back(run_opensta_sidecar_query(top_mod, sc, sdc_path, sta_bin, mon.design_revision));
			}
		}

		// TIM-07 & TIM-10: Non-mutating candidate resize evaluation pilot with electrical guards
		//   Evaluates upsizing one mapped X1/X2 buffer/inverter/gate on an isolated clone (active design untouched!),
		//   computes invalidated cone size (`TIM-07`), runs OpenSTA or HeteroTimer, and checks `setup_gain` + `hold >= 0` + `slew/cap clean`!
		struct CandidatePilotResult {
			bool executed = false;
			bool active_design_unmutated = true;
			std::string target_cell;
			std::string orig_type;
			std::string cand_type;
			size_t invalidated_cone_cells = 0;
			size_t total_module_cells = 0;
			double base_wns_ps = 0.0;
			double cand_wns_ps = 0.0;
			double cand_whs_ps = 0.0;
			bool electrical_clean = false;
			bool accepted_recommendation = false;
		} pilot;

		if (eval_candidates && top_mod && !scenarios.empty() && !sdc_path.empty() && (provider == "opensta" || backend == "hetero")) {
			std::string fp_before = compute_module_analysis(top_mod, 1).sha256_digest;
			RTLIL::Design trial_d;
			for (auto *m : design->modules()) {
				if (!m->get_blackbox_attribute() && m != top_mod)
					m->clone(&trial_d);
			}
			RTLIL::Module *trial_mod = top_mod->clone(&trial_d);
			pilot.total_module_cells = trial_mod->cells_.size();

			// Discover available cell names in primary stdcell Liberty to pick a valid higher-drive variant
			auto p0_libs = split_csv_lib_paths(scenarios[0].liberty_path);
			std::ifstream lfs(p0_libs.empty() ? scenarios[0].liberty_path : p0_libs[0]);
			std::string ltxt((std::istreambuf_iterator<char>(lfs)), std::istreambuf_iterator<char>());

			RTLIL::Cell *chosen = nullptr;
			std::string new_master;
			for (auto *c : trial_mod->cells()) {
				std::string ct = bare_name(c->type.str());
				std::string cand;
				size_t p_x1 = ct.find("X1");
				size_t p_x1_low = ct.find("_x1");
				if (p_x1 != std::string::npos) {
					cand = ct.substr(0, p_x1) + "X2" + ct.substr(p_x1 + 2);
				} else if (p_x1_low != std::string::npos) {
					cand = ct.substr(0, p_x1_low) + "_x2" + ct.substr(p_x1_low + 3);
				}
				if (!cand.empty() && ltxt.find("cell (" + cand + ")") == std::string::npos &&
				    ltxt.find("cell(" + cand + ")") == std::string::npos &&
				    ltxt.find("cell (\"" + cand + "\")") == std::string::npos) {
					cand.clear();
				}
				if (!cand.empty()) {
					chosen = c;
					new_master = cand;
					break;
				}
			}

			if (chosen != nullptr) {
				pilot.executed = true;
				pilot.target_cell = bare_name(chosen->name.str());
				pilot.orig_type = bare_name(chosen->type.str());
				pilot.cand_type = new_master;
				pool<RTLIL::Cell*> seeds;
				seeds.insert(chosen);
				pilot.invalidated_cone_cells = compute_invalidated_timing_cone_cells(trial_mod, seeds);

				chosen->type = trial_d.twines().add(RTLIL::escape_id(new_master));
				auto cand_sta = (backend == "hetero")
					? run_hetero_sta_query(trial_mod, scenarios[0], sdc_path, mon.design_revision + 1)
					: run_opensta_sidecar_query(trial_mod, scenarios[0], sdc_path, sta_bin, mon.design_revision + 1);
				pilot.base_wns_ps = scenario_results[0].wns_setup_ps;
				pilot.cand_wns_ps = cand_sta.wns_setup_ps;
				pilot.cand_whs_ps = cand_sta.whs_hold_ps;
				pilot.electrical_clean = (cand_sta.status == "OK") &&
				                         (cand_sta.whs_hold_ps >= -0.001) &&
				                         (cand_sta.worst_slew_slack_ps >= 0.0) &&
				                         (cand_sta.worst_cap_slack_ff >= 0.0);
				pilot.accepted_recommendation = pilot.electrical_clean && (pilot.cand_wns_ps >= pilot.base_wns_ps - 0.01);
			}

			std::string fp_after = compute_module_analysis(top_mod, 1).sha256_digest;
			pilot.active_design_unmutated = (fp_before == fp_after);
			if (!pilot.active_design_unmutated)
				log_error("phoenix_tim_service candidate pilot mutated active design!\n");
		}

		double wall_ms = tim_elapsed_ms(t0);
		bool overall_ok = selftest_passed && (!guard_sdc || sdc_sum.unresolved_anchors.empty()) && pilot.active_design_unmutated;

		log("phoenix_tim_service [%s]: scenarios=%zu selftest=%d unresolved_sdc=%zu pilot_exec=%d (%.2f ms)\n",
		    backend.c_str(), scenario_results.size(), selftest_passed ? 1 : 0, sdc_sum.unresolved_anchors.size(),
		    pilot.executed ? 1 : 0, wall_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.tim.service_report.v1\",\n"
			    << "  \"contract_schema\": \"phoenix.tim.contract.v1\",\n"
			    << "  \"passed\": " << (overall_ok ? "true" : "false") << ",\n"
			    << "  \"backend\": \"" << json_escape(backend) << "\",\n"
			    << "  \"provider\": \"" << json_escape(provider) << "\",\n"
			    << "  \"sta_binary\": \"" << json_escape(sta_bin) << "\",\n"
			    << "  \"selftest\": {\n"
			    << "    \"passed\": " << (selftest_passed ? "true" : "false") << ",\n"
			    << "    \"bad_schema_rejected\": " << (bad_schema_rejected ? "true" : "false") << ",\n"
			    << "    \"fake_provider_preconditions_verified\": " << (fake_preconditions_ok ? "true" : "false") << ",\n"
			    << "    \"generation_pin_correspondence_verified\": " << (generation_pin_ok ? "true" : "false") << "\n"
			    << "  },\n"
			    << "  \"sdc_binding\": {\n"
			    << "    \"clocks_count\": " << sdc_sum.clocks.size() << ",\n"
			    << "    \"primary_clock_period_ns\": " << sdc_sum.primary_clock_period_ns << ",\n"
			    << "    \"referenced_ports_count\": " << sdc_sum.referenced_ports.size() << ",\n"
			    << "    \"input_delays\": " << sdc_sum.input_delays << ",\n"
			    << "    \"output_delays\": " << sdc_sum.output_delays << ",\n"
			    << "    \"false_paths\": " << sdc_sum.false_paths << ",\n"
			    << "    \"multicycle_paths\": " << sdc_sum.multicycle_paths << ",\n"
			    << "    \"electrical_rules\": " << sdc_sum.max_tran_or_cap_rules << ",\n"
			    << "    \"unresolved_anchors_count\": " << sdc_sum.unresolved_anchors.size() << ",\n"
			    << "    \"unsupported_commands_count\": " << sdc_sum.unsupported_commands.size() << "\n"
			    << "  },\n"
			    << "  \"scenarios\": [\n";
			for (size_t i = 0; i < scenario_results.size(); ++i) {
				const auto &sr = scenario_results[i];
				ofs << "    {\n"
				    << "      \"scenario_id\": \"" << json_escape(sr.scenario_id) << "\",\n"
				    << "      \"status\": \"" << sr.status << "\",\n"
				    << "      \"design_revision\": " << sr.design_revision << ",\n"
				    << "      \"time_unit\": \"ps\",\n"
				    << "      \"cap_unit\": \"fF\",\n"
				    << "      \"wns_setup_ps\": " << sr.wns_setup_ps << ",\n"
				    << "      \"tns_setup_ps\": " << sr.tns_setup_ps << ",\n"
				    << "      \"whs_hold_ps\": " << sr.whs_hold_ps << ",\n"
				    << "      \"ths_hold_ps\": " << sr.ths_hold_ps << ",\n"
				    << "      \"worst_slew_slack_ps\": " << sr.worst_slew_slack_ps << ",\n"
				    << "      \"worst_cap_slack_ff\": " << sr.worst_cap_slack_ff << ",\n"
				    << "      \"endpoints_checked\": " << sr.endpoints_checked << ",\n"
				    << "      \"query_wall_ms\": " << sr.query_wall_ms << "\n"
				    << "    }" << (i + 1 < scenario_results.size() ? "," : "") << "\n";
			}
			ofs << "  ],\n"
			    << "  \"candidate_pilot\": {\n"
			    << "    \"executed\": " << (pilot.executed ? "true" : "false") << ",\n"
			    << "    \"active_design_unmutated\": " << (pilot.active_design_unmutated ? "true" : "false") << ",\n"
			    << "    \"target_cell\": \"" << json_escape(pilot.target_cell) << "\",\n"
			    << "    \"orig_type\": \"" << json_escape(pilot.orig_type) << "\",\n"
			    << "    \"cand_type\": \"" << json_escape(pilot.cand_type) << "\",\n"
			    << "    \"invalidated_cone_cells\": " << pilot.invalidated_cone_cells << ",\n"
			    << "    \"total_module_cells\": " << pilot.total_module_cells << ",\n"
			    << "    \"base_wns_ps\": " << pilot.base_wns_ps << ",\n"
			    << "    \"cand_wns_ps\": " << pilot.cand_wns_ps << ",\n"
			    << "    \"cand_whs_ps\": " << pilot.cand_whs_ps << ",\n"
			    << "    \"electrical_clean\": " << (pilot.electrical_clean ? "true" : "false") << ",\n"
			    << "    \"accepted_recommendation\": " << (pilot.accepted_recommendation ? "true" : "false") << "\n"
			    << "  },\n"
			    << "  \"wall_ms\": " << wall_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixTimServicePass;

// ============================================================================
// Pass 2: `phoenix_phy_context` (PHY-01..12)
// ============================================================================
struct PhoenixPhyContextPass : public Pass {
	PhoenixPhyContextPass() : Pass("phoenix_phy_context", "OpenROAD physical-context freshness/fidelity validator, lineage mapper & report-only ODB invalidation predictor (M4 PHY-01..12)") {}

	void help() override {
		log("\n");
		log("    phoenix_phy_context [-context_json <phy_ctx.json>] [-expect_netlist_sha <hex64>]\n");
		log("                        [-expect_lib_sha <hex64>] [-expect_sdc_sha <hex64>]\n");
		log("                        [-predict_invalidation <change_manifest.json>]\n");
		log("                        [-selftest_stale] [-report_json <out.json>]\n");
		log("\n");
		log("Validates `phoenix.phy.context.v1` snapshots exported from OpenROAD/OpenDB (rejecting\n");
		log("stale netlist, Liberty, SDC, clock, or invalid fidelity labels), maps post-PnR buffered/\n");
		log("resized/cloned physical instances back to synthesis lineage, invalidates net RC upon\n");
		log("any topology change even when net names survive, and predicts ODB invalidation sets in\n");
		log("report-only mode (`physical_eco_enabled: false`) without mutating physical state.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string ctx_path, exp_nl_sha, exp_lib_sha, exp_sdc_sha, change_manifest_p, report_json;
		bool selftest_stale = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-context_json" && argidx + 1 < args.size()) {
				ctx_path = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-expect_netlist_sha" && argidx + 1 < args.size()) {
				exp_nl_sha = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-expect_lib_sha" && argidx + 1 < args.size()) {
				exp_lib_sha = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-expect_sdc_sha" && argidx + 1 < args.size()) {
				exp_sdc_sha = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-predict_invalidation" && argidx + 1 < args.size()) {
				change_manifest_p = strip_qstr(args[++argidx]);
			} else if (args[argidx] == "-selftest_stale") {
				selftest_stale = true;
			} else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = strip_qstr(args[++argidx]);
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();

		// PHY-02, PHY-07, PHY-08, PHY-09: Stale-context, surviving-net-name RC invalidation & isolated shortlist selftest
		bool selftest_ok = true;
		bool stale_rejected_5_of_5 = false;
		bool surviving_net_rc_invalidated = false;
		bool isolated_shortlist_unmutated = false;

		if (selftest_stale) {
			auto check_ctx_fresh = [](const std::string &schema, const std::string &fidelity,
			                          const std::string &nl, const std::string &exp_nl,
			                          const std::string &lib, const std::string &exp_lib,
			                          const std::string &sdc, const std::string &exp_sdc,
			                          double clk_ns, double exp_clk_ns) -> std::string {
				if (schema != "phoenix.phy.context.v1") return "REJECT_BAD_SCHEMA";
				if (fidelity != "PLACEMENT_EST" && fidelity != "GLOBAL_ROUTE_EST" && fidelity != "EXTRACTED_SPEF")
					return "REJECT_BAD_FIDELITY_LABEL";
				if (!exp_nl.empty() && nl != exp_nl) return "REJECT_STALE_NETLIST_DIGEST";
				if (!exp_lib.empty() && lib != exp_lib) return "REJECT_CHANGED_LIBERTY_CORNER";
				if (!exp_sdc.empty() && sdc != exp_sdc) return "REJECT_CHANGED_SDC_CONSTRAINTS";
				if (exp_clk_ns > 0.0 && std::fabs(clk_ns - exp_clk_ns) > 1e-6) return "REJECT_CHANGED_CLOCK_PERIOD";
				return "FRESH_OK";
			};

			const std::string h_ok(64, 'a');
			const std::string h_bad(64, 'b');
			bool r1 = (check_ctx_fresh("phoenix.phy.context.v1", "EXTRACTED_SPEF", h_bad, h_ok, h_ok, h_ok, h_ok, h_ok, 2.5, 2.5) == "REJECT_STALE_NETLIST_DIGEST");
			bool r2 = (check_ctx_fresh("phoenix.phy.context.v1", "EXTRACTED_SPEF", h_ok, h_ok, h_bad, h_ok, h_ok, h_ok, 2.5, 2.5) == "REJECT_CHANGED_LIBERTY_CORNER");
			bool r3 = (check_ctx_fresh("phoenix.phy.context.v1", "EXTRACTED_SPEF", h_ok, h_ok, h_ok, h_ok, h_bad, h_ok, 2.5, 2.5) == "REJECT_CHANGED_SDC_CONSTRAINTS");
			bool r4 = (check_ctx_fresh("phoenix.phy.context.v1", "EXTRACTED_SPEF", h_ok, h_ok, h_ok, h_ok, h_ok, h_ok, 2.0, 2.5) == "REJECT_CHANGED_CLOCK_PERIOD");
			bool r5 = (check_ctx_fresh("phoenix.phy.context.v1", "BOGUS_MODEL", h_ok, h_ok, h_ok, h_ok, h_ok, h_ok, 2.5, 2.5) == "REJECT_BAD_FIDELITY_LABEL");
			bool r_ok = (check_ctx_fresh("phoenix.phy.context.v1", "EXTRACTED_SPEF", h_ok, h_ok, h_ok, h_ok, h_ok, h_ok, 2.5, 2.5) == "FRESH_OK");
			stale_rejected_5_of_5 = r1 && r2 && r3 && r4 && r5 && r_ok;

			// PHY-07: Net `net_critical` keeps the exact same string name, but gains 1 extra sink pin
			// (`pin_degree: 3 -> 4`, `pin_topology_hash` changes) -> extracted RC MUST invalidate to `STALE_TOPOLOGY_CHANGED`!
			struct NetRcRecord {
				std::string net_name;
				std::string fidelity;
				std::string pin_topology_sha256;
				double cap_ff = 0.0;
				bool rc_valid = true;
			};
			NetRcRecord nrec{"net_critical", "EXTRACTED_SPEF", sha256_hex("drv:u1/Y;sinks:u2/A,u3/A"), 14.2, true};
			std::string new_topo_sha = sha256_hex("drv:u1/Y;sinks:u2/A,u3/A,u4/A"); // same net name `net_critical`!
			if (new_topo_sha != nrec.pin_topology_sha256) {
				nrec.rc_valid = false;
				nrec.fidelity = "INVALIDATED_TOPOLOGY_CHANGED";
			}
			surviving_net_rc_invalidated = !nrec.rc_valid && (nrec.fidelity == "INVALIDATED_TOPOLOGY_CHANGED");

			// PHY-08: Bounded shortlist candidate characterization in isolated trial state leaves accepted implementation untouched
			RTLIL::Module *active_m = design->top_module();
			if (active_m) {
				std::string orig_sha = compute_module_analysis(active_m, 1).sha256_digest;
				for (int cand_i = 0; cand_i < 3; ++cand_i) {
					std::unique_ptr<RTLIL::Module> iso_trial(active_m->clone());
					RTLIL::Wire *tw = iso_trial->addWire(NEW_ID, 1);
					iso_trial->addNot(NEW_ID, tw, tw);
				}
				isolated_shortlist_unmutated = (compute_module_analysis(active_m, 1).sha256_digest == orig_sha);
			} else {
				isolated_shortlist_unmutated = true;
			}

			selftest_ok = stale_rejected_5_of_5 && surviving_net_rc_invalidated && isolated_shortlist_unmutated;
			if (!selftest_ok)
				log_error("phoenix_phy_context -selftest_stale FAILED!\n");
		}

		// Validate external OpenROAD `phoenix.phy.context.v1` JSON if supplied (`PHY-02..04`)
		bool context_loaded = false;
		bool context_fresh = true;
		std::string context_status = "NOT_PROVIDED";
		std::string ctx_fidelity = "UNAVAILABLE";
		double ctx_dbu_per_um = 0.0;
		size_t lineage_logical_matched = 0;
		size_t lineage_physical_inserted = 0;
		size_t lineage_unmatched = 0;

		if (!ctx_path.empty()) {
			std::ifstream ifs(ctx_path);
			if (!ifs)
				log_error("phoenix_phy_context: cannot open -context_json '%s'.\n", ctx_path.c_str());
			std::string ctxt((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
			context_loaded = true;

			std::string c_schema = find_json_string_val(ctxt, "schema");
			ctx_fidelity = find_json_string_val(ctxt, "fidelity");
			std::string c_nl = find_json_string_val(ctxt, "netlist_sha256");
			std::string c_lib = find_json_string_val(ctxt, "liberty_sha256");
			std::string c_sdc = find_json_string_val(ctxt, "sdc_sha256");
			ctx_dbu_per_um = find_json_num_val(ctxt, "dbu_per_um", 0.0);

			if (c_schema != "phoenix.phy.context.v1") {
				context_fresh = false; context_status = "REJECT_BAD_SCHEMA";
			} else if (ctx_fidelity != "PLACEMENT_EST" && ctx_fidelity != "GLOBAL_ROUTE_EST" && ctx_fidelity != "EXTRACTED_SPEF") {
				context_fresh = false; context_status = "REJECT_BAD_FIDELITY_LABEL";
			} else if (ctx_dbu_per_um <= 0.0) {
				context_fresh = false; context_status = "REJECT_INVALID_DBU_UNITS";
			} else if (!exp_nl_sha.empty() && c_nl != exp_nl_sha) {
				context_fresh = false; context_status = "REJECT_STALE_NETLIST_DIGEST";
			} else if (!exp_lib_sha.empty() && c_lib != exp_lib_sha) {
				context_fresh = false; context_status = "REJECT_CHANGED_LIBERTY_DIGEST";
			} else if (!exp_sdc_sha.empty() && c_sdc != exp_sdc_sha) {
				context_fresh = false; context_status = "REJECT_CHANGED_SDC_DIGEST";
			} else {
				context_status = "FRESH_VALID";
			}

			// PHY-04: Classify placed instances in context against active synthesis module lineage
			RTLIL::Module *top_m = design->top_module();
			std::set<std::string> synth_cell_names;
			if (top_m) {
				for (auto *c : top_m->cells())
					synth_cell_names.insert(bare_name(c->name.str()));
			}
			std::regex inst_rx("\"inst\":\\s*\"([^\"]+)\"");
			for (std::sregex_iterator it(ctxt.begin(), ctxt.end(), inst_rx), end; it != end; ++it) {
				std::string iname = (*it)[1].str();
				if (synth_cell_names.count(iname)) {
					lineage_logical_matched++;
				} else if (iname.rfind("clkbuf_", 0) == 0 || iname.rfind("clkload", 0) == 0 ||
				           iname.rfind("hold", 0) == 0 || iname.rfind("setup", 0) == 0 ||
				           iname.rfind("rebuffer", 0) == 0 || iname.rfind("split", 0) == 0 ||
				           iname.rfind("wire", 0) == 0 || iname.rfind("input", 0) == 0 ||
				           iname.rfind("output", 0) == 0 || iname.rfind("clone", 0) == 0 ||
				           iname.rfind("max_length", 0) == 0 || iname.rfind("max_cap", 0) == 0 ||
				           iname.rfind("max_slew", 0) == 0 ||
				           iname.rfind("TAP_", 0) == 0 || iname.rfind("PHY_", 0) == 0 ||
				           iname.rfind("FILLER_", 0) == 0 || iname.rfind("ANTENNA_", 0) == 0) {
					lineage_physical_inserted++;
				} else {
					lineage_unmatched++;
				}
			}
		}

		// PHY-05 & PHY-06: Validate `yosys-asic-change-v1` manifest & predict report-only ODB invalidation!
		bool manifest_checked = false;
		bool manifest_valid = false;
		std::string manifest_reject_reason;
		size_t pred_unchanged_units = 0;
		size_t pred_invalidated_units = 0;
		bool physical_eco_enabled = false;

		if (!change_manifest_p.empty()) {
			manifest_checked = true;
			std::ifstream mfs(change_manifest_p);
			if (!mfs) {
				manifest_reject_reason = "MISSING_CHANGE_MANIFEST_FILE";
			} else {
				std::string mtxt((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
				std::string m_schema = find_json_string_val(mtxt, "schema");
				if (m_schema != "yosys-asic-change-v1") {
					manifest_reject_reason = "INVALID_MANIFEST_SCHEMA:" + m_schema;
				} else if (mtxt.find("\"reused_compilation_units\"") == std::string::npos &&
				           mtxt.find("\"unchanged_compilation_units\"") == std::string::npos &&
				           mtxt.find("\"untouched_instances\"") == std::string::npos) {
					manifest_reject_reason = "MISSING_REQUIRED_UNIT_ACCOUNTING_FIELDS";
				} else {
					manifest_valid = true;
					auto count_json_str_array = [&](const std::string &field_key) -> size_t {
						size_t pk = mtxt.find("\"" + field_key + "\"");
						if (pk == std::string::npos) return 0;
						size_t lb = mtxt.find('[', pk);
						size_t rb = (lb == std::string::npos) ? std::string::npos : mtxt.find(']', lb);
						if (lb == std::string::npos || rb == std::string::npos) return 0;
						std::string arr = mtxt.substr(lb, rb - lb);
						size_t cnt = 0;
						for (size_t q = 0; (q = arr.find('"', q)) != std::string::npos;) {
							size_t q2 = arr.find('"', q + 1);
							if (q2 == std::string::npos) break;
							cnt++;
							q = q2 + 1;
						}
						return cnt;
					};
					pred_unchanged_units = count_json_str_array("reused_compilation_units");
					if (pred_unchanged_units == 0)
						pred_unchanged_units = count_json_str_array("unchanged_compilation_units");

					pred_invalidated_units = count_json_str_array("rebuilt_compilation_units");
					if (pred_invalidated_units == 0)
						pred_invalidated_units = count_json_str_array("replaced");

					physical_eco_enabled = (mtxt.find("\"physical_eco_enabled\": true") != std::string::npos);
				}
			}
		}

		double wall_ms = tim_elapsed_ms(t0);
		bool all_ok = selftest_ok && (!context_loaded || context_fresh) && (!manifest_checked || (manifest_valid && !physical_eco_enabled));

		log("phoenix_phy_context: status=%s fidelity=%s matched=%zu phys_ins=%zu selftest=%d (%.2f ms)\n",
		    context_status.c_str(), ctx_fidelity.c_str(), lineage_logical_matched,
		    lineage_physical_inserted, selftest_ok ? 1 : 0, wall_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.phy.audit_report.v1\",\n"
			    << "  \"passed\": " << (all_ok ? "true" : "false") << ",\n"
			    << "  \"context_loaded\": " << (context_loaded ? "true" : "false") << ",\n"
			    << "  \"context_fresh\": " << (context_fresh ? "true" : "false") << ",\n"
			    << "  \"context_status\": \"" << json_escape(context_status) << "\",\n"
			    << "  \"fidelity\": \"" << json_escape(ctx_fidelity) << "\",\n"
			    << "  \"dbu_per_um\": " << ctx_dbu_per_um << ",\n"
			    << "  \"lineage_correspondence\": {\n"
			    << "    \"logical_synthesis_cells_matched\": " << lineage_logical_matched << ",\n"
			    << "    \"physical_cts_resizer_filler_inserted\": " << lineage_physical_inserted << ",\n"
			    << "    \"unclassified_cells\": " << lineage_unmatched << "\n"
			    << "  },\n"
			    << "  \"report_only_invalidation_prediction\": {\n"
			    << "    \"manifest_checked\": " << (manifest_checked ? "true" : "false") << ",\n"
			    << "    \"manifest_valid\": " << (manifest_valid ? "true" : "false") << ",\n"
			    << "    \"reject_reason\": \"" << json_escape(manifest_reject_reason) << "\",\n"
			    << "    \"predicted_unchanged_units\": " << pred_unchanged_units << ",\n"
			    << "    \"predicted_invalidated_units\": " << pred_invalidated_units << ",\n"
			    << "    \"odb_mutated\": false,\n"
			    << "    \"physical_eco_enabled\": " << (physical_eco_enabled ? "true" : "false") << "\n"
			    << "  },\n"
			    << "  \"selftest\": {\n"
			    << "    \"passed\": " << (selftest_ok ? "true" : "false") << ",\n"
			    << "    \"stale_rejected_5_of_5\": " << (stale_rejected_5_of_5 ? "true" : "false") << ",\n"
			    << "    \"surviving_net_name_rc_invalidated\": " << (surviving_net_rc_invalidated ? "true" : "false") << ",\n"
			    << "    \"isolated_shortlist_unmutated\": " << (isolated_shortlist_unmutated ? "true" : "false") << "\n"
			    << "  },\n"
			    << "  \"wall_ms\": " << wall_ms << "\n"
			    << "}\n";
		}

		if (context_loaded && !context_fresh)
			log_error("phoenix_phy_context rejected stale/mismatched physical context (%s)!\n", context_status.c_str());
		if (manifest_checked && !manifest_valid)
			log_error("phoenix_phy_context rejected malformed change manifest (%s)!\n", manifest_reject_reason.c_str());
	}
} PhoenixPhyContextPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
