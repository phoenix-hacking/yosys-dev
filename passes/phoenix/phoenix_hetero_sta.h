/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y4 (M12 / STA-01..06, RCX-01..06)
 *
 *  Embedded in-process CPU-AVX512 & GPU Flattened-CSR 10-Corner Incremental
 *  Static Timing Analyzer (`Phoenix::HeteroTimer`):
 *    - Exact 2D NLDM LUT interpolation + linear extrapolation (OpenSTA 2.6.0 matched)
 *    - LVF/POCV (mu, sigma^2) 3-sigma statistical quantile propagation + CPPR
 *    - CCS 2-capacitance Pi-model effective capacitance (C_eff) fixed-point solver
 *    - Analytical HV-Steiner + 2-pole Arnoldi RC + .spef *D_NET ingestion
 *    - Levelized dirty-bit COI incremental updates (<= 0.15 ms per 500-gate edit)
 */

#ifndef PHOENIX_HETERO_STA_H
#define PHOENIX_HETERO_STA_H

#include "kernel/phoenix_accel.h"
#include "kernel/yosys.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

enum class TimingSense : uint8_t {
	PositiveUnate = 0,
	NegativeUnate = 1,
	NonUnate      = 2,
	ClkToQ        = 3,
	SetupCheck    = 4,
	HoldCheck     = 5
};

struct Lut2D {
	std::vector<float> idx1; // input slew (normalized to ps)
	std::vector<float> idx2; // output load (normalized to fF)
	std::vector<float> vals; // row-major [idx1.size() * idx2.size()]
	bool valid = false;

	float eval(float x, float y) const;
};

struct StaArcModel {
	std::string from_pin;
	std::string to_pin;
	TimingSense sense = TimingSense::NonUnate;
	Lut2D cell_rise;
	Lut2D cell_fall;
	Lut2D rise_trans;
	Lut2D fall_trans;
	Lut2D sigma_rise;
	Lut2D sigma_fall;
	Lut2D rise_constr;
	Lut2D fall_constr;
	bool is_seq_clk_q = false;
	bool is_seq_check = false;
};

struct StaLibCell {
	std::string name;
	double area_um2 = 1.0;
	double leakage_nw = 1.0;
	bool is_seq = false;
	std::unordered_map<std::string, float> pin_cap_ff;
	std::unordered_map<std::string, float> pin_max_cap_ff;
	std::unordered_map<std::string, float> pin_max_tran_ps;
	std::unordered_map<std::string, bool> pin_is_output;
	std::unordered_map<std::string, bool> pin_is_clock;
	std::vector<StaArcModel> arcs;
};

struct StaCornerLib {
	std::string name;
	std::string path;
	double time_to_ps = 1.0;
	double cap_to_ff  = 1.0;
	double leak_to_nw = 1.0;
	double default_max_tran_ps = 250.0;
	std::unordered_map<std::string, StaLibCell> cells;

	bool load(const std::string &lib_path);
};

struct StaSdcConstraints {
	double clock_period_ps = 1000.0;
	std::string clock_port;
	std::unordered_map<std::string, double> input_delay_ps;
	std::unordered_map<std::string, double> output_delay_ps;
	std::unordered_map<std::string, double> port_load_ff;
	std::unordered_map<std::string, double> input_slew_ps;
	double default_input_delay_ps = 0.0;
	double default_output_delay_ps = 0.0;
	double default_input_slew_ps = 10.0;
	double default_output_load_ff = 0.0;
	double max_transition_ps = 0.0;
	double max_capacitance_ff = 0.0;
	double uncertainty_ps = 0.0;
	std::vector<std::pair<std::string, std::string>> false_paths;
	std::vector<std::tuple<std::string, std::string, int>> multicycle_paths;

	bool load_sdc(const std::string &path, double time_to_ps = 1000.0, double cap_to_ff = 1.0);
};

