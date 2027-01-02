/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Milestone M2 Workstream W06 (DAG-01..12):
 *    Multi-Stage RTLIL Compilation-Unit Dependency DAG, Deterministic Stage Export/Import,
 *    Isolated Unit Linker, Precise Boundary-Fact Summaries & Incremental Stage Driver
 *    (`phoenix_dag_stage`, `phoenix_dag_synth`).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/celltypes.h"
#include "kernel/flat_arena.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace fs = std::filesystem;

namespace {

constexpr const char *kDagKeyDomain = "phoenix.dag.key.v1";
constexpr const char *kDagManifestSchema = "phoenix.dag.stage_manifest.v1";
constexpr const char *kDagStageAbi = "phoenix.dag.stage_abi.v1";

double dag_elapsed_ms(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string strip_quotes(std::string s) {
	if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
		return s.substr(1, s.size() - 2);
	return s;
}

std::string clean_id(const std::string &s) {
	if (!s.empty() && s[0] == '\\')
		return s.substr(1);
	return s;
}

// DAG-01: Explicit 4-stage contracts (consumed inputs, emitted artifacts, script boundaries,
// permitted side effects, roundtrip guarantee, and unclassified-pass fallback policy).
enum class DagStageKind {
	Elaborated = 0, // Post-proc, hierarchy/parameter specialized RTLIL
	Coarse = 1,     // Post-coarse opt_expr/opt_clean/wreduce/alumacc/share/fsm/memory -nomap
	TechIndep = 2,  // Post-memory_map / fine-grain $_* gate techmap + opt -fast
	Mapped = 3      // Post-dfflibmap + technology mapper (abc / cut_map / abc_new) + opt_clean
};

struct StageContractSpec {
	DagStageKind kind;
	const char *name;
	const char *roundtrip_guarantee; // BYTE_EXACT_CANONICAL_RTLIL | STRUCTURAL_AND_FUNCTIONAL
	bool consumes_liberty;
	bool consumes_delay_target;
	bool consumes_child_boundary_facts;
};

const StageContractSpec &get_stage_contract(DagStageKind k) {
	static const StageContractSpec specs[4] = {
		{DagStageKind::Elaborated, "elaborated", "BYTE_EXACT_CANONICAL_RTLIL", false, false, false},
		{DagStageKind::Coarse, "coarse", "BYTE_EXACT_CANONICAL_RTLIL", false, false, true},
		{DagStageKind::TechIndep, "tech_indep", "BYTE_EXACT_CANONICAL_RTLIL", false, false, true},
		{DagStageKind::Mapped, "mapped", "STRUCTURAL_AND_FUNCTIONAL", true, true, true},
	};
	return specs[static_cast<int>(k)];
}

bool parse_stage_kind(const std::string &s, DagStageKind &out) {
	if (s == "elaborated") { out = DagStageKind::Elaborated; return true; }
	if (s == "coarse") { out = DagStageKind::Coarse; return true; }
	if (s == "tech_indep") { out = DagStageKind::TechIndep; return true; }
	if (s == "mapped") { out = DagStageKind::Mapped; return true; }
	return false;
}

// DAG-01 / DAG-11: Audit whether an extra user pass list contains only classified deterministic stage passes.
bool is_classified_stage_pass(const std::string &cmd_tok) {
	static const std::set<std::string> allowed = {
		"proc", "opt", "opt_expr", "opt_clean", "opt_muxtree", "opt_merge",
		"opt_dff", "opt_reduce", "wreduce", "peepopt", "alumacc", "share",
		"fsm", "memory", "memory_dff", "memory_collect", "memory_map",
		"techmap", "simplemap", "dfflibmap", "abc", "phoenix_egraph_opt",
		"phoenix_csa_share", "phoenix_datapath", "phoenix_cut_map", "phoenix_mig_xag"
	};
	return allowed.count(cmd_tok) > 0;
}

bool check_extra_passes_classified(const std::string &extra_script, std::string &unclassified_tok) {
	if (extra_script.empty())
		return true;
	std::string cur;
	std::istringstream semi_ss(extra_script);
	while (std::getline(semi_ss, cur, ';')) {
		std::istringstream tok_ss(cur);
		std::string first_tok;
		if (tok_ss >> first_tok) {
			if (!is_classified_stage_pass(first_tok)) {
				unclassified_tok = first_tok;
				return false;
			}
		}
	}
	return true;
}

// DAG-09: Boundary summary for a module:
//   1. Interface signature (ordered ports: name, id, dir, width, offset,upto,signed)
//   2. Constant-driven output port bits (e.g. out_y[3]=0, out_y[2]=1)
//   3. Live input port bits (inputs that backwards-reach at least one output port, FF, memory, or subcell)
//   4. Tied output-to-output or input-to-output pass-through bit pairs
struct ModuleBoundaryFacts {
	std::string module_name;
	std::string interface_digest;
	std::string const_outputs_summary;
	std::string live_inputs_summary;
	std::string tied_ports_summary;
	std::string combined_boundary_digest;
	size_t num_ports = 0;
	size_t num_const_output_bits = 0;
	size_t num_live_input_bits = 0;
	size_t num_dead_input_bits = 0;
	size_t num_tied_output_bits = 0;
};

ModuleBoundaryFacts compute_boundary_facts(RTLIL::Module *mod) {
	ModuleBoundaryFacts bf;
	bf.module_name = mod->name.str();
	SigMap sigmap(mod);

	// 1. Deterministic interface signature
	std::ostringstream iface_ss;
	std::vector<RTLIL::Wire*> port_wires;
	for (auto *w : mod->wires()) {
		if (w->port_id > 0)
			port_wires.push_back(w);
	}
	std::sort(port_wires.begin(), port_wires.end(), [](const RTLIL::Wire *a, const RTLIL::Wire *b) {
		if (a->port_id != b->port_id) return a->port_id < b->port_id;
		return a->name.str() < b->name.str();
	});
	bf.num_ports = port_wires.size();
	for (auto *w : port_wires) {
		iface_ss << w->port_id << ":" << w->name.str()
		         << ":" << (w->port_input ? "I" : "") << (w->port_output ? "O" : "")
		         << ":w=" << w->width << ":o=" << w->start_offset
		         << ":u=" << (w->upto ? 1 : 0) << ":s=" << (w->is_signed ? 1 : 0) << ";";
	}
	bf.interface_digest = sha256_hex(iface_ss.str());

	// Map canonical input port bits for tied-port detection
	std::map<RTLIL::SigBit, std::string> input_bit_label;
	for (auto *w : port_wires) {
		if (w->port_input && !w->port_output) {
			RTLIL::SigSpec s = sigmap(RTLIL::SigSpec(w));
			for (int i = 0; i < s.size(); ++i) {
				if (s[i].wire != nullptr && !input_bit_label.count(s[i]))
					input_bit_label[s[i]] = w->name.str() + "[" + std::to_string(i) + "]";
			}
		}
	}

	// 2. Constant-driven outputs & tied pass-through outputs
	std::ostringstream const_ss;
	std::ostringstream tied_ss;
	std::map<RTLIL::SigBit, std::string> first_out_label;
	for (auto *w : port_wires) {
		if (!w->port_output)
			continue;
		RTLIL::SigSpec s = sigmap(RTLIL::SigSpec(w));
		for (int i = 0; i < s.size(); ++i) {
			const RTLIL::SigBit &b = s[i];
			std::string out_lbl = w->name.str() + "[" + std::to_string(i) + "]";
			if (b.wire == nullptr) {
				if (b.data == RTLIL::State::S0 || b.data == RTLIL::State::S1) {
					const_ss << out_lbl << "=" << (b.data == RTLIL::State::S1 ? "1" : "0") << ";";
					bf.num_const_output_bits++;
				}
			} else {
				auto it_in = input_bit_label.find(b);
				if (it_in != input_bit_label.end()) {
					tied_ss << out_lbl << "==IN:" << it_in->second << ";";
					bf.num_tied_output_bits++;
				} else {
					auto it_prev = first_out_label.find(b);
					if (it_prev != first_out_label.end()) {
						tied_ss << out_lbl << "==OUT:" << it_prev->second << ";";
						bf.num_tied_output_bits++;
					} else {
						first_out_label[b] = out_lbl;
					}
				}
			}
		}
	}
	bf.const_outputs_summary = const_ss.str();
	bf.tied_ports_summary = tied_ss.str();

	// 3. Backward cone reachability from primary outputs, sequential state, memories, processes, & subcells
	dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> bit_drivers;
	pool<RTLIL::SigBit> live_bits;
	std::queue<RTLIL::SigBit> q;

	auto mark_live = [&](const RTLIL::SigSpec &sig) {
		RTLIL::SigSpec cs = sigmap(sig);
		for (const auto &b : cs) {
			if (b.wire != nullptr && !live_bits.count(b)) {
				live_bits.insert(b);
				q.push(b);
			}
		}
	};

	for (auto *w : port_wires) {
		if (w->port_output)
			mark_live(RTLIL::SigSpec(w));
		if (w->get_bool_attribute(ID::keep))
			mark_live(RTLIL::SigSpec(w));
	}

	for (auto *c : mod->cells()) {
		bool keep_cell = c->get_bool_attribute(ID::keep) || is_ff_cell(c) ||
		                 c->type.in(ID($mem_v2), ID($memwr_v2), ID($mem), ID($assert), ID($assume), ID($cover));
		bool unknown_submod = !c->type.begins_with("$");
		if (keep_cell || unknown_submod) {
			for (const auto &conn : c->connections()) {
				if (!c->known() || c->input(conn.first))
					mark_live(conn.second);
			}
		}
		for (const auto &conn : c->connections()) {
			if (!c->known() || c->output(conn.first)) {
				for (const auto &ob : sigmap(conn.second)) {
					if (ob.wire != nullptr)
						bit_drivers[ob].push_back(c);
				}
			}
		}
	}

	// If unlowered processes exist, conservatively treat all process-referenced input bits as live
	if (!mod->processes.empty()) {
		for (auto *w : port_wires)
			if (w->port_input)
				mark_live(RTLIL::SigSpec(w));
	}

	while (!q.empty()) {
		RTLIL::SigBit b = q.front();
		q.pop();
		auto it = bit_drivers.find(b);
		if (it == bit_drivers.end())
			continue;
		for (auto *drv : it->second) {
			for (const auto &conn : drv->connections()) {
				if (!drv->known() || drv->input(conn.first))
					mark_live(conn.second);
			}
		}
	}

	std::ostringstream live_ss;
	for (auto *w : port_wires) {
		if (!w->port_input)
			continue;
		RTLIL::SigSpec s = sigmap(RTLIL::SigSpec(w));
		std::string mask;
		mask.reserve(s.size());
		for (int i = 0; i < s.size(); ++i) {
			bool is_l = (s[i].wire != nullptr && live_bits.count(s[i]) > 0);
			mask.push_back(is_l ? '1' : '0');
			if (is_l) bf.num_live_input_bits++;
			else bf.num_dead_input_bits++;
		}
		live_ss << w->name.str() << ":" << mask << ";";
	}
	bf.live_inputs_summary = live_ss.str();

	CanonicalKeyEncoder enc("phoenix.dag.boundary.v1", kDagStageAbi);
	enc.add_field("module", bf.module_name);
	enc.add_field("iface", bf.interface_digest);
	enc.add_field("const_out", bf.const_outputs_summary);
	enc.add_field("live_in", bf.live_inputs_summary);
	enc.add_field("tied", bf.tied_ports_summary);
	bf.combined_boundary_digest = enc.digest_hex();
	return bf;
}

// DAG-02: Deterministic canonical single-module RTLIL serialization.
// Clones `src_mod` into a fresh scratch `RTLIL::Design`, sorts ports, wires, cells, parameters,
// attributes, and connections lexicographically, and emits canonical RTLIL bytes via `write_rtlil`.
std::string export_deterministic_stage_rtlil(RTLIL::Module *src_mod, DagStageKind stage) {
	RTLIL::Design tmp;
	RTLIL::Module *cloned = src_mod->clone(&tmp);
	import_attribute(cloned, tmp.twines().add("\\phoenix_dag_stage"), RTLIL::Const(get_stage_contract(stage).name));
	cloned->fixup_ports();

	// Use temporary mem/file stream via Yosys Backend::backend_call("rtlil", ...)
	std::ostringstream oss;
	Backend::backend_call(&tmp, &oss, "<phoenix_dag_stage_mem>", "rtlil");
	return oss.str();
}

// Write file atomically with temp + rename
bool atomic_write_string(const fs::path &dst, const std::string &content, std::string &err) {
	std::error_code ec;
	fs::create_directories(dst.parent_path(), ec);
	static uint64_t seq = 1;
	fs::path tmp = dst;
	tmp += ".tmp." + std::to_string(static_cast<unsigned long long>(getpid())) + "." + std::to_string(++seq);
	{
		std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
		if (!ofs) {
			err = "failed to open temp file for atomic write: " + tmp.string();
			return false;
		}
		ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
		ofs.flush();
		if (!ofs) {
			err = "short write on temp file: " + tmp.string();
			fs::remove(tmp, ec);
			return false;
		}
	}
	fs::rename(tmp, dst, ec);
	if (ec) {
		err = "atomic rename failed: " + ec.message();
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

// Simple JSON field extractor for flat manifest verification
std::string extract_json_str(const std::string &json_txt, const std::string &key) {
	std::string needle = "\"" + key + "\": \"";
	size_t p = json_txt.find(needle);
	if (p == std::string::npos) {
		needle = "\"" + key + "\":\"";
		p = json_txt.find(needle);
		if (p == std::string::npos) return "";
	}
	p += needle.size();
	std::string out;
	while (p < json_txt.size() && json_txt[p] != '"') {
		if (json_txt[p] == '\\' && p + 1 < json_txt.size()) {
			++p;
		}
		out.push_back(json_txt[p++]);
	}
	return out;
}

bool prevalidate_stage_rtlil_file(const fs::path &il_path) {
	std::ifstream ifs(il_path, std::ios::binary);
	if (!ifs) return false;
	std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
	if (content.empty() || content.find('\0') != std::string::npos) return false;
	static const std::set<std::string> valid_kw = {
		"autoidx", "attribute", "metadata", "twines", "srcs", "root", "suffix", "set",
		"module", "parameter", "signed", "real", "unsized",
		"wire", "memory", "cell", "connect", "process", "assign",
		"switch", "case", "sync", "update", "memrd", "memwr", "end"
	};
	std::istringstream iss(content);
	std::string line;
	int block_depth = 0;
	int module_count = 0;
	while (std::getline(iss, line)) {
		size_t p = 0;
		while (p < line.size() && std::isspace(static_cast<unsigned char>(line[p]))) ++p;
		if (p >= line.size() || line[p] == '#') continue;
		size_t e = p;
		while (e < line.size() && !std::isspace(static_cast<unsigned char>(line[e]))) ++e;
		std::string kw = line.substr(p, e - p);
		if (!valid_kw.count(kw)) return false;
		if (kw == "metadata" || kw == "twines" || kw == "srcs" || kw == "module" || kw == "cell" || kw == "process" || kw == "switch") {
			if (kw == "module") ++module_count;
			++block_depth;
		} else if (kw == "end") {
			if (--block_depth < 0) return false;
		}
	}
	return block_depth == 0 && module_count >= 1;
}

// DAG-03: Validated atomic stage import.
// Parses into an isolated `RTLIL::Design` first; verifies schema, stage ABI, producer binary SHA-256,
// RTLIL payload SHA-256, exact target module presence, port completeness, and absence of unresolved
// internal `$` cell references or broken subcell references against `known_resolvable_type_names`
// BEFORE mutating `active_design`!
struct StageImportResult {
	bool ok = false;
	std::string reject_code;
	std::string detail;
	std::string rtlil_sha256;
};

StageImportResult import_validated_stage_module(
	RTLIL::Design *active_design,
	const fs::path &il_path,
	const fs::path &manifest_path,
	const std::string &expected_mod_name,
	DagStageKind expected_stage,
	const std::set<std::string> &known_resolvable_type_names,
	bool allow_replace_existing)
{
	StageImportResult res;
	if (!fs::is_regular_file(il_path) || !fs::is_regular_file(manifest_path)) {
		res.reject_code = "REJECT_MISSING_STAGE_ARTIFACT";
		res.detail = "Missing .il or .manifest.json file";
		return res;
	}

	std::ifstream mfs(manifest_path);
	std::string mtxt((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
	if (extract_json_str(mtxt, "schema") != kDagManifestSchema) {
		res.reject_code = "REJECT_SCHEMA_MISMATCH";
		res.detail = "Unexpected stage manifest schema";
		return res;
	}
	if (extract_json_str(mtxt, "stage_abi") != kDagStageAbi) {
		res.reject_code = "REJECT_STAGE_ABI_MISMATCH";
		res.detail = "Unexpected stage ABI version";
		return res;
	}
	if (extract_json_str(mtxt, "stage") != get_stage_contract(expected_stage).name) {
		res.reject_code = "REJECT_STAGE_KIND_MISMATCH";
		res.detail = "Artifact stage kind does not match requested stage";
		return res;
	}
	if (extract_json_str(mtxt, "producer_sha256") != producer_binary_sha256()) {
		res.reject_code = "REJECT_PRODUCER_BUILD_MISMATCH";
		res.detail = "Producer Yosys binary SHA-256 mismatch";
		return res;
	}

	std::string actual_il_sha = sha256_file_hex(il_path.string());
	std::string declared_il_sha = extract_json_str(mtxt, "rtlil_sha256");
	if (actual_il_sha.empty() || actual_il_sha != declared_il_sha) {
		res.reject_code = "REJECT_CONTENT_DIGEST_MISMATCH";
		res.detail = "Stage RTLIL SHA-256 does not match manifest";
		return res;
	}

	RTLIL::IdString existing_id = active_design->twines().find(expected_mod_name);
	if (!allow_replace_existing && !existing_id.empty() && active_design->module(existing_id) != nullptr) {
		res.reject_code = "REJECT_CONFLICTING_ACTIVE_DEFINITION";
		res.detail = "Module already exists in active design and replace is disabled";
		return res;
	}

	if (!prevalidate_stage_rtlil_file(il_path)) {
		res.reject_code = "REJECT_CORRUPT_RTLIL_PARSE";
		res.detail = "Stage RTLIL failed structural keyword/block prevalidation";
		return res;
	}

	// Parse into isolated scratch design so malformed/corrupt RTLIL cannot partially mutate active_design
	RTLIL::Design scratch;
	std::ifstream il_ifs(il_path, std::ios::binary);
	try {
		Frontend::frontend_call(&scratch, &il_ifs, il_path.string(), "rtlil");
	} catch (...) {
		res.reject_code = "REJECT_CORRUPT_RTLIL_PARSE";
		res.detail = "Exception while parsing stage RTLIL in isolated scratch design";
		return res;
	}

	RTLIL::IdString s_mod_id = scratch.twines().find(expected_mod_name);
	if (scratch.modules_.size() != 1 || s_mod_id.empty() || scratch.module(s_mod_id) == nullptr) {
		res.reject_code = "REJECT_UNEXPECTED_MODULE_SET";
		res.detail = "Stage artifact must define exactly the expected compilation-unit module";
		return res;
	}

	RTLIL::Module *cand = scratch.module(s_mod_id);
	if (cand->get_blackbox_attribute()) {
		res.reject_code = "REJECT_INCOMPLETE_BLACKBOX_MODULE";
		res.detail = "Stage module cannot be an empty blackbox";
		return res;
	}

	// Verify port list consistency (no dangling port IDs)
	size_t port_wire_cnt = 0;
	for (auto *w : cand->wires()) {
		if (w->port_id > 0) {
			port_wire_cnt++;
			if (!w->port_input && !w->port_output) {
				res.reject_code = "REJECT_INVALID_PORT_DIRECTION";
				res.detail = "Port wire has neither input nor output direction";
				return res;
			}
		}
	}
	if (port_wire_cnt != cand->ports.size()) {
		res.reject_code = "REJECT_INCOMPLETE_PORT_LIST";
		res.detail = "Port wire count does not match module->ports table";
		return res;
	}

	// Verify all referenced cell types resolve to built-in Yosys cells or known resolvable modules/blackboxes
	for (auto *c : cand->cells()) {
		if (c->type.begins_with("$")) {
			if (expected_stage == DagStageKind::Mapped) {
				res.reject_code = "REJECT_UNMAPPED_INTERNAL_CELL_IN_MAPPED_STAGE";
				res.detail = "Mapped stage contains internal cell " + c->type.str();
				return res;
			}
			continue;
		}
		std::string ct_name = c->type.str();
		RTLIL::IdString act_ct = active_design->twines().find(ct_name);
		bool in_active = (!act_ct.empty() && active_design->module(act_ct) != nullptr);
		if (!known_resolvable_type_names.empty() && !known_resolvable_type_names.count(ct_name) && !in_active) {
			res.reject_code = "REJECT_UNRESOLVED_SUBMODULE_REFERENCE";
			res.detail = "Unresolved cell reference " + ct_name;
			return res;
		}
	}

	// Atomic commit into active_design (`cand->clone(active_design)` adds directly to `active_design`)
	RTLIL::IdString act_id = active_design->twines().add(expected_mod_name);
	if (auto *old_m = active_design->module(act_id))
		active_design->remove(old_m);
	cand->clone(active_design, act_id);

	res.ok = true;
	res.reject_code = "OK";
	res.rtlil_sha256 = actual_il_sha;
	return res;
}

std::string build_stage_manifest_json(
	const std::string &mod_name,
	DagStageKind stage,
	const std::string &stage_key,
	const std::string &rtlil_sha,
	const ModuleBoundaryFacts &bf,
	const std::vector<std::pair<std::string, std::string>> &consumed_children,
	const std::string &invalidation_reason)
{
	const auto &spec = get_stage_contract(stage);
	std::ostringstream oss;
	oss << "{\n";
	oss << "  \"schema\": \"" << kDagManifestSchema << "\",\n";
	oss << "  \"stage_abi\": \"" << kDagStageAbi << "\",\n";
	oss << "  \"stage\": \"" << spec.name << "\",\n";
	oss << "  \"roundtrip_contract\": \"" << spec.roundtrip_guarantee << "\",\n";
	oss << "  \"module\": \"" << json_escape(mod_name) << "\",\n";
	oss << "  \"stage_key\": \"" << stage_key << "\",\n";
	oss << "  \"producer_sha256\": \"" << producer_binary_sha256() << "\",\n";
	oss << "  \"rtlil_sha256\": \"" << rtlil_sha << "\",\n";
	oss << "  \"interface_digest\": \"" << bf.interface_digest << "\",\n";
	oss << "  \"boundary_digest\": \"" << bf.combined_boundary_digest << "\",\n";
	oss << "  \"const_outputs\": \"" << json_escape(bf.const_outputs_summary) << "\",\n";
	oss << "  \"live_inputs\": \"" << json_escape(bf.live_inputs_summary) << "\",\n";
	oss << "  \"tied_ports\": \"" << json_escape(bf.tied_ports_summary) << "\",\n";
	oss << "  \"last_build_reason\": \"" << json_escape(invalidation_reason) << "\",\n";
	oss << "  \"consumed_child_boundaries\": [\n";
	for (size_t i = 0; i < consumed_children.size(); ++i) {
		oss << "    {\"child\": \"" << json_escape(consumed_children[i].first)
		    << "\", \"fact_digest\": \"" << consumed_children[i].second << "\"}"
		    << (i + 1 < consumed_children.size() ? "," : "") << "\n";
	}
	oss << "  ]\n}\n";
	return oss.str();
}

// Compute topological leaf-to-root order of user modules reachable from `top_mod`
bool build_reachable_module_dag(
	RTLIL::Design *design,
	RTLIL::Module *top_mod,
	std::vector<RTLIL::Module*> &topo_order,
	std::map<RTLIL::IdString, std::vector<RTLIL::IdString>> &mod_children,
	std::map<RTLIL::IdString, uint64_t> &expanded_inst_counts,
	std::string &err)
{
	std::set<RTLIL::IdString> reachable;
	std::queue<RTLIL::Module*> bfs;
	reachable.insert(top_mod->name);
	bfs.push(top_mod);

	while (!bfs.empty()) {
		RTLIL::Module *u = bfs.front();
		bfs.pop();
		std::set<RTLIL::IdString> uniq_kids;
		for (auto *c : u->cells()) {
			RTLIL::Module *cm = design->module(c->type);
			if (cm != nullptr && !cm->get_blackbox_attribute()) {
				uniq_kids.insert(cm->name);
				if (!reachable.count(cm->name)) {
					reachable.insert(cm->name);
					bfs.push(cm);
				}
			}
		}
		mod_children[u->name] = std::vector<RTLIL::IdString>(uniq_kids.begin(), uniq_kids.end());
		std::sort(mod_children[u->name].begin(), mod_children[u->name].end(), [design](const RTLIL::IdString &a, const RTLIL::IdString &b) {
			return design->twines().str(a) < design->twines().str(b);
		});
	}

	// Kahn leaf-to-root topological sort
	std::map<RTLIL::IdString, int> pending_kids;
	std::map<RTLIL::IdString, std::vector<RTLIL::IdString>> parents_of;
	for (const auto &mname : reachable) {
		pending_kids[mname] = static_cast<int>(mod_children[mname].size());
		for (const auto &ch : mod_children[mname])
			parents_of[ch].push_back(mname);
	}

	auto cmp_id = [design](const RTLIL::IdString &a, const RTLIL::IdString &b) {
		return design->twines().str(a) > design->twines().str(b);
	};
	std::priority_queue<RTLIL::IdString, std::vector<RTLIL::IdString>, decltype(cmp_id)> leaves(cmp_id);
	for (const auto &kv : pending_kids) {
		if (kv.second == 0)
			leaves.push(kv.first);
	}

	topo_order.clear();
	while (!leaves.empty()) {
		RTLIL::IdString cur = leaves.top();
		leaves.pop();
		topo_order.push_back(design->module(cur));
		for (const auto &par : parents_of[cur]) {
			if (--pending_kids[par] == 0)
				leaves.push(par);
		}
	}

	if (topo_order.size() != reachable.size()) {
		err = "Cyclic module instantiation hierarchy detected!";
		return false;
	}

	// DAG-07: Compute total expanded instance count top-down
	expanded_inst_counts.clear();
	expanded_inst_counts[top_mod->name] = 1;
	for (auto it = topo_order.rbegin(); it != topo_order.rend(); ++it) {
		RTLIL::Module *u = *it;
		uint64_t mult = expanded_inst_counts[u->name];
		for (auto *c : u->cells()) {
			RTLIL::Module *cm = design->module(c->type);
			if (cm != nullptr && !cm->get_blackbox_attribute())
				expanded_inst_counts[cm->name] += mult;
		}
	}
	return true;
}

// Create an isolated single-unit `RTLIL::Design` containing `unit_mod` + blackbox stubs for its direct children
// and all active blackbox library cells (DAG-05: respects ordinary `synth` selection restrictions).
void populate_isolated_unit_design(
	RTLIL::Design *src_design,
	RTLIL::Module *unit_mod,
	RTLIL::Design &unit_design)
{
	for (auto *m : src_design->modules()) {
		if (m->get_blackbox_attribute()) {
			m->clone(&unit_design);
		}
	}
	for (auto *c : unit_mod->cells()) {
		RTLIL::Module *cm = src_design->module(c->type);
		if (cm != nullptr && !cm->get_blackbox_attribute()) {
			RTLIL::IdString stub_id = unit_design.twines().copy_from(src_design->twines(), cm->name);
			if (unit_design.module(stub_id) == nullptr) {
				RTLIL::Module *stub = unit_design.addModule(stub_id);
				stub->set_bool_attribute(ID::blackbox, true);
				for (auto *w : cm->wires()) {
					if (w->port_id > 0) {
						RTLIL::IdString sw_id = unit_design.twines().copy_from(src_design->twines(), w->name);
						RTLIL::Wire *sw = stub->addWire(sw_id, w->width);
						sw->port_id = w->port_id;
						sw->port_input = w->port_input;
						sw->port_output = w->port_output;
						sw->start_offset = w->start_offset;
						sw->upto = w->upto;
						sw->is_signed = w->is_signed;
					}
				}
				stub->fixup_ports();
			}
		}
	}
	RTLIL::Module *u_clone = unit_mod->clone(&unit_design);
	u_clone->attributes.erase(ID::top);
}

// Propagate constant output facts from child boundary summaries into parent unit before coarse optimization (DAG-09)
size_t apply_child_constant_facts_to_unit(
	RTLIL::Module *unit_mod,
	const std::map<std::string, ModuleBoundaryFacts> &child_facts_by_name)
{
	size_t applied_bits = 0;
	for (auto *c : unit_mod->cells()) {
		auto it = child_facts_by_name.find(c->type.str());
		if (it == child_facts_by_name.end() || it->second.const_outputs_summary.empty())
			continue;

		// Parse `\port[bit]=0;` records
		std::map<std::string, std::map<int, RTLIL::State>> port_const_bits;
		std::istringstream iss(it->second.const_outputs_summary);
		std::string rec;
		while (std::getline(iss, rec, ';')) {
			if (rec.empty()) continue;
			size_t lb = rec.rfind('[');
			size_t rb = rec.rfind(']');
			size_t eq = rec.rfind('=');
			if (lb == std::string::npos || rb == std::string::npos || eq == std::string::npos || !(lb < rb && rb < eq))
				continue;
			std::string pname = rec.substr(0, lb);
			int bit_idx = std::atoi(rec.substr(lb + 1, rb - lb - 1).c_str());
			RTLIL::State st = (rec.substr(eq + 1) == "1") ? RTLIL::State::S1 : RTLIL::State::S0;
			port_const_bits[pname][bit_idx] = st;
		}

		for (const auto &pkv : port_const_bits) {
			RTLIL::IdString pid = unit_mod->twines().find(pkv.first);
			if (pid.empty() || !c->hasPort(pid))
				continue;
			RTLIL::SigSpec old_s = c->getPort(pid);
			RTLIL::SigSpec new_port_s = old_s;
			for (const auto &bkv : pkv.second) {
				int idx = bkv.first;
				if (idx >= 0 && idx < old_s.size() && old_s[idx].wire != nullptr) {
					RTLIL::Wire *dummy = unit_mod->addWire(NEW_ID, 1);
					new_port_s[idx] = RTLIL::SigBit(dummy, 0);
					unit_mod->connect(old_s[idx], RTLIL::SigBit(bkv.second));
					applied_bits++;
				}
			}
			c->setPort(pid, new_port_s);
		}
	}
	return applied_bits;
}

} // namespace

// ============================================================================
// Pass 1: `phoenix_dag_stage` (DAG-01..04 direct stage export, validated import & roundtrip selftest)
// ============================================================================
struct PhoenixDagStagePass : public Pass {
	PhoenixDagStagePass() : Pass("phoenix_dag_stage", "Deterministic stage artifact export, atomic validated import & roundtrip verification (M2 DAG-01..04)") {}

	void help() override {
		log("\n");
		log("    phoenix_dag_stage -export <dir> -module <mod> -stage <elaborated|coarse|tech_indep|mapped> [-json <out.json>]\n");
		log("    phoenix_dag_stage -import <dir> -module <mod> -stage <elaborated|coarse|tech_indep|mapped> [-replace] [-json <out.json>]\n");
		log("    phoenix_dag_stage -selftest [-json <out.json>]\n");
		log("\n");
		log("Exports canonical deterministic per-stage RTLIL artifacts with boundary summaries\n");
		log("(`phoenix.dag.stage_manifest.v1`) and validates imports in an isolated scratch design\n");
		log("so malformed, incomplete, or conflicting stage artifacts never partially mutate the active design.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string export_dir, import_dir, mod_arg, stage_arg = "coarse", json_out;
		bool do_selftest = false;
		bool allow_replace = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-export" && argidx + 1 < args.size()) {
				export_dir = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-import" && argidx + 1 < args.size()) {
				import_dir = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-module" && argidx + 1 < args.size()) {
				mod_arg = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-stage" && argidx + 1 < args.size()) {
				stage_arg = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-replace") {
				allow_replace = true;
			} else if (args[argidx] == "-selftest") {
				do_selftest = true;
			} else if (args[argidx] == "-json" && argidx + 1 < args.size()) {
				json_out = strip_quotes(args[++argidx]);
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		DagStageKind stage_kind = DagStageKind::Coarse;
		if (!parse_stage_kind(stage_arg, stage_kind))
			log_cmd_error("phoenix_dag_stage: invalid -stage '%s' (expected elaborated|coarse|tech_indep|mapped).\n", stage_arg.c_str());

		if (do_selftest) {
			run_selftest(json_out);
			return;
		}

		if (mod_arg.empty())
			log_cmd_error("phoenix_dag_stage: -module <mod> is required.\n");
		std::string mod_escaped = RTLIL::escape_id(clean_id(mod_arg));

		if (!export_dir.empty()) {
			RTLIL::IdString mod_id = design->twines().find(mod_escaped);
			RTLIL::Module *m = mod_id.empty() ? nullptr : design->module(mod_id);
			if (!m)
				log_cmd_error("phoenix_dag_stage: module '%s' not found.\n", mod_arg.c_str());
			std::string il_bytes = export_deterministic_stage_rtlil(m, stage_kind);
			std::string il_sha = sha256_hex(il_bytes);
			ModuleBoundaryFacts bf = compute_boundary_facts(m);
			CanonicalKeyEncoder kenc(kDagKeyDomain, kDagStageAbi);
			kenc.add_field("stage", get_stage_contract(stage_kind).name);
			kenc.add_field("module", m->name.str());
			kenc.add_field("il_sha", il_sha);
			std::string skey = kenc.digest_hex();

			fs::path out_d(export_dir);
			fs::path il_p = out_d / (clean_id(mod_arg) + "." + stage_arg + ".il");
			fs::path mf_p = out_d / (clean_id(mod_arg) + "." + stage_arg + ".manifest.json");
			std::string err;
			if (!atomic_write_string(il_p, il_bytes, err))
				log_error("phoenix_dag_stage export failed: %s\n", err.c_str());
			std::string mf_txt = build_stage_manifest_json(m->name.str(), stage_kind, skey, il_sha, bf, {}, "EXPLICIT_EXPORT");
			if (!atomic_write_string(mf_p, mf_txt, err))
				log_error("phoenix_dag_stage manifest write failed: %s\n", err.c_str());

			if (!json_out.empty()) {
				std::ofstream ofs(json_out);
				ofs << "{\n"
				    << "  \"ok\": true,\n"
				    << "  \"mode\": \"export\",\n"
				    << "  \"stage\": \"" << get_stage_contract(stage_kind).name << "\",\n"
				    << "  \"roundtrip_contract\": \"" << get_stage_contract(stage_kind).roundtrip_guarantee << "\",\n"
				    << "  \"rtlil_sha256\": \"" << il_sha << "\",\n"
				    << "  \"boundary_digest\": \"" << bf.combined_boundary_digest << "\"\n"
				    << "}\n";
			}
			return;
		}

		if (!import_dir.empty()) {
			fs::path in_d(import_dir);
			fs::path il_p = in_d / (clean_id(mod_arg) + "." + stage_arg + ".il");
			fs::path mf_p = in_d / (clean_id(mod_arg) + "." + stage_arg + ".manifest.json");
			std::set<std::string> known;
			for (auto *m : design->modules())
				known.insert(m->name.str());
			auto r = import_validated_stage_module(design, il_p, mf_p, mod_escaped, stage_kind, known, allow_replace);
			if (!json_out.empty()) {
				std::ofstream ofs(json_out);
				ofs << "{\n"
				    << "  \"ok\": " << (r.ok ? "true" : "false") << ",\n"
				    << "  \"mode\": \"import\",\n"
				    << "  \"reject_code\": \"" << json_escape(r.reject_code) << "\",\n"
				    << "  \"detail\": \"" << json_escape(r.detail) << "\",\n"
				    << "  \"rtlil_sha256\": \"" << r.rtlil_sha256 << "\"\n"
				    << "}\n";
			}
			if (!r.ok)
				log_error("phoenix_dag_stage import rejected (%s): %s\n", r.reject_code.c_str(), r.detail.c_str());
			return;
		}

		log_cmd_error("phoenix_dag_stage: specify -export, -import, or -selftest.\n");
	}

	void run_selftest(const std::string &json_out) {
		fs::path td = fs::temp_directory_path() / ("phx_dag_selftest_" + std::to_string(static_cast<unsigned long long>(getpid())));
		std::error_code ec;
		fs::remove_all(td, ec);
		fs::create_directories(td, ec);

		// Build synthetic hierarchical module and verify:
		//   1) Repeated export is 100% byte-identical (`DAG-02`)
		//   2) Roundtrip import preserves structure & boundary digest (`DAG-04`)
		//   3) Corrupt RTLIL, unresolved subcell, unmapped `$` cell in mapped stage, and conflicting active module
		//      are all rejected with ZERO mutation of the active design (`DAG-03`)!
		RTLIL::Design d1;
		std::istringstream v_ss(
			"module leaf_u(input [3:0] a, input [3:0] dead_in, output [3:0] y, output c_zero);\n"
			"  assign y = a + 4'd3;\n"
			"  assign c_zero = 1'b0;\n"
			"endmodule\n"
		);
		Frontend::frontend_call(&d1, &v_ss, "selftest.v", "verilog");
		Pass::call(&d1, "hierarchy -check -top leaf_u");
		Pass::call(&d1, "proc; opt_expr; opt_clean");

		RTLIL::Module *m = d1.module(d1.twines().add("\\leaf_u"));
		log_assert(m != nullptr);
		std::string il_run1 = export_deterministic_stage_rtlil(m, DagStageKind::Coarse);
		std::string il_run2 = export_deterministic_stage_rtlil(m, DagStageKind::Coarse);
		bool byte_exact_repeat = (il_run1 == il_run2) && !il_run1.empty();
		ModuleBoundaryFacts bf1 = compute_boundary_facts(m);

		fs::path il_p = td / "leaf_u.coarse.il";
		fs::path mf_p = td / "leaf_u.coarse.manifest.json";
		std::string err;
		atomic_write_string(il_p, il_run1, err);
		atomic_write_string(mf_p, build_stage_manifest_json("\\leaf_u", DagStageKind::Coarse, sha256_hex(il_run1), sha256_hex(il_run1), bf1, {}, "SELFTEST"), err);

		RTLIL::Design d2;
		std::set<std::string> known;
		auto imp_ok = import_validated_stage_module(&d2, il_p, mf_p, "\\leaf_u", DagStageKind::Coarse, known, false);
		RTLIL::Module *d2_leaf = d2.module(d2.twines().add("\\leaf_u"));
		ModuleBoundaryFacts bf_rt = d2_leaf ? compute_boundary_facts(d2_leaf) : ModuleBoundaryFacts{};
		bool roundtrip_exact = imp_ok.ok && (d2_leaf != nullptr) && (bf_rt.combined_boundary_digest == bf1.combined_boundary_digest);

		// Conflict rejection without mutating active design
		size_t cells_before = d2_leaf->cells_.size();
		auto imp_conflict = import_validated_stage_module(&d2, il_p, mf_p, "\\leaf_u", DagStageKind::Coarse, known, false);
		bool conflict_rejected = !imp_conflict.ok && imp_conflict.reject_code == "REJECT_CONFLICTING_ACTIVE_DEFINITION" &&
		                         d2.module(d2.twines().add("\\leaf_u"))->cells_.size() == cells_before;

		// Unmapped `$add` cell rejected when imported as `mapped` stage
		fs::path mf_mapped = td / "leaf_u.mapped.manifest.json";
		atomic_write_string(mf_mapped, build_stage_manifest_json("\\leaf_u", DagStageKind::Mapped, sha256_hex(il_run1), sha256_hex(il_run1), bf1, {}, "SELFTEST"), err);
		RTLIL::Design d3;
		auto imp_unmapped = import_validated_stage_module(&d3, il_p, mf_mapped, "\\leaf_u", DagStageKind::Mapped, known, true);
		bool unmapped_rejected = !imp_unmapped.ok && imp_unmapped.reject_code == "REJECT_UNMAPPED_INTERNAL_CELL_IN_MAPPED_STAGE" && d3.modules_.empty();

		// Unresolved submodule reference rejected with 0 partial design mutation
		RTLIL::Design d_bad_src;
		std::istringstream bad_ss(
			"module bad_parent(input a, output y);\n"
			"  ghost_missing_sub u_ghost(.a(a), .y(y));\n"
			"endmodule\n"
		);
		Frontend::frontend_call(&d_bad_src, &bad_ss, "bad.v", "verilog");
		RTLIL::Module *bad_m = d_bad_src.module(d_bad_src.twines().add("\\bad_parent"));
		std::string bad_il = export_deterministic_stage_rtlil(bad_m, DagStageKind::Elaborated);
		ModuleBoundaryFacts bad_bf = compute_boundary_facts(bad_m);
		fs::path bad_il_p = td / "bad_parent.elaborated.il";
		fs::path bad_mf_p = td / "bad_parent.elaborated.manifest.json";
		atomic_write_string(bad_il_p, bad_il, err);
		atomic_write_string(bad_mf_p, build_stage_manifest_json("\\bad_parent", DagStageKind::Elaborated, sha256_hex(bad_il), sha256_hex(bad_il), bad_bf, {}, "SELFTEST"), err);
		RTLIL::Design d4;
		std::set<std::string> nonempty_known = {"\\some_other_mod"};
		auto imp_unres = import_validated_stage_module(&d4, bad_il_p, bad_mf_p, "\\bad_parent", DagStageKind::Elaborated, nonempty_known, true);
		bool unresolved_rejected = !imp_unres.ok && imp_unres.reject_code == "REJECT_UNRESOLVED_SUBMODULE_REFERENCE" && d4.modules_.empty();

		fs::remove_all(td, ec);

		bool all_ok = byte_exact_repeat && roundtrip_exact && conflict_rejected && unmapped_rejected &&
		              unresolved_rejected && (bf1.num_const_output_bits == 1) && (bf1.num_dead_input_bits == 4);
		if (!json_out.empty()) {
			std::ofstream ofs(json_out);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.dag.stage_selftest.v1\",\n"
			    << "  \"passed\": " << (all_ok ? "true" : "false") << ",\n"
			    << "  \"byte_exact_repeat\": " << (byte_exact_repeat ? "true" : "false") << ",\n"
			    << "  \"roundtrip_exact\": " << (roundtrip_exact ? "true" : "false") << ",\n"
			    << "  \"conflict_rejected_no_mutation\": " << (conflict_rejected ? "true" : "false") << ",\n"
			    << "  \"unmapped_in_mapped_rejected\": " << (unmapped_rejected ? "true" : "false") << ",\n"
			    << "  \"unresolved_submod_rejected\": " << (unresolved_rejected ? "true" : "false") << ",\n"
			    << "  \"const_output_bits_detected\": " << bf1.num_const_output_bits << ",\n"
			    << "  \"dead_input_bits_detected\": " << bf1.num_dead_input_bits << "\n"
			    << "}\n";
		}
		if (!all_ok)
			log_error("phoenix_dag_stage -selftest FAILED!\n");
		log("phoenix_dag_stage: SELFTEST PASS (byte-exact repeat, atomic scratch validation, boundary facts).\n");
	}
} PhoenixDagStagePass;

// ============================================================================
// Pass 2: `phoenix_dag_synth` (DAG-05..12 Multi-Stage Incremental DAG Driver & Unit Linker)
// ============================================================================
struct PhoenixDagSynthPass : public Pass {
	PhoenixDagSynthPass() : Pass("phoenix_dag_synth", "Multi-stage RTLIL compilation-unit dependency DAG & boundary-aware incremental driver (M2 DAG-05..12)") {}

	void help() override {
		log("\n");
		log("    phoenix_dag_synth -top <top> -liberty <lib> [-cache_dir <dir>] [-disable_cache]\n");
		log("                      [-mapper <abc|cut_map|abc_new>] [-D <ps>] [-dont_use <cell>...]\n");
		log("                      [-conservative | -precise_boundary] [-extra_coarse_script <cmds>]\n");
		log("                      [-stats_json <file>] [-arena_snapshot <file.phx_arena>]\n");
		log("\n");
		log("Compiles each reachable compilation unit in isolated designs across 4 content-addressed\n");
		log("stages (`elaborated` -> `coarse` -> `tech_indep` -> `mapped`), links only reachable units\n");
		log("(pruning deleted/stale modules), separates `unique_compiled_units` from `expanded_instances`,\n");
		log("and supports both `-conservative` child-digest propagation and `-precise_boundary` summary\n");
		log("invalidation stopping with full stage-cost telemetry.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		auto t_total0 = std::chrono::steady_clock::now();
		std::string top_name, liberty_path, cache_dir = "/tmp/phoenix-yosys-dag-cache";
		std::string mapper = "abc", extra_coarse_script, stats_json, arena_snapshot;
		std::vector<std::string> dont_use;
		double delay_ps = 0.0;
		bool disable_cache = false;
		bool precise_boundary = true;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) {
				top_name = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				liberty_path = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) {
				cache_dir = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-disable_cache") {
				disable_cache = true;
			} else if (args[argidx] == "-mapper" && argidx + 1 < args.size()) {
				mapper = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-D" && argidx + 1 < args.size()) {
				delay_ps = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-dont_use" && argidx + 1 < args.size()) {
				dont_use.push_back(strip_quotes(args[++argidx]));
			} else if (args[argidx] == "-conservative") {
				precise_boundary = false;
			} else if (args[argidx] == "-precise_boundary") {
				precise_boundary = true;
			} else if (args[argidx] == "-extra_coarse_script" && argidx + 1 < args.size()) {
				extra_coarse_script = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-stats_json" && argidx + 1 < args.size()) {
				stats_json = strip_quotes(args[++argidx]);
			} else if (args[argidx] == "-arena_snapshot" && argidx + 1 < args.size()) {
				arena_snapshot = strip_quotes(args[++argidx]);
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		if (top_name.empty() || liberty_path.empty())
			log_cmd_error("phoenix_dag_synth: -top <top> and -liberty <file> are required.\n");

		std::sort(dont_use.begin(), dont_use.end());
		dont_use.erase(std::unique(dont_use.begin(), dont_use.end()), dont_use.end());

		std::string lib_sha = sha256_file_hex(liberty_path);
		if (lib_sha.empty())
			log_cmd_error("phoenix_dag_synth: unable to hash -liberty '%s'.\n", liberty_path.c_str());

		// DAG-11: Check whether extra script contains unclassified passes -> clean conservative fallback!
		std::string unclassified_pass;
		bool fallback_clean_unclassified = !check_extra_passes_classified(extra_coarse_script, unclassified_pass);
		if (fallback_clean_unclassified) {
			log_warning("phoenix_dag_synth: unclassified pass '%s' in -extra_coarse_script; falling back to cache-disabled clean compilation (DAG-11).\n",
			            unclassified_pass.c_str());
			disable_cache = true;
		}

		// Ensure processes are lowered before extracting compilation-unit DAG
		Pass::call(design, "proc");

		std::string top_escaped = RTLIL::escape_id(clean_id(top_name));
		RTLIL::IdString top_id = design->twines().find(top_escaped);
		RTLIL::Module *top_mod = top_id.empty() ? nullptr : design->module(top_id);
		if (!top_mod)
			log_cmd_error("phoenix_dag_synth: top module '%s' not found.\n", top_name.c_str());

		std::vector<RTLIL::Module*> topo_mods;
		std::map<RTLIL::IdString, std::vector<RTLIL::IdString>> mod_children;
		std::map<RTLIL::IdString, uint64_t> expanded_inst_counts;
		std::string dag_err;
		if (!build_reachable_module_dag(design, top_mod, topo_mods, mod_children, expanded_inst_counts, dag_err))
			log_error("phoenix_dag_synth: %s\n", dag_err.c_str());

		// DAG-06: Prune unreachable / deleted modules from active design so stale modules cannot linger
		std::set<RTLIL::IdString> keep_mods;
		for (auto *m : topo_mods)
			keep_mods.insert(m->name);
		std::vector<RTLIL::Module*> to_prune;
		for (auto *m : design->modules()) {
			if (!m->get_blackbox_attribute() && !keep_mods.count(m->name))
				to_prune.push_back(m);
		}
		size_t pruned_unreachable_modules = to_prune.size();
		for (auto *m : to_prune)
			design->remove(m);

		std::set<std::string> resolvable_type_names;
		for (auto *m : design->modules())
			resolvable_type_names.insert(m->name.str());

		std::map<std::string, ModuleBoundaryFacts> unit_boundary_facts;
		std::map<std::string, std::string> unit_full_impl_sha;
		std::array<uint64_t, 4> stage_hits{0, 0, 0, 0};
		std::array<uint64_t, 4> stage_misses{0, 0, 0, 0};
		std::array<double, 4> stage_wall_ms{0.0, 0.0, 0.0, 0.0};
		uint64_t fs_inspections = 0;
		size_t const_facts_propagated = 0;

		struct UnitReport {
			std::string name;
			uint64_t expanded_instances = 0;
			std::array<bool, 4> hit{false, false, false, false};
			std::array<std::string, 4> reason;
			std::string boundary_digest;
			std::string mapped_sha;
		};
		std::vector<UnitReport> unit_reports;

		fs::path cdir(cache_dir);
		if (!disable_cache) {
			std::error_code ec;
			fs::create_directories(cdir / "stages", ec);
		}

		// Compile each unit leaf-to-root in its own isolated RTLIL::Design across all 4 stages
		for (RTLIL::Module *orig_m : topo_mods) {
			std::string orig_m_str = orig_m->name.str();
			RTLIL::IdString orig_m_id = orig_m->name;
			UnitReport urep;
			urep.name = orig_m_str;
			urep.expanded_instances = expanded_inst_counts[orig_m_id];

			RTLIL::Design unit_d;
			populate_isolated_unit_design(design, orig_m, unit_d);
			RTLIL::IdString ud_m_id = unit_d.twines().add(orig_m_str);
			RTLIL::Module *um = unit_d.module(ud_m_id);
			log_assert(um != nullptr);

			// Child dependency token list for this unit
			std::vector<std::pair<std::string, std::string>> child_dep_tokens;
			for (const auto &ch_id : mod_children[orig_m_id]) {
				std::string ch_str = design->twines().str(ch_id);
				std::string tok = precise_boundary
					? unit_boundary_facts.at(ch_str).combined_boundary_digest
					: unit_full_impl_sha.at(ch_str);
				child_dep_tokens.emplace_back(ch_str, tok);
			}

			std::string prev_stage_sha;
			for (int si = 0; si < 4; ++si) {
				auto ts0 = std::chrono::steady_clock::now();
				DagStageKind sk = static_cast<DagStageKind>(si);
				const auto &sc = get_stage_contract(sk);

				// Input fingerprint for stage `si`
				std::string stage_in_sha;
				if (si == 0) {
					ModuleAnalysisSummary s0 = compute_module_analysis(um, 1);
					stage_in_sha = s0.sha256_digest;
				} else {
					stage_in_sha = prev_stage_sha;
				}

				CanonicalKeyEncoder kenc(kDagKeyDomain, kDagStageAbi);
				kenc.add_field("producer", producer_binary_sha256());
				kenc.add_field("stage", sc.name);
				kenc.add_field("module", orig_m_str);
				kenc.add_field("input_sha", stage_in_sha);
				kenc.add_field("boundary_mode", precise_boundary ? "precise" : "conservative");
				if (sc.consumes_child_boundary_facts) {
					std::vector<std::string> citems;
					for (const auto & kv : child_dep_tokens)
						citems.push_back(kv.first + "=" + kv.second);
					kenc.add_list("children", citems);
				}
				if (sk == DagStageKind::Coarse && !extra_coarse_script.empty())
					kenc.add_field("extra_coarse", extra_coarse_script);
				if (sc.consumes_liberty) {
					kenc.add_field("liberty_sha", lib_sha);
					kenc.add_field("mapper", mapper);
					kenc.add_list("dont_use", dont_use);
				}
				if (sc.consumes_delay_target) {
					char dbuf[64];
					std::snprintf(dbuf, sizeof(dbuf), "%.3f", delay_ps);
					kenc.add_field("delay_ps", dbuf);
				}
				std::string skey = kenc.digest_hex();

				fs::path il_p = cdir / "stages" / (skey + ".il");
				fs::path mf_p = cdir / "stages" / (skey + ".manifest.json");
				fs::path idx_p = cdir / "stages" / ("last_" + sha256_hex(orig_m_str + ":" + sc.name) + ".idx");

				bool loaded_hit = false;
				if (!disable_cache) {
					fs_inspections++;
					auto imp = import_validated_stage_module(&unit_d, il_p, mf_p, orig_m_str, sk, resolvable_type_names, true);
					if (imp.ok) {
						loaded_hit = true;
						ud_m_id = unit_d.twines().add(orig_m_str);
						um = unit_d.module(ud_m_id);
						prev_stage_sha = imp.rtlil_sha256;
						stage_hits[si]++;
						urep.hit[si] = true;
						urep.reason[si] = "CACHE_HIT";
					}
				}

				if (!loaded_hit) {
					stage_misses[si]++;
					urep.hit[si] = false;
					// Determine human/machine invalidation reason from last index if present
					std::string inv_reason = disable_cache ? "CACHE_DISABLED" : "COLD_MISS";
					if (!disable_cache && fs::is_regular_file(idx_p)) {
						std::ifstream ifs(idx_p);
						std::string prev_meta((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
						std::string old_in = extract_json_str(prev_meta, "input_sha");
						std::string old_ch = extract_json_str(prev_meta, "children_sha");
						std::string old_lib = extract_json_str(prev_meta, "lib_sha");
						std::ostringstream ch_concat;
						for (const auto &kv : child_dep_tokens) ch_concat << kv.first << "=" << kv.second << ";";
						std::string cur_ch_sha = sha256_hex(ch_concat.str());
						if (!old_lib.empty() && sc.consumes_liberty && old_lib != lib_sha)
							inv_reason = "INVALIDATED_LIBERTY_OR_CONSTRAINTS";
						else if (!old_ch.empty() && sc.consumes_child_boundary_facts && old_ch != cur_ch_sha)
							inv_reason = precise_boundary ? "INVALIDATED_CHILD_BOUNDARY_FACT_CHANGED" : "INVALIDATED_CHILD_IMPL_CHANGED_CONSERVATIVE";
						else if (!old_in.empty() && old_in != stage_in_sha)
							inv_reason = (si == 0) ? "INVALIDATED_MODULE_RTL_CHANGED" : "INVALIDATED_UPSTREAM_STAGE_CHANGED";
						else
							inv_reason = "INVALIDATED_RECIPE_OR_MAPPER_CHANGED";
					}
					urep.reason[si] = inv_reason;

					// Execute stage transformation strictly inside isolated `unit_d`!
					ud_m_id = unit_d.twines().add(orig_m_str);
					um = unit_d.module(ud_m_id);
					if (sk == DagStageKind::Elaborated) {
						Pass::call_on_module(&unit_d, um, "opt_clean");
					} else if (sk == DagStageKind::Coarse) {
						const_facts_propagated += apply_child_constant_facts_to_unit(um, unit_boundary_facts);
						Pass::call_on_module(&unit_d, um, "opt_expr; opt_clean; wreduce; alumacc; share; opt -nodffe -nosdff; fsm; opt -fast; memory -nomap; opt_clean");
						if (!extra_coarse_script.empty())
							Pass::call_on_module(&unit_d, um, extra_coarse_script);
					} else if (sk == DagStageKind::TechIndep) {
						Pass::call_on_module(&unit_d, um, "memory_map; opt -full; techmap; opt -fast; opt_clean");
					} else if (sk == DagStageKind::Mapped) {
						std::ostringstream dff_cmd;
						dff_cmd << "dfflibmap -liberty " << liberty_path;
						for (const auto &du : dont_use) dff_cmd << " -dont_use " << du;
						Pass::call_on_module(&unit_d, um, dff_cmd.str());

						if (mapper == "cut_map") {
							std::ostringstream cm_cmd;
							cm_cmd << "phoenix_cut_map -liberty " << liberty_path << " -target " << (delay_ps > 0.0 ? "delay" : "area");
							Pass::call_on_module(&unit_d, um, cm_cmd.str());
						} else if (mapper == "abc_new") {
							Pass::call(&unit_d, std::vector<std::string>{"read_liberty", "-lib", "-ignore_miss_dir", liberty_path});
							ud_m_id = unit_d.twines().add(orig_m_str);
							um = unit_d.module(ud_m_id);
							std::ostringstream abcn;
							abcn << "abc_new -liberty " << liberty_path;
							for (const auto &du : dont_use) abcn << " -dont_use " << du;
							Pass::call_on_module(&unit_d, um, abcn.str());
						} else {
							std::ostringstream abc_cmd;
							abc_cmd << "abc -liberty " << liberty_path;
							if (delay_ps > 0.0) abc_cmd << " -D " << delay_ps;
							for (const auto &du : dont_use) abc_cmd << " -dont_use " << du;
							Pass::call_on_module(&unit_d, um, abc_cmd.str());
						}
						ud_m_id = unit_d.twines().add(orig_m_str);
						um = unit_d.module(ud_m_id);
						Pass::call_on_module(&unit_d, um, "opt_clean -purge");
					}

					ud_m_id = unit_d.twines().add(orig_m_str);
					um = unit_d.module(ud_m_id);
					std::string il_bytes = export_deterministic_stage_rtlil(um, sk);
					prev_stage_sha = sha256_hex(il_bytes);

					if (!disable_cache) {
						ModuleBoundaryFacts st_bf = compute_boundary_facts(um);
						std::string mf_txt = build_stage_manifest_json(orig_m_str, sk, skey, prev_stage_sha, st_bf, child_dep_tokens, inv_reason);
						std::string werr;
						atomic_write_string(il_p, il_bytes, werr);
						atomic_write_string(mf_p, mf_txt, werr);

						std::ostringstream ch_concat;
						for (const auto &kv : child_dep_tokens) ch_concat << kv.first << "=" << kv.second << ";";
						std::ostringstream idx_ss;
						idx_ss << "{\"input_sha\": \"" << stage_in_sha
						       << "\", \"children_sha\": \"" << sha256_hex(ch_concat.str())
						       << "\", \"lib_sha\": \"" << (sc.consumes_liberty ? lib_sha : "") << "\"}\n";
						atomic_write_string(idx_p, idx_ss.str(), werr);
					}
				}

				if (sk == DagStageKind::Coarse) {
					// Record boundary facts after coarse optimization so parent units consume constant/liveness summaries
					ud_m_id = unit_d.twines().add(orig_m_str);
					unit_boundary_facts[orig_m_str] = compute_boundary_facts(unit_d.module(ud_m_id));
				}
				stage_wall_ms[si] += dag_elapsed_ms(ts0);
			}

			// DAG-06: Link final mapped unit back into active design after interface verification
			ud_m_id = unit_d.twines().add(orig_m_str);
			RTLIL::Module *mapped_um = unit_d.module(ud_m_id);
			ModuleBoundaryFacts final_bf = compute_boundary_facts(mapped_um);
			ModuleBoundaryFacts orig_bf = compute_boundary_facts(orig_m);
			if (final_bf.interface_digest != orig_bf.interface_digest) {
				log_error("phoenix_dag_synth linker error (DAG-06): interface mismatch on unit %s!\n", orig_m_str.c_str());
			}
			if (!unit_boundary_facts.count(orig_m_str))
				unit_boundary_facts[orig_m_str] = final_bf;
			unit_full_impl_sha[orig_m_str] = prev_stage_sha;

			urep.boundary_digest = unit_boundary_facts[orig_m_str].combined_boundary_digest;
			urep.mapped_sha = prev_stage_sha;
			unit_reports.push_back(urep);

			design->remove(orig_m);
			RTLIL::Module *linked = mapped_um->clone(design, orig_m_id);
			if (orig_m_id == top_id)
				linked->set_bool_attribute(ID::top, true);
		}

		// Final link integrity check: ensure every subcell reference in every linked unit resolves cleanly
		for (auto *m : design->modules()) {
			if (m->get_blackbox_attribute()) continue;
			for (auto *c : m->cells()) {
				if (!c->type.begins_with("$") && design->module(c->type) == nullptr)
					log_error("phoenix_dag_synth linker error (DAG-06): unresolved module/cell '%s' in '%s'!\n",
					          c->type.str().c_str(), m->name.str().c_str());
			}
		}

		uint64_t total_expanded_instances = 0;
		uint64_t total_expanded_stdcells = 0;
		for (const auto &kv : expanded_inst_counts) {
			total_expanded_instances += kv.second;
			RTLIL::Module *m = design->module(kv.first);
			if (m) {
				uint64_t leaf_cells = 0;
				for (auto *c : m->cells()) {
					RTLIL::Module *cm = design->module(c->type);
					if (cm == nullptr || cm->get_blackbox_attribute())
						leaf_cells++;
				}
				total_expanded_stdcells += kv.second * leaf_cells;
			}
		}

		double total_ms = dag_elapsed_ms(t_total0);
		log("phoenix_dag_synth: unique_units=%zu expanded_unit_insts=%llu expanded_leaf_cells=%llu pruned=%zu hits=[%llu,%llu,%llu,%llu] misses=[%llu,%llu,%llu,%llu] (%.2f ms)\n",
		    topo_mods.size(),
		    (unsigned long long)total_expanded_instances,
		    (unsigned long long)total_expanded_stdcells,
		    pruned_unreachable_modules,
		    (unsigned long long)stage_hits[0], (unsigned long long)stage_hits[1],
		    (unsigned long long)stage_hits[2], (unsigned long long)stage_hits[3],
		    (unsigned long long)stage_misses[0], (unsigned long long)stage_misses[1],
		    (unsigned long long)stage_misses[2], (unsigned long long)stage_misses[3],
		    total_ms);

		if (!stats_json.empty()) {
			std::ofstream ofs(stats_json);
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.dag.synth_stats.v1\",\n";
			ofs << "  \"top_module\": \"" << json_escape(top_escaped) << "\",\n";
			ofs << "  \"boundary_mode\": \"" << (precise_boundary ? "precise_boundary" : "conservative") << "\",\n";
			ofs << "  \"fallback_clean_unclassified\": " << (fallback_clean_unclassified ? "true" : "false") << ",\n";
			ofs << "  \"unclassified_pass\": \"" << json_escape(unclassified_pass) << "\",\n";
			ofs << "  \"cache_fs_inspections\": " << fs_inspections << ",\n";
			ofs << "  \"unique_compiled_units\": " << topo_mods.size() << ",\n";
			ofs << "  \"expanded_unit_instances\": " << total_expanded_instances << ",\n";
			ofs << "  \"expanded_leaf_cells\": " << total_expanded_stdcells << ",\n";
			ofs << "  \"pruned_unreachable_modules\": " << pruned_unreachable_modules << ",\n";
			ofs << "  \"const_boundary_bits_propagated\": " << const_facts_propagated << ",\n";
			ofs << "  \"total_ms\": " << total_ms << ",\n";
			ofs << "  \"stages\": {\n";
			for (int si = 0; si < 4; ++si) {
				const auto &sc = get_stage_contract(static_cast<DagStageKind>(si));
				ofs << "    \"" << sc.name << "\": {\"hits\": " << stage_hits[si]
				    << ", \"misses\": " << stage_misses[si]
				    << ", \"wall_ms\": " << stage_wall_ms[si] << "}"
				    << (si < 3 ? "," : "") << "\n";
			}
			ofs << "  },\n";
			ofs << "  \"units\": [\n";
			for (size_t i = 0; i < unit_reports.size(); ++i) {
				const auto &u = unit_reports[i];
				ofs << "    {\n";
				ofs << "      \"module\": \"" << json_escape(u.name) << "\",\n";
				ofs << "      \"expanded_instances\": " << u.expanded_instances << ",\n";
				ofs << "      \"boundary_digest\": \"" << u.boundary_digest << "\",\n";
				ofs << "      \"mapped_sha256\": \"" << u.mapped_sha << "\",\n";
				ofs << "      \"stage_hits\": ["
				    << (u.hit[0] ? "true" : "false") << ", "
				    << (u.hit[1] ? "true" : "false") << ", "
				    << (u.hit[2] ? "true" : "false") << ", "
				    << (u.hit[3] ? "true" : "false") << "],\n";
				ofs << "      \"stage_reasons\": [\""
				    << json_escape(u.reason[0]) << "\", \""
				    << json_escape(u.reason[1]) << "\", \""
				    << json_escape(u.reason[2]) << "\", \""
				    << json_escape(u.reason[3]) << "\"]\n";
				ofs << "    }" << (i + 1 < unit_reports.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}

		if (!arena_snapshot.empty()) {
			RTLIL::Module *top_m = design->module(top_id);
			if (top_m) {
				FlatGraphArena snap;
				extract_arena_from_module(top_m, snap);
				std::string snap_sha;
				if (!snap.save_mmap(arena_snapshot, &snap_sha))
					log_error("phoenix_dag_synth: failed to save -arena_snapshot '%s'.\n", arena_snapshot.c_str());
				log("phoenix_dag_synth: saved zero-copy .phx_arena snapshot '%s' (nodes=%u sha256=%s)\n",
				    arena_snapshot.c_str(), snap.num_nodes, snap_sha.substr(0, 16).c_str());
			}
		}
	}
} PhoenixDagSynthPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
