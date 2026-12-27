/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y3: Content-Addressed Persistent RTLIL Mapping Cache (`phoenix_map_cache`)
 *             & Hierarchical Leaf-to-Root Synthesis Engine (`phoenix_hier_synth`)
 *  (LiveHD/LiveSynth Renau IEEE Micro 2020; phoenix-hacking/yosys-dev Roadmap P1 & P2).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <queue>
#include <sstream>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace fs = std::filesystem;

namespace {

double elapsed_ms_since(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string default_cache_dir() {
	const char *env = std::getenv("PHOENIX_YOSYS_CACHE_DIR");
	if (env && env[0] != '\0') return std::string(env);
	return "/tmp/phoenix-yosys-map-cache";
}

bool atomic_write_file(const fs::path &dst, const std::string &content) {
	std::error_code ec;
	fs::create_directories(dst.parent_path(), ec);
	fs::path tmp = dst;
	tmp += stringf(".tmp.%d", static_cast<int>(getpid()));
	{
		std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
		if (!ofs) return false;
		ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
		ofs.flush();
		if (!ofs) return false;
	}
	fs::rename(tmp, dst, ec);
	if (ec) {
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

bool clone_mapped_module_from_cache(RTLIL::Design *design, RTLIL::Module *target_mod, const fs::path &il_path) {
	RTLIL::Design scratch;
	Pass::call(&scratch, std::vector<std::string>{"read_rtlil", il_path.string()});
	std::string mname_str = target_mod->name.str();
	RTLIL::IdString s_mname = scratch.twines().find(mname_str);
	RTLIL::Module *cached_mod = s_mname.empty() ? nullptr : scratch.module(s_mname);
	if (!cached_mod) {
		for (auto *m : scratch.modules()) {
			cached_mod = m;
			break;
		}
	}
	if (!cached_mod) return false;

	// Replace target_mod cleanly in design
	RTLIL::IdString mname = target_mod->name;
	bool was_selected = design->selected_whole_module(mname);
	design->remove(target_mod);
	RTLIL::Module *new_mod = design->addModule(mname);
	cached_mod->cloneInto(new_mod);
	auto &mon = get_or_install_monitor(design);
	mon.attached_modules.insert(new_mod);
	new_mod->monitors.insert(&mon);
	mon.bump_module(new_mod);
	(void)was_selected;
	return true;
}

bool write_module_rtlil_atomic(RTLIL::Module *mod, const fs::path &il_path) {
	RTLIL::Design scratch;
	RTLIL::IdString s_name = scratch.twines().copy_from(mod->twines(), mod->name);
	RTLIL::Module *copy = scratch.addModule(s_name);
	mod->cloneInto(copy);
	std::error_code ec;
	fs::create_directories(il_path.parent_path(), ec);
	fs::path tmp = il_path;
	tmp += stringf(".tmp.%d", static_cast<int>(getpid()));
	Pass::call(&scratch, std::vector<std::string>{"write_rtlil", tmp.string()});
	fs::rename(tmp, il_path, ec);
	if (ec) {
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

std::string build_module_cache_key(const ModuleAnalysisSummary &sum,
                                   const std::string &mod_name,
                                   const std::string &lib_sha256,
                                   const std::vector<std::string> &dont_use_sorted,
                                   double delay_ps,
                                   const std::string &mode_tag) {
	std::ostringstream key_in;
	key_in << "phoenix.mapcache.v1|yosys=" << yosys_version_str
	       << "|mode=" << mode_tag
	       << "|mod=" << mod_name
	       << "|sha=" << sum.sha256_digest
	       << "|bnd=" << sum.boundary_summary
	       << "|lib=" << lib_sha256
	       << "|D=" << delay_ps
	       << "|du=";
	for (const auto &d : dont_use_sorted) key_in << d << ",";
	return sha256_hex(key_in.str());
}

struct CacheOpResult {
	std::string module_name;
	std::string cache_key;
	bool hit = false;
	double elapsed_ms = 0.0;
	size_t cells_after = 0;
};

CacheOpResult map_single_module_cached(RTLIL::Design *design,
                                       RTLIL::Module *mod,
                                       const std::string &liberty_path,
                                       const std::string &lib_sha256,
                                       const std::vector<std::string> &dont_use_sorted,
                                       double delay_ps,
                                       const fs::path &cache_dir,
                                       bool run_egraph,
                                       const dict<RTLIL::IdString, std::string> *child_bounds) {
	auto t0 = std::chrono::steady_clock::now();
	auto &mon = get_or_install_monitor(design);
	auto &tel = get_telemetry(design);

	std::string mod_name = mod->name.str();
	ModuleAnalysisSummary sum = compute_module_analysis(mod, mon.rev_of(mod->name), child_bounds);
	std::string key = build_module_cache_key(sum, mod_name, lib_sha256, dont_use_sorted, delay_ps, run_egraph ? "eg+abc" : "abc");
	fs::path il_path = cache_dir / (key + ".il");
	fs::path meta_path = cache_dir / (key + ".meta.json");

	CacheOpResult res;
	res.module_name = mod->name.str();
	res.cache_key = key;

	if (fs::exists(il_path) && fs::file_size(il_path) > 0) {
		bool integrity_ok = true;
		if (fs::exists(meta_path)) {
			std::ifstream mfs(meta_path);
			std::string mtxt((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
			const std::string tag = "\"il_sha256\":\"";
			auto pos = mtxt.find(tag);
			if (pos != std::string::npos) {
				auto start = pos + tag.size();
				auto end = mtxt.find('"', start);
				if (end != std::string::npos) {
					std::string expected_sha = mtxt.substr(start, end - start);
					std::string actual_sha = sha256_file_hex(il_path.string());
					if (!expected_sha.empty() && actual_sha != expected_sha) {
						log_warning("phoenix_map_cache [%s]: SHA-256 mismatch for %.16s; evicting corrupted entry\n",
						            res.module_name.c_str(), key.c_str());
						std::error_code ec;
						fs::remove(il_path, ec);
						fs::remove(meta_path, ec);
						integrity_ok = false;
					}
				}
			}
		}
		if (integrity_ok && clone_mapped_module_from_cache(design, mod, il_path)) {
			res.hit = true;
			res.elapsed_ms = elapsed_ms_since(t0);
			RTLIL::Module *nm = design->module(sum.name);
			res.cells_after = nm ? nm->cells_.size() : 0;
			tel.map_cache_hits++;
			tel.map_cache_hit_ms += res.elapsed_ms;
			log("phoenix_map_cache [%s]: HIT key=%.16s (%.2f ms, cells=%zu)\n",
			    res.module_name.c_str(), key.c_str(), res.elapsed_ms, res.cells_after);
			return res;
		}
	}

	// Cache miss: isolate target module in a scratch RTLIL::Design so sibling modules are untouched
	RTLIL::Design scratch;
	RTLIL::IdString s_mname = scratch.twines().copy_from(design->twines(), mod->name);
	RTLIL::Module *work = scratch.addModule(s_mname);
	mod->cloneInto(work);

	// Copy blackbox declarations so hierarchy/instantiations remain valid during single-module mapping
	for (auto *m : design->modules()) {
		if (m == mod) continue;
		RTLIL::IdString sm_id = scratch.twines().copy_from(design->twines(), m->name);
		if (m->get_blackbox_attribute() && !scratch.module(sm_id)) {
			RTLIL::Module *bb = scratch.addModule(sm_id);
			m->cloneInto(bb);
		} else if (!scratch.module(sm_id)) {
			// Stub submodule as blackbox interface matching its ports
			bool is_inst = false;
			for (auto *c : mod->cells()) {
				if (c->type == m->name) { is_inst = true; break; }
			}
			if (is_inst) {
				RTLIL::Module *stub = scratch.addModule(sm_id);
				stub->set_bool_attribute(ID::blackbox);
				for (auto *w : m->wires()) {
					if (w->port_input || w->port_output) {
						RTLIL::IdString sw_id = scratch.twines().copy_from(design->twines(), w->name);
						RTLIL::Wire *sw = stub->addWire(sw_id, w->width);
						sw->port_input = w->port_input;
						sw->port_output = w->port_output;
						sw->port_id = w->port_id;
					}
				}
				stub->fixup_ports();
			}
		}
	}

	if (run_egraph)
		Pass::call(&scratch, std::vector<std::string>{"phoenix_egraph_opt", "-mode", "balanced"});

	Pass::call(&scratch, std::vector<std::string>{"opt_expr"});
	Pass::call(&scratch, std::vector<std::string>{"opt_clean"});
	Pass::call(&scratch, std::vector<std::string>{"techmap"});
	Pass::call(&scratch, std::vector<std::string>{"opt", "-fast"});
	Pass::call(&scratch, std::vector<std::string>{"dfflibmap", "-liberty", liberty_path});

	std::vector<std::string> abc_cmd = {"abc", "-liberty", liberty_path};
	if (delay_ps > 0.0) {
		abc_cmd.push_back("-D");
		abc_cmd.push_back(stringf("%.1f", delay_ps));
	}
	for (const auto &du : dont_use_sorted) {
		abc_cmd.push_back("-dont_use");
		abc_cmd.push_back(du);
	}
	Pass::call(&scratch, abc_cmd);
	Pass::call(&scratch, std::vector<std::string>{"opt_clean", "-purge"});

	RTLIL::Module *mapped = scratch.module(s_mname);
	if (!mapped)
		log_error("phoenix_map_cache: mapped module %s vanished!\n", design->twines().str(sum.name).c_str());

	write_module_rtlil_atomic(mapped, il_path);

	// Replace in design
	design->remove(mod);
	RTLIL::Module *dst = design->addModule(sum.name);
	mapped->cloneInto(dst);
	mon.attached_modules.insert(dst);
	dst->monitors.insert(&mon);
	mon.bump_module(dst);

	res.hit = false;
	res.elapsed_ms = elapsed_ms_since(t0);
	res.cells_after = dst->cells_.size();
	tel.map_cache_misses++;
	tel.map_cache_cold_ms += res.elapsed_ms;

	std::string il_sha256 = sha256_file_hex(il_path.string());
	std::ostringstream meta;
	meta << "{\"module\":\"" << json_escape(res.module_name)
	     << "\",\"key\":\"" << key
	     << "\",\"il_sha256\":\"" << il_sha256
	     << "\",\"cold_ms\":" << res.elapsed_ms
	     << ",\"cells\":" << res.cells_after << "}\n";
	atomic_write_file(meta_path, meta.str());

	log("phoenix_map_cache [%s]: MISS key=%.16s (%.2f ms, cells=%zu)\n",
	    res.module_name.c_str(), key.c_str(), res.elapsed_ms, res.cells_after);
	return res;
}

void write_cache_stats_json(const std::string &path, const std::string &schema,
                            const std::vector<CacheOpResult> &ops, double total_ms) {
	if (path.empty()) return;
	size_t hits = 0, misses = 0;
	for (const auto &o : ops) {
		if (o.hit) ++hits;
		else ++misses;
	}
	std::ofstream ofs(path);
	ofs << "{\n";
	ofs << "  \"schema\": \"" << schema << "\",\n";
	ofs << "  \"hits\": " << hits << ",\n";
	ofs << "  \"misses\": " << misses << ",\n";
	ofs << "  \"total_ms\": " << total_ms << ",\n";
	ofs << "  \"modules\": [\n";
	for (size_t i = 0; i < ops.size(); ++i) {
		const auto &o = ops[i];
		ofs << "    {\"module\": \"" << json_escape(o.module_name)
		    << "\", \"key\": \"" << o.cache_key
		    << "\", \"hit\": " << (o.hit ? "true" : "false")
		    << ", \"elapsed_ms\": " << o.elapsed_ms
		    << ", \"cells_after\": " << o.cells_after << "}"
		    << (i + 1 < ops.size() ? "," : "") << "\n";
	}
	ofs << "  ]\n}\n";
}

} // namespace

struct PhoenixMapCachePass : public Pass {
	PhoenixMapCachePass() : Pass("phoenix_map_cache", "Content-addressed persistent RTLIL technology-mapping cache") {}

	void help() override {
		log("\n");
		log("    phoenix_map_cache -liberty <lib> [-D <ps>] [-dont_use <cell>...] [-cache_dir <dir>]\n");
		log("                      [-egraph] [-stats_json <file>]\n");
		log("\n");
		log("Caches mapped RTLIL modules keyed by SHA-256 of canonical module structure, boundary\n");
		log("ports, Liberty file hash, dont_use list, delay target, and Yosys version.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string liberty_path;
		std::string cache_dir = default_cache_dir();
		std::string stats_json;
		std::vector<std::string> dont_use;
		double delay_ps = 0.0;
		bool run_egraph = false;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				liberty_path = args[++argidx];
			} else if (args[argidx] == "-D" && argidx + 1 < args.size()) {
				delay_ps = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-dont_use" && argidx + 1 < args.size()) {
				dont_use.push_back(args[++argidx]);
			} else if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) {
				cache_dir = args[++argidx];
			} else if (args[argidx] == "-egraph") {
				run_egraph = true;
			} else if (args[argidx] == "-stats_json" && argidx + 1 < args.size()) {
				stats_json = args[++argidx];
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, true);

		if (liberty_path.empty())
			log_cmd_error("Missing required -liberty <file> option!\n");
		std::string lib_sha = sha256_file_hex(liberty_path);
		if (lib_sha.empty())
			log_cmd_error("Cannot read liberty file '%s'!\n", liberty_path.c_str());
		std::sort(dont_use.begin(), dont_use.end());
		dont_use.erase(std::unique(dont_use.begin(), dont_use.end()), dont_use.end());

		auto t_all = std::chrono::steady_clock::now();
		std::vector<RTLIL::Module*> targets;
		for (auto *m : design->selected_modules()) {
			if (!m->get_blackbox_attribute())
				targets.push_back(m);
		}
		std::sort(targets.begin(), targets.end(), [](const RTLIL::Module *a, const RTLIL::Module *b) {
			return a->name.str() < b->name.str();
		});

		std::vector<CacheOpResult> ops;
		for (auto *m : targets) {
			// Guard pointer validity across replacements
			RTLIL::IdString mn = m->name;
			RTLIL::Module *cur = design->module(mn);
			if (cur)
				ops.push_back(map_single_module_cached(design, cur, liberty_path, lib_sha, dont_use,
				                                       delay_ps, fs::path(cache_dir), run_egraph, nullptr));
		}
		write_cache_stats_json(stats_json, "phoenix.yosys.map_cache.v1", ops, elapsed_ms_since(t_all));
	}
} PhoenixMapCachePass;

struct PhoenixHierSynthPass : public Pass {
	PhoenixHierSynthPass() : Pass("phoenix_hier_synth", "Hierarchical DAG-ordered incremental cached ASIC synthesis") {}

	void help() override {
		log("\n");
		log("    phoenix_hier_synth -top <top> -liberty <lib> [-D <ps>] [-dont_use <cell>...]\n");
		log("                       [-cache_dir <dir>] [-threads <N>] [-egraph] [-stats_json <file>]\n");
		log("\n");
		log("Builds the module instantiation condensation DAG, performs parallel pre-analysis via\n");
		log("ParallelDispatchThreadPool, propagates leaf-to-root boundary digests, and maps each\n");
		log("module through phoenix_map_cache (with optional phoenix_egraph_opt).\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_name;
		std::string liberty_path;
		std::string cache_dir = default_cache_dir();
		std::string stats_json;
		std::vector<std::string> dont_use;
		double delay_ps = 0.0;
		int threads = 4;
		bool run_egraph = false;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) {
				top_name = args[++argidx];
			} else if (args[argidx] == "-liberty" && argidx + 1 < args.size()) {
				liberty_path = args[++argidx];
			} else if (args[argidx] == "-D" && argidx + 1 < args.size()) {
				delay_ps = std::atof(args[++argidx].c_str());
			} else if (args[argidx] == "-dont_use" && argidx + 1 < args.size()) {
				dont_use.push_back(args[++argidx]);
			} else if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) {
				cache_dir = args[++argidx];
			} else if (args[argidx] == "-threads" && argidx + 1 < args.size()) {
				threads = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-egraph") {
				run_egraph = true;
			} else if (args[argidx] == "-stats_json" && argidx + 1 < args.size()) {
				stats_json = args[++argidx];
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		if (liberty_path.empty())
			log_cmd_error("Missing required -liberty <file> option!\n");
		std::string lib_sha = sha256_file_hex(liberty_path);
		if (lib_sha.empty())
			log_cmd_error("Cannot read liberty file '%s'!\n", liberty_path.c_str());
		std::sort(dont_use.begin(), dont_use.end());
		dont_use.erase(std::unique(dont_use.begin(), dont_use.end()), dont_use.end());

		auto t_all = std::chrono::steady_clock::now();
		// Parallel pre-analysis using ParallelDispatchThreadPool
		refresh_design_analysis(design, threads, false);

		// Build leaf-to-root topological ordering of non-blackbox modules
		std::vector<RTLIL::IdString> mods;
		dict<RTLIL::IdString, pool<RTLIL::IdString>> deps;
		dict<RTLIL::IdString, pool<RTLIL::IdString>> rev_deps;
		dict<RTLIL::IdString, int> rem_deps;

		for (auto *m : design->modules()) {
			if (!m->get_blackbox_attribute()) {
				mods.push_back(m->name);
				deps[m->name];
				rev_deps[m->name];
			}
		}
		pool<RTLIL::IdString> mod_set(mods.begin(), mods.end());
		for (auto mn : mods) {
			RTLIL::Module *m = design->module(mn);
			for (auto *c : m->cells()) {
				if (mod_set.count(c->type) && c->type != mn) {
					deps[mn].insert(c->type);
					rev_deps[c->type].insert(mn);
				}
			}
			rem_deps[mn] = static_cast<int>(deps[mn].size());
		}

		std::sort(mods.begin(), mods.end(), [design](const RTLIL::IdString &a, const RTLIL::IdString &b) {
			return design->twines().str(a) < design->twines().str(b);
		});
		std::queue<RTLIL::IdString> q;
		for (auto mn : mods)
			if (rem_deps[mn] == 0)
				q.push(mn);

		std::vector<RTLIL::IdString> topo_order;
		while (!q.empty()) {
			auto u = q.front();
			q.pop();
			topo_order.push_back(u);
			for (auto parent : rev_deps[u]) {
				if (--rem_deps[parent] == 0)
					q.push(parent);
			}
		}
		// Append any remaining (cycles, if ever) deterministically
		pool<RTLIL::IdString> seen(topo_order.begin(), topo_order.end());
		for (auto mn : mods)
			if (!seen.count(mn))
				topo_order.push_back(mn);

		// Propagate leaf-to-root boundary digests and map through persistent cache
		dict<RTLIL::IdString, std::string> child_bounds;
		std::vector<CacheOpResult> ops;
		for (auto mn : topo_order) {
			RTLIL::Module *m = design->module(mn);
			if (!m) continue;
			auto op = map_single_module_cached(design, m, liberty_path, lib_sha, dont_use,
			                                   delay_ps, fs::path(cache_dir), run_egraph, &child_bounds);
			RTLIL::Module *after = design->module(mn);
			if (after) {
				auto sum_after = compute_module_analysis(after, get_or_install_monitor(design).rev_of(mn));
				child_bounds[mn] = sum_after.boundary_summary;
			}
			ops.push_back(std::move(op));
		}

		if (!top_name.empty()) {
			RTLIL::IdString top_id = design->twines().add(RTLIL::escape_id(top_name));
			if (design->module(top_id))
				log("phoenix_hier_synth: top=%s synthesized %zu modules in %.2f ms.\n",
				    top_name.c_str(), ops.size(), elapsed_ms_since(t_all));
		}
		write_cache_stats_json(stats_json, "phoenix.yosys.hier_synth.v1", ops, elapsed_ms_since(t_all));
	}
} PhoenixHierSynthPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