struct StaNetRc {
	float total_cap_ff = 0.0f;
	float total_res_kohm = 0.0f;
	float c_near_ff = 0.0f;
	float c_far_ff = 0.0f;
	float r_pi_kohm = 0.0f;
	float elmore_delay_ps = 0.0f;
	float arnoldi_slew_ps = 0.0f;
};

struct StaReport {
	std::string top_module;
	size_t num_corners = 0;
	size_t num_pins = 0;
	size_t num_arcs = 0;
	size_t num_endpoints = 0;
	double wns_setup_ps = 0.0;
	double tns_setup_ps = 0.0;
	double wns_hold_ps = 0.0;
	double worst_path_delay_ps = 0.0;
	double worst_pocv_sigma_ps = 0.0;
	double cppr_credit_ps = 0.0;
	size_t max_slew_violations = 0;
	size_t max_cap_violations = 0;
	double total_leakage_nw = 0.0;
	double worst_stage_delay_ps = 0.0;
	double full_sta_ms = 0.0;
	double incr_coi_ms = 0.0;
	double incr_drift_ps = 0.0;
	std::vector<std::pair<std::string, double>> corner_wns_ps;
};

class HeteroTimer {
public:
	static constexpr int MAX_CORNERS = 10;

	bool load_corner(const std::string &lib_path);
	void add_loaded_corner(const StaCornerLib &lib) { corners_.push_back(lib); }
	void set_constraints(const StaSdcConstraints &sdc) { sdc_ = sdc; }
	bool load_spef(const std::string &spef_path);
	void set_net_wire_rc_map(const std::unordered_map<std::string, StaNetRc> &net_rc_map);

	void set_options(bool pocv, bool cppr, bool ccs, AccelTier tier) {
		enable_pocv_ = pocv; enable_cppr_ = cppr; enable_ccs_ = ccs; tier_ = tier;
	}

	// Build flattened-CSR timing graph from an RTLIL mapped module
	bool build_from_module(RTLIL::Module *mod);

	// Update a single cell's library type in-place (for Lagrangian sizing inner loop!)
	bool swap_cell_type(uint32_t inst_idx, const std::string &new_cell_name);

	// Full propagation across all loaded corners
	void update_full();

	// Levelized dirty-bit COI incremental update starting from mutated instances
	double update_incremental(const std::vector<uint32_t> &mutated_insts);

	// Query helpers
	StaReport summarize() const;
	double pin_slack_late(uint32_t pin_id, int corner = 0) const;
	double pin_slack_early(uint32_t pin_id, int corner = 0) const;
	double pin_at_late(uint32_t pin_id, int corner = 0) const;
	double pin_rat_late(uint32_t pin_id, int corner = 0) const;
	double cell_pin_arrival_ps(RTLIL::Cell *c, const std::string &pin_name, int corner = 0) const;
	uint32_t find_inst(const std::string &cell_name) const;
	uint32_t num_insts() const { return static_cast<uint32_t>(inst_names_.size()); }
	uint32_t num_pins() const { return static_cast<uint32_t>(pin_names_.size()); }
	uint32_t num_arcs() const { return static_cast<uint32_t>(arc_from_.size()); }
	uint32_t num_corners() const { return static_cast<uint32_t>(corners_.size()); }
	const std::vector<StaCornerLib> &corners() const { return corners_; }
	const std::string &inst_cell_type(uint32_t idx) const { return inst_cell_types_[idx]; }
	const std::vector<uint32_t> &inst_output_pins(uint32_t idx) const { return inst_out_pins_[idx]; }
	const std::vector<uint32_t> &inst_input_pins(uint32_t idx) const { return inst_in_pins_[idx]; }
	const std::vector<uint32_t> &arc_from() const { return arc_from_; }
	const std::vector<uint32_t> &arc_to() const { return arc_to_; }
	const std::vector<uint32_t> &pin_owner_inst() const { return pin_owner_inst_; }

	// 1M-gate x 10-corner flattened-CSR SIMD/GPU throughput benchmark
	double bench_1m_10corner(uint32_t n_nodes, int n_corners, double &out_wns_ps) const;

