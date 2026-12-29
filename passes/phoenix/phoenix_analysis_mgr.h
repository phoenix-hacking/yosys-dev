/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y1: Revision-Tracked Analysis Manager & Order-Independent Structural Digests
 *  (LiveHD/LiveSynth Renau IEEE Micro 2020; phoenix-hacking/yosys-dev Roadmap P3).
 */

#ifndef PHOENIX_ANALYSIS_MGR_H
#define PHOENIX_ANALYSIS_MGR_H

#include "kernel/yosys.h"
#include "kernel/sigtools.h"
#include "kernel/threading.h"

#include <cstdint>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

// Self-contained FIPS 180-4 SHA-256 (zero external OpenSSL dependency)
std::string sha256_hex(const std::string &data);
std::string sha256_file_hex(const std::string &path);
bool sha256_kat_selftest(std::string *detail_json = nullptr);
std::string producer_binary_sha256();
std::string abc_binary_sha256(const std::string &override_exe = "");
uint64_t fnv1a64(const std::string &data);
std::string json_escape(const std::string &s);

// CAS-02: Canonical length-delimited big-endian field-tagged encoder with domain/schema separation
class CanonicalKeyEncoder {
public:
	CanonicalKeyEncoder(const std::string &domain, const std::string &schema_version);
	void add_field(const std::string &tag, const std::string &value);
	void add_u64(const std::string &tag, uint64_t value);
	void add_list(const std::string &tag, const std::vector<std::string> &items);
	std::string digest_hex() const;
	const std::string &raw_bytes() const { return buf_; }

private:
	void put_u16_be(uint16_t v);
	void put_u64_be(uint64_t v);
	std::string buf_;
};

struct ModuleAnalysisSummary {
	RTLIL::IdString name;
	uint64_t revision_at_compute = 0;
	uint64_t fnv1a_digest = 0;
	std::string sha256_digest;
	std::string boundary_summary;
	size_t num_wires = 0;
	size_t num_cells = 0;
	size_t num_ports = 0;
	size_t num_ffs = 0;
	size_t max_cone_depth = 0;
	size_t max_fanout = 0;
	std::vector<size_t> fanout_hist; // bins: 0, 1, 2, 3-4, 5-8, 9-16, 17+
	bool valid = false;

	bool same_metrics(const ModuleAnalysisSummary &other) const {
		return fnv1a_digest == other.fnv1a_digest &&
		       sha256_digest == other.sha256_digest &&
		       boundary_summary == other.boundary_summary &&
		       num_wires == other.num_wires &&
		       num_cells == other.num_cells &&
		       num_ports == other.num_ports &&
		       num_ffs == other.num_ffs &&
		       max_cone_depth == other.max_cone_depth &&
		       max_fanout == other.max_fanout &&
		       fanout_hist == other.fanout_hist;
	}
};

struct PhoenixDesignMonitor : public RTLIL::Monitor {
	uint64_t design_revision = 1;
	dict<RTLIL::IdString, uint64_t> module_revision;
	pool<RTLIL::Module*> attached_modules;
	RTLIL::Design *tracked_design = nullptr;

	uint64_t rev_of(RTLIL::IdString mod_name) const {
		auto it = module_revision.find(mod_name);
		return it == module_revision.end() ? 0 : it->second;
	}

	void bump_module(RTLIL::Module *m) {
		++design_revision;
		if (m != nullptr)
			module_revision[m->name] = design_revision;
	}

	void ensure_attached(RTLIL::Design *design);
	void notify_module_add(RTLIL::Module *m) override {
		if (m != nullptr) {
			m->monitors.insert(this);
			attached_modules.insert(m);
		}
		bump_module(m);
	}
	void notify_module_del(RTLIL::Module *m) override {
		if (m != nullptr) {
			attached_modules.erase(m);
			m->monitors.erase(this);
		}
		bump_module(m);
	}
	void notify_connect(RTLIL::Cell *cell, RTLIL::IdString, const RTLIL::SigSpec &, const RTLIL::SigSpec &) override {
		bump_module(cell ? cell->module : nullptr);
	}
	void notify_connect(RTLIL::Module *m, const RTLIL::SigSig &) override {
		bump_module(m);
	}
	void notify_connect(RTLIL::Module *m, const std::vector<RTLIL::SigSig> &) override {
		bump_module(m);
	}
	void notify_blackout(RTLIL::Module *m) override {
		bump_module(m);
	}
	~PhoenixDesignMonitor() override;
};

struct PhoenixAnalysisCache {
	dict<RTLIL::IdString, ModuleAnalysisSummary> summaries;
	uint64_t cache_hits = 0;
	uint64_t cache_misses = 0;
	uint64_t verify_passes = 0;
	uint64_t verify_failures = 0;
};

PhoenixDesignMonitor &get_or_install_monitor(RTLIL::Design *design);
PhoenixAnalysisCache &get_analysis_cache(RTLIL::Design *design);

// Compute fresh order-independent digest + fanout/cone-depth metrics for one module
ModuleAnalysisSummary compute_module_analysis(RTLIL::Module *mod, uint64_t rev,
                                              const dict<RTLIL::IdString, std::string> *child_boundaries = nullptr);

// Populate/refresh summaries for all non-blackbox modules using ParallelDispatchThreadPool
std::vector<ModuleAnalysisSummary> refresh_design_analysis(RTLIL::Design *design, int threads = 0, bool force_recompute = false);

// Helper shared with phoenix_map_cache and phoenix_asic_opt
bool is_ff_cell(const RTLIL::Cell *cell);
bool is_cell_comb_driver(const RTLIL::Cell *cell, RTLIL::IdString port);

// Global telemetry written by Phoenix passes for phoenix_gui_export
struct PhoenixTelemetry {
	uint64_t egraph_nodes_peak = 0;
	uint64_t egraph_classes_peak = 0;
	uint64_t egraph_rewrites_applied = 0;
	double egraph_cost_before = 0.0;
	double egraph_cost_after = 0.0;
	uint64_t map_cache_hits = 0;
	uint64_t map_cache_misses = 0;
	uint64_t map_cache_rejections = 0;
	uint64_t map_cache_bypasses = 0;
	uint64_t mapper_executions = 0;
	uint64_t mapper_skipped = 0;
	uint64_t cache_fs_inspections = 0;
	double map_cache_cold_ms = 0.0;
	double map_cache_hit_ms = 0.0;
	int lr_iters_run = 0;
	uint64_t lr_cells_swapped = 0;
	double lr_wns_before_ps = 0.0;
	double lr_wns_after_ps = 0.0;
	double lr_leakage_before = 0.0;
	double lr_leakage_after = 0.0;
	double etm_temp_c = 25.0;
	double etm_cte_stress_mpa = 0.0;
	double etm_delay_derate = 1.0;
};

PhoenixTelemetry &get_telemetry(RTLIL::Design *design);

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif
