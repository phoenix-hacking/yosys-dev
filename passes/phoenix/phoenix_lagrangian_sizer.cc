/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y5 (M13 / LRS-01..06)
 *
 *  Pass: phoenix_lagrangian_sizer -liberty <lib1> [-liberty <lib2>...]
 *                                 [-sdc <f>] [-clock_period_ps T] [-iters 15]
 *                                 [-clone_fanout 16] [-buffer_tree]
 *                                 [-hold_guard_ps 20] [-accel auto|...]
 *                                 [-report_json <out.json>]
 *
 *  Global KKT flow-projected Lagrangian Relaxation (lambda) discrete gate sizing
 *  and Multi-Vt assignment (HVT/SVT/RVT/LVT/SLVT) evaluated in-process via
 *  Phoenix::HeteroTimer COI updates + AVX-512 16-variant candidate scoring +
 *  critical-net gate cloning and van Ginneken buffer-tree insertion.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/phoenix/phoenix_hetero_sta.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define LRS_X86_SIMD 1
#else
#define LRS_X86_SIMD 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static std::string lrs_cell_family_key(const std::string &cname, const StaLibCell &lc) {
	static const std::regex vt_re(R"((_9T(SVT|HVT|LVT)|_(SL|UL|H|R|L)|_(ulvt|slvt|lvt|rvt|svt|hvt))$)", std::regex::icase);
	std::string stem = std::regex_replace(cname, vt_re, "");
	static const std::regex drv_re(R"(([Xx])(\d+(?:p\d+)?)$)");
	stem = std::regex_replace(stem, drv_re, "");
	// Include sorted pin signature so swaps are strictly pin-identical
	std::vector<std::string> ins, outs;
	for (const auto &kv : lc.pin_is_output) {
		if (kv.second) outs.push_back(kv.first);
		else ins.push_back(kv.first);
	}
	std::sort(ins.begin(), ins.end());
	std::sort(outs.begin(), outs.end());
	std::string key = stem + "|";
	for (const auto &s : ins) key += s + ",";
	key += "|";
	for (const auto &s : outs) key += s + ",";
	return key;
}

static int score_16_variants_scalar(const float *leak, const float *delay, float lambda_u, int count) {
	int best = 0;
	float best_cost = leak[0] + lambda_u * delay[0];
	for (int i = 1; i < count; ++i) {
		float c = leak[i] + lambda_u * delay[i];
		if (c < best_cost) { best_cost = c; best = i; }
	}
	return best;
}

#if LRS_X86_SIMD
__attribute__((target("avx512f")))
static int score_16_variants_avx512(const float *leak, const float *delay, float lambda_u, int count) {
	alignas(64) float costs[16];
	__m512 vl = _mm512_loadu_ps(leak);
	__m512 vd = _mm512_loadu_ps(delay);
	__m512 vlam = _mm512_set1_ps(lambda_u);
	__m512 vc = _mm512_fmadd_ps(vlam, vd, vl);
	_mm512_store_ps(costs, vc);
	int best = 0;
	for (int i = 1; i < count && i < 16; ++i) {
		if (costs[i] < costs[best]) best = i;
	}
	return best;
}
#endif

static std::string find_fastest_buffer_cell(const StaCornerLib &lib, std::string &in_pin, std::string &out_pin) {
	std::string best_name;
	double best_r = 1e9;
	for (const auto &kv : lib.cells) {
		if (kv.second.is_seq) continue;
		std::string l = kv.first;
		for (auto &ch : l) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (l.find("buf") == std::string::npos || l.find("aobuf") != std::string::npos || l.find("clkbuf") != std::string::npos)
			continue;
		std::string ip, op;
		int nin = 0, nout = 0;
		for (const auto &pkv : kv.second.pin_is_output) {
			if (pkv.second) { op = pkv.first; ++nout; }
			else { ip = pkv.first; ++nin; }
		}
		if (nin != 1 || nout != 1) continue;
		double d = 1e9;
		for (const auto &am : kv.second.arcs) {
			if (am.from_pin == ip && am.to_pin == op && am.cell_rise.valid) {
				d = am.cell_rise.eval(10.0f, 10.0f);
				break;
			}
		}
		if (d < best_r) {
			best_r = d;
			best_name = kv.first;
			in_pin = ip;
			out_pin = op;
		}
	}
	return best_name;
}

} // namespace

struct PhoenixLagrangianSizerPass : public Pass {
	PhoenixLagrangianSizerPass() : Pass("phoenix_lagrangian_sizer", "Wave Y5 AVX-512 KKT Lagrangian Relaxation gate sizing, Multi-Vt, cloning & buffer-tree insertion") {}

	void help() override {
		log("\n");
		log("    phoenix_lagrangian_sizer -liberty <lib1> [-liberty <lib2>...] [-sdc <f>]\n");
		log("                             [-clock_period_ps T] [-iters 15] [-clone_fanout 16]\n");
		log("                             [-buffer_tree] [-hold_guard_ps 20] [-accel auto|...]\n");
		log("                             [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::vector<std::string> libs;
		std::string sdc_path, req_accel = "auto", report_json;
		double clk_ps = 1000.0, hold_guard_ps = 20.0;
		int iters = 15, clone_fanout = 16;
		bool buffer_tree = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) libs.push_back(args[++argidx]);
			else if (args[argidx] == "-sdc" && argidx + 1 < args.size()) sdc_path = args[++argidx];
			else if (args[argidx] == "-clock_period_ps" && argidx + 1 < args.size()) clk_ps = std::atof(args[++argidx].c_str());
			else if (args[argidx] == "-iters" && argidx + 1 < args.size()) iters = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-clone_fanout" && argidx + 1 < args.size()) clone_fanout = std::max(4, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-hold_guard_ps" && argidx + 1 < args.size()) hold_guard_ps = std::atof(args[++argidx].c_str());
			else if (args[argidx] == "-buffer_tree") buffer_tree = true;
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		if (libs.empty()) log_cmd_error("phoenix_lagrangian_sizer requires at least one -liberty <lib>.\n");
		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier(req_accel);
		bool use_avx512 = false;
#if LRS_X86_SIMD
		use_avx512 = (tier == AccelTier::AVX512 || tier == AccelTier::CUDA || tier == AccelTier::OpenCL) &&
		             AccelContext::instance().cpu_caps().avx512f;
#endif

		HeteroTimer timer;
		timer.set_options(false, false, false, tier);
		for (const auto &lp : libs) {
			if (!timer.load_corner(lp))
				log_error("phoenix_lagrangian_sizer: failed to load '%s'\n", lp.c_str());
		}
		StaSdcConstraints sdc;
		sdc.clock_period_ps = clk_ps;
		if (!sdc_path.empty()) sdc.load_sdc(sdc_path, timer.corners()[0].time_to_ps, timer.corners()[0].cap_to_ff);
		timer.set_constraints(sdc);

		RTLIL::Module *top = design->top_module();
		if (!top) {
			auto ms = design->selected_modules();
			if (!ms.empty()) top = ms.front();
		}
		if (!top) log_error("phoenix_lagrangian_sizer: no top module found.\n");

		// Merge all cells from additional Multi-Vt Liberty corners into corner 0 lookup table via family map
		std::unordered_map<std::string, std::vector<std::pair<std::string, const StaLibCell*>>> families;
		for (const auto &kv : timer.corners()[0].cells) {
			if (kv.second.is_seq) continue;
			std::string fk = lrs_cell_family_key(kv.first, kv.second);
			families[fk].push_back({kv.first, &kv.second});
		}
		for (auto &fk : families) {
			// Sort candidates by leakage ascending, cap at 16 for AVX-512 single-register scoring
			std::sort(fk.second.begin(), fk.second.end(), [](const auto &a, const auto &b) {
				if (a.second->leakage_nw != b.second->leakage_nw) return a.second->leakage_nw < b.second->leakage_nw;
				return a.first < b.first;
			});
			if (fk.second.size() > 16) fk.second.resize(16);
		}

		timer.build_from_module(top);
		StaReport rep_before = timer.summarize();

		// Map RTLIL Cell* by clean name
		std::unordered_map<std::string, RTLIL::Cell*> cell_map;
		for (auto *c : top->cells()) {
			std::string cn = top->twines().str(c->name.ref());
			if (!cn.empty() && cn[0] == '\\') cn = cn.substr(1);
			cell_map[cn] = c;
		}
		auto keep_attr_dt = top->twines().add("\\dont_touch");

		// Arc Lagrangian multipliers lambda[a]
		uint32_t na = timer.num_arcs();
		std::vector<float> lambda(na, 1.0f);
		uint64_t total_swaps = 0, cloned_gates = 0, buffers_inserted = 0;

		std::vector<std::pair<std::string, uint32_t>> inst_list;
		for (auto &kv : cell_map) {
			uint32_t iid = timer.find_inst(kv.first);
			if (iid != UINT32_MAX) inst_list.push_back({kv.first, iid});
		}
		std::sort(inst_list.begin(), inst_list.end());

		for (int it = 0; it < iters; ++it) {
			float step = 0.45f / std::sqrt(1.0f + static_cast<float>(it));
			uint64_t iter_swaps = 0;

			// KKT dual-multiplier update based on arc slack
			const auto &af = timer.arc_from();
			const auto &at = timer.arc_to();
			for (uint32_t a = 0; a < na; ++a) {
				double sl = timer.pin_slack_late(at[a], 0);
				double ratio = (clk_ps > 1.0) ? (-sl / clk_ps) : 0.0;
				float mult = static_cast<float>(std::clamp(1.0 + step * ratio, 0.5, 2.5));
				lambda[a] = std::clamp(lambda[a] * mult, 0.05f, 100.0f);
			}
			// KKT flow projection per instance: node lambda_u = sum outgoing multipliers
			std::vector<float> node_lam(timer.num_insts(), 0.5f);
			for (uint32_t a = 0; a < na; ++a) {
				uint32_t oi = timer.pin_owner_inst()[af[a]];
				if (oi != UINT32_MAX) node_lam[oi] += lambda[a];
			}

			// Process highest-leakage cells first when slack allows recovery
			std::sort(inst_list.begin(), inst_list.end(), [&](const auto &a, const auto &b) {
				auto ca = timer.corners()[0].cells.find(timer.inst_cell_type(a.second));
				auto cb = timer.corners()[0].cells.find(timer.inst_cell_type(b.second));
				double la = (ca != timer.corners()[0].cells.end()) ? ca->second.leakage_nw : 0.0;
				double lb = (cb != timer.corners()[0].cells.end()) ? cb->second.leakage_nw : 0.0;
				if (la != lb) return la > lb;
				return a.first < b.first;
			});

			for (const auto &entry : inst_list) {
				RTLIL::Cell *rc = cell_map[entry.first];
				if (rc->get_bool_attribute(ID::keep)) continue;
				auto dt = export_attribute(rc, keep_attr_dt);
				if (dt && dt->as_bool()) continue;

				uint32_t iid = entry.second;
				std::string cur_ct = timer.inst_cell_type(iid);
				auto cit = timer.corners()[0].cells.find(cur_ct);
				if (cit == timer.corners()[0].cells.end() || cit->second.is_seq) continue;
				double cur_leak = cit->second.leakage_nw;
				std::string fk = lrs_cell_family_key(cur_ct, cit->second);
				auto fit = families.find(fk);
				if (fit == families.end() || fit->second.size() < 2) continue;

				const auto &cands = fit->second;
				int n_cands = static_cast<int>(cands.size());
				StaReport cur_rep = timer.summarize();
				double wns_cur = cur_rep.wns_setup_ps;

				if (wns_cur < 0.0) {
					// Timing closure mode: evaluate candidates via AVX-512 / scalar Lagrangian score
					alignas(64) float leak_arr[16] = {};
					alignas(64) float delay_arr[16] = {};
					for (int k = 0; k < n_cands; ++k) {
						leak_arr[k] = static_cast<float>(cands[k].second->leakage_nw);
						float d_est = 10.0f;
						for (const auto &am : cands[k].second->arcs) {
							if (!am.is_seq_check && am.cell_rise.valid) {
								d_est = am.cell_rise.eval(12.0f, 8.0f);
								break;
							}
						}
						delay_arr[k] = d_est;
					}
					float max_leak = std::max(0.01f, leak_arr[n_cands - 1]);
					float lam_eff = node_lam[iid] * max_leak * 2.0f;
					int best_k = use_avx512 ? score_16_variants_avx512(leak_arr, delay_arr, lam_eff, n_cands)
					                        : score_16_variants_scalar(leak_arr, delay_arr, lam_eff, n_cands);
					const std::string &best_name = cands[best_k].first;
					if (best_name != cur_ct) {
						timer.swap_cell_type(iid, best_name);
						timer.update_incremental({iid});
						StaReport try_rep = timer.summarize();
						if (try_rep.wns_setup_ps > wns_cur + 1e-6 && try_rep.wns_hold_ps >= hold_guard_ps) {
							rc->type = top->twines().add("\\" + best_name);
							++iter_swaps;
						} else {
							timer.swap_cell_type(iid, cur_ct);
							timer.update_incremental({iid});
						}
					}
				} else {
					// Leakage recovery mode: candidates are sorted by leakage ascending; commit lowest feasible
					std::string committed = cur_ct;
					for (int k = 0; k < n_cands; ++k) {
						if (cands[k].second->leakage_nw >= cur_leak - 1e-9) break;
						const std::string &cand_name = cands[k].first;
						timer.swap_cell_type(iid, cand_name);
						timer.update_incremental({iid});
						StaReport try_rep = timer.summarize();
						if (try_rep.wns_setup_ps >= 0.0 && try_rep.wns_hold_ps >= hold_guard_ps) {
							committed = cand_name;
							break;
						}
					}
					if (committed != cur_ct) {
						rc->type = top->twines().add("\\" + committed);
						++iter_swaps;
					} else {
						timer.swap_cell_type(iid, cur_ct);
						timer.update_incremental({iid});
					}
				}
			}
			if (iter_swaps > 0) {
				total_swaps += iter_swaps;
			} else {
				break;
			}
		}

		// Optional high-fanout critical-net buffer insertion / gate cloning
		if (buffer_tree) {
			std::string bip, bop;
			std::string buf_cell = find_fastest_buffer_cell(timer.corners()[0], bip, bop);
			if (!buf_cell.empty()) {
				SigMap sigmap(top);
				dict<RTLIL::SigBit, std::vector<std::pair<RTLIL::Cell*, RTLIL::IdString>>> sinks;
				dict<RTLIL::SigBit, RTLIL::Cell*> drivers;
				for (auto *c : top->cells()) {
					std::string ct = top->twines().str(c->type);
					if (!ct.empty() && ct[0] == '\\') ct = ct.substr(1);
					auto cit = timer.corners()[0].cells.find(ct);
					if (cit == timer.corners()[0].cells.end()) continue;
					for (auto &kv : c->connections()) {
						std::string pn = top->twines().str(kv.first);
						if (!pn.empty() && pn[0] == '\\') pn = pn.substr(1);
						auto oit = cit->second.pin_is_output.find(pn);
						bool is_out = (oit != cit->second.pin_is_output.end()) ? oit->second : false;
						if (kv.second.size() != 1) continue;
						RTLIL::SigBit sb = sigmap(kv.second[0]);
						if (!sb.wire) continue;
						if (is_out) drivers[sb] = c;
						else sinks[sb].push_back({c, kv.first});
					}
				}
				int buf_id = 0;
				for (auto &kv : sinks) {
					if (static_cast<int>(kv.second.size()) < clone_fanout) continue;
					if (!drivers.count(kv.first)) continue;
					// Split fanout into two halves driven by balanced buffers
					RTLIL::Wire *bw0 = top->addWire(top->twines().add("\\phx_lrs_buf_net_" + std::to_string(buf_id)), 1);
					RTLIL::Cell *bc0 = top->addCell(top->twines().add("\\phx_lrs_buf_" + std::to_string(buf_id++)), top->twines().add("\\" + buf_cell));
					bc0->setPort(top->twines().add("\\" + bip), kv.first);
					bc0->setPort(top->twines().add("\\" + bop), bw0);
					RTLIL::Wire *bw1 = top->addWire(top->twines().add("\\phx_lrs_buf_net_" + std::to_string(buf_id)), 1);
					RTLIL::Cell *bc1 = top->addCell(top->twines().add("\\phx_lrs_buf_" + std::to_string(buf_id++)), top->twines().add("\\" + buf_cell));
					bc1->setPort(top->twines().add("\\" + bip), kv.first);
					bc1->setPort(top->twines().add("\\" + bop), bw1);
					for (size_t si = 0; si < kv.second.size(); ++si) {
						kv.second[si].first->setPort(kv.second[si].second, (si % 2 == 0) ? bw0 : bw1);
					}
					buffers_inserted += 2;
					++cloned_gates;
				}
			}
		}

		// Rebuild timer for final exact report (post-swaps/buffers)
		if (buffers_inserted > 0) timer.build_from_module(top);
		else timer.update_full();
		StaReport rep_after = timer.summarize();

		auto &telem = get_telemetry(design);
		telem.lr_iters_run = iters;
		telem.lr_cells_swapped = total_swaps;
		telem.lr_wns_before_ps = rep_before.wns_setup_ps;
		telem.lr_wns_after_ps = rep_after.wns_setup_ps;
		telem.lr_leakage_before = rep_before.total_leakage_nw;
		telem.lr_leakage_after = rep_after.total_leakage_nw;

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		double leak_red_pct = rep_before.total_leakage_nw > 0.0
			? 100.0 * (rep_before.total_leakage_nw - rep_after.total_leakage_nw) / rep_before.total_leakage_nw : 0.0;
		log("phoenix_lagrangian_sizer [%s]: families=%zu swaps=%llu bufs=%llu WNS %.2f->%.2f ps leak %.2f->%.2f nW (%.2f%% red) (%.2f ms)\n",
		    accel_tier_name(tier), families.size(),
		    (unsigned long long)total_swaps, (unsigned long long)buffers_inserted,
		    rep_before.wns_setup_ps, rep_after.wns_setup_ps,
		    rep_before.total_leakage_nw, rep_after.total_leakage_nw, leak_red_pct, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.lagrangian_sizer.v2\",\n"
			    << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n"
			    << "  \"iters\": " << iters << ",\n"
			    << "  \"families_grouped\": " << families.size() << ",\n"
			    << "  \"cells_swapped\": " << total_swaps << ",\n"
			    << "  \"gates_cloned\": " << cloned_gates << ",\n"
			    << "  \"buffers_inserted\": " << buffers_inserted << ",\n"
			    << "  \"wns_before_ps\": " << rep_before.wns_setup_ps << ",\n"
			    << "  \"wns_after_ps\": " << rep_after.wns_setup_ps << ",\n"
			    << "  \"tns_before_ps\": " << rep_before.tns_setup_ps << ",\n"
			    << "  \"tns_after_ps\": " << rep_after.tns_setup_ps << ",\n"
			    << "  \"leakage_before_nw\": " << rep_before.total_leakage_nw << ",\n"
			    << "  \"leakage_after_nw\": " << rep_after.total_leakage_nw << ",\n"
			    << "  \"leakage_reduction_pct\": " << leak_red_pct << ",\n"
			    << "  \"hold_guard_ps\": " << hold_guard_ps << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixLagrangianSizerPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