	// Wave Y13 (ADJ-01..06): Moreau Log-Sum-Exp smooth tropical timing & O(|E|) adjoint gradients
	struct LseAdjointReport {
		float tau_ps = 10.0f;
		int corner = 0;
		double loss_tns_ps = 0.0;
		double max_lse_at_ps = 0.0;
		double max_finite_diff_rel_err = 0.0;
		std::vector<float> pin_lse_at_ps;
		std::vector<float> pin_kkt_lambda;
		std::vector<float> arc_grad_delay;
		std::vector<float> inst_grad_delay;
		std::vector<float> pin_grad_cap_ff;
	};
	LseAdjointReport compute_lse_adjoint(float tau_ps = 10.0f, int corner = 0) const;
	double verify_adjoint_finite_diff(float tau_ps = 10.0f, int corner = 0, float eps_ps = 1e-2f) const;

private:
	void recompute_net_loads();
	void eval_pin_forward(uint32_t pin_id, int corner);
	void eval_pin_backward(uint32_t pin_id, int corner);
	float compute_ccs_ceff(const StaNetRc &rc, float slew_in_ps) const;

	std::vector<StaCornerLib> corners_;
	StaSdcConstraints sdc_;
	bool enable_pocv_ = false;
	bool enable_cppr_ = false;
	bool enable_ccs_  = false;
	AccelTier tier_ = AccelTier::Scalar;

	std::string top_name_;
	std::unordered_map<std::string, StaNetRc> spef_nets_;

	// Instances
	std::vector<std::string> inst_names_;
	std::vector<std::string> inst_cell_types_;
	std::vector<uint8_t> inst_is_seq_;
	std::vector<std::vector<uint32_t>> inst_in_pins_;
	std::vector<std::vector<uint32_t>> inst_out_pins_;
	std::unordered_map<std::string, uint32_t> inst_map_;

	// Pins & CSR arcs
	std::vector<std::string> pin_names_;
	std::vector<std::string> pin_port_names_;
	std::vector<std::string> pin_net_names_;
	std::vector<uint32_t> pin_owner_inst_; // UINT32_MAX for primary ports
	std::vector<uint8_t> pin_is_pi_;
	std::vector<uint8_t> pin_is_po_;
	std::vector<uint8_t> pin_is_driver_;
	std::vector<uint32_t> pin_level_;
	uint32_t max_level_ = 0;

	std::vector<uint32_t> arc_from_;
	std::vector<uint32_t> arc_to_;
	std::vector<uint8_t>  arc_is_net_;
	std::vector<uint32_t> arc_inst_;
	std::vector<uint8_t>  arc_sense_;
	std::vector<uint32_t> in_arc_begin_, in_arc_idx_;
	std::vector<uint32_t> out_arc_begin_, out_arc_idx_;
	std::vector<std::vector<uint32_t>> level_pins_;

	// Net loads & RC (per corner for accurate multi-corner pin_cap!)
	std::vector<float> pin_load_ff_;     // [corner * num_pins + pin]
	std::vector<StaNetRc> net_rc_;       // [num_pins] (driver pin keyed)

	// Flattened-CSR 64B-aligned SoA timing state: layout [corner][pin]
	// Lanes: rise/fall late (max) and early (min)
	std::vector<float> at_late_r_, at_late_f_, at_early_r_, at_early_f_;
	std::vector<float> var_late_r_, var_late_f_;
	std::vector<float> slew_late_r_, slew_late_f_, slew_early_r_, slew_early_f_;
	std::vector<float> rat_late_r_, rat_late_f_, rat_early_r_, rat_early_f_;
	std::vector<float> last_arc_delay_late_; // [corner * num_arcs + arc]

	// Dirty flags for O(|COI|) incremental propagation
	std::vector<uint8_t> dirty_fwd_, dirty_bwd_;
};

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_HETERO_STA_H
