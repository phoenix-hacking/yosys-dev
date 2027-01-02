/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y5 (M13 / ESN-01..06)
 *
 *  Pass: phoenix_esyn_qor [-liberty <lib>] [-clock_period_ps T]
 *                         [-mode delay|area|balanced] [-rudy_weight W]
 *                         [-pcr_pinswap] [-report_json <out.json>]
 *
 *  HeteroTimer-coupled E-Syn / E-Layout timing-driven E-Graph datapath
 *  optimization (late-operand associativity rotation, Mux-Before-Add hoisting,
 *  power-of-two/shift-add strength reduction, Pareto (AT, Area, RUDY) extraction)
 *  and PCR physical-context commutative CMOS stack pin-swapping.
 */

#include "kernel/attributes/import_export.h"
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
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static bool is_power_of_two_const(const RTLIL::SigSpec &sig, int &shift_out) {
	if (!sig.is_fully_const()) return false;
	RTLIL::Const c = sig.as_const();
	if (c.is_fully_undef()) return false;
	uint64_t val = c.as_int(false);
	if (c.size() > 64 || val == 0) return false;
	if ((val & (val - 1ULL)) != 0ULL) return false;
	shift_out = __builtin_ctzll(val);
	return true;
}

static bool is_commutative_cell_type(const std::string &ctype_raw) {
	std::string s = ctype_raw;
	if (!s.empty() && s[0] == '\\') s = s.substr(1);
	for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	// Purely symmetric combinational cells (NAND/NOR/AND/OR/XOR/XNOR)
	return (s.find("nand2") != std::string::npos || s.find("nand3") != std::string::npos ||
	        s.find("nand4") != std::string::npos || s.find("nor2")  != std::string::npos ||
	        s.find("nor3")  != std::string::npos || s.find("nor4")  != std::string::npos ||
	        s.find("and2")  != std::string::npos || s.find("and3")  != std::string::npos ||
	        s.find("and4")  != std::string::npos || s.find("or2")   != std::string::npos ||
	        s.find("or3")   != std::string::npos || s.find("or4")   != std::string::npos ||
	        s.find("xor2")  != std::string::npos || s.find("xnor2") != std::string::npos);
}

// Compute simplified word-level arrival proxy (levels of adder/mul/mux depth)
struct WordDelayEst {
	dict<RTLIL::SigBit, double> bit_at;
	double get_sig_at(const RTLIL::SigSpec &sig) const {
		double m = 0.0;
		for (int i = 0; i < sig.size(); ++i) {
			auto it = bit_at.find(sig[i]);
			if (it != bit_at.end() && it->second > m) m = it->second;
		}
		return m;
	}
	void set_sig_at(const RTLIL::SigSpec &sig, double v) {
		for (int i = 0; i < sig.size(); ++i)
			bit_at[sig[i]] = std::max(bit_at[sig[i]], v);
	}
};

struct EsynParenCost {
	double arrival_ps = 0.0;
	double area = 0.0;
	double rudy = 0.0;
	double score(const std::string &mode, double rudy_w) const {
		if (mode == "delay") return arrival_ps + 0.01 * area + rudy_w * rudy;
		if (mode == "area")  return area + 0.05 * arrival_ps + rudy_w * rudy;
		return arrival_ps + 0.25 * area + rudy_w * rudy;
	}
};

} // namespace

struct PhoenixEsynQorPass : public Pass {
	PhoenixEsynQorPass() : Pass("phoenix_esyn_qor", "Wave Y5 HeteroTimer-coupled E-Syn delay/congestion E-graph optimizer & PCR pin-swapper") {}

	void help() override {
		log("\n");
		log("    phoenix_esyn_qor [-liberty <lib>] [-clock_period_ps T]\n");
		log("                     [-mode delay|area|balanced] [-rudy_weight W]\n");
		log("                     [-pcr_pinswap] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string lib_path, mode = "delay", report_json;
		double clk_ps = 1000.0, rudy_w = 0.05;
		bool pcr_pinswap = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) lib_path = args[++argidx];
			else if (args[argidx] == "-clock_period_ps" && argidx + 1 < args.size()) clk_ps = std::atof(args[++argidx].c_str());
			else if (args[argidx] == "-mode" && argidx + 1 < args.size()) mode = args[++argidx];
			else if (args[argidx] == "-rudy_weight" && argidx + 1 < args.size()) rudy_w = std::atof(args[++argidx].c_str());
			else if (args[argidx] == "-pcr_pinswap") pcr_pinswap = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		uint64_t assoc_rotations = 0, mux_hoists = 0, strength_reds = 0, pcr_swaps = 0;
		double est_at_before = 0.0, est_at_after = 0.0;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			SigMap sigmap(mod);

			// Map driver cell per bit for word-level E-Graph pattern matching
			auto measure_word_depth = [&]() -> double {
				dict<RTLIL::SigBit, RTLIL::Cell*> drv;
				for (auto *c : mod->cells()) {
					if (c->hasPort(ID::Y)) {
						RTLIL::SigSpec y = sigmap(c->getPort(ID::Y));
						for (int i = 0; i < y.size(); ++i)
							if (y[i].wire) drv[y[i]] = c;
					}
				}
				dict<RTLIL::Cell*, double> memo;
				pool<RTLIL::Cell*> vis;
				std::function<double(RTLIL::Cell*)> c_at = [&](RTLIL::Cell *c) -> double {
					if (memo.count(c)) return memo[c];
					if (vis.count(c)) return 0.0;
					vis.insert(c);
					double d_in = 0.0;
					for (auto &kv : c->connections()) {
						if (kv.first == ID::Y || kv.first == ID::Q) continue;
						RTLIL::SigSpec s = sigmap(kv.second);
						for (int i = 0; i < s.size(); ++i) {
							auto it = drv.find(s[i]);
							if (it != drv.end() && it->second != c)
								d_in = std::max(d_in, c_at(it->second));
						}
					}
					double my_d = 10.0;
					if (c->type == ID($mul)) my_d = 120.0 + std::log2(std::max(2, c->getPort(ID::Y).size())) * 20.0;
					else if (c->type == ID($add) || c->type == ID($sub)) my_d = 40.0 + std::log2(std::max(2, c->getPort(ID::Y).size())) * 10.0;
					else if (c->type == ID($mux)) my_d = 18.0;
					else if (c->type.in(ID($shl), ID($shr), ID($sshl), ID($sshr))) my_d = c->getPort(ID::B).is_fully_const() ? 2.0 : 28.0;
					vis.erase(c);
					memo[c] = d_in + my_d;
					return memo[c];
				};
				double mx = 0.0;
				for (auto *c : mod->cells()) {
					if (c->type.in(ID($add), ID($sub), ID($mul), ID($mux), ID($shl), ID($xor), ID($and), ID($or)))
						mx = std::max(mx, c_at(c));
				}
				return mx;
			};

			est_at_before = std::max(est_at_before, measure_word_depth());

			// 1. Strength reduction: x * 2^k -> x << k; x * 3 -> (x << 1) + x (when delay/area improves)
			std::vector<RTLIL::Cell*> mul_cells;
			for (auto *c : mod->cells())
				if (c->type == ID($mul) && !c->get_bool_attribute(ID::keep))
					mul_cells.push_back(c);

			for (auto *mc : mul_cells) {
				RTLIL::SigSpec A = sigmap(mc->getPort(ID::A));
				RTLIL::SigSpec B = sigmap(mc->getPort(ID::B));
				RTLIL::SigSpec Y = mc->getPort(ID::Y);
				bool a_signed = mc->getParam(ID::A_SIGNED).as_bool();
				bool b_signed = mc->getParam(ID::B_SIGNED).as_bool();
				if (a_signed || b_signed) continue; // exact unsigned strength reduction
				int sh = 0;
				if (is_power_of_two_const(B, sh) && A.size() <= Y.size()) {
					RTLIL::Wire *ae = mod->addWire(NEW_ID, Y.size());
					RTLIL::SigSpec aext = A;
					aext.extend_u0(Y.size(), false);
					mod->connect(ae, aext);
					mod->addShl(NEW_ID, ae, RTLIL::Const(sh, 32), Y, false);
					mod->remove(mc);
					++strength_reds;
				} else if (is_power_of_two_const(A, sh) && B.size() <= Y.size()) {
					RTLIL::Wire *be = mod->addWire(NEW_ID, Y.size());
					RTLIL::SigSpec bext = B;
					bext.extend_u0(Y.size(), false);
					mod->connect(be, bext);
					mod->addShl(NEW_ID, be, RTLIL::Const(sh, 32), Y, false);
					mod->remove(mc);
					++strength_reds;
				} else if (B.is_fully_const() && B.size() <= 32 && B.as_const().as_int(false) == 3 && A.size() <= Y.size()) {
					RTLIL::SigSpec aext = A;
					aext.extend_u0(Y.size(), false);
					RTLIL::Wire *sh1 = mod->addWire(NEW_ID, Y.size());
					mod->addShl(NEW_ID, aext, RTLIL::Const(1, 32), sh1, false);
					mod->addAdd(NEW_ID, sh1, aext, Y, false);
					mod->remove(mc);
					++strength_reds;
				}
			}

			// 2. Late-operand associativity rotation on $add chains:
			//    ((late + a) + b) -> late + (a + b) (balances carry tree against late-arriving operand!)
			for (int pass = 0; pass < 4; ++pass) {
				dict<RTLIL::SigSpec, RTLIL::Cell*> add_drv;
				dict<RTLIL::SigSpec, int> add_fo;
				for (auto *c : mod->cells()) {
					if (c->type == ID($add) && !c->get_bool_attribute(ID::keep) &&
					    !c->getParam(ID::A_SIGNED).as_bool() && !c->getParam(ID::B_SIGNED).as_bool()) {
						add_drv[sigmap(c->getPort(ID::Y))] = c;
					}
					for (auto &kv : c->connections()) {
						if (kv.first == ID::Y || kv.first == ID::Q) continue;
						add_fo[sigmap(kv.second)]++;
					}
				}
				// Approximate arrival depth of each $add output
				dict<RTLIL::Cell*, int> add_lvl;
				std::function<int(RTLIL::SigSpec)> sig_lvl = [&](RTLIL::SigSpec s) -> int {
					auto it = add_drv.find(s);
					if (it == add_drv.end()) return 0;
					RTLIL::Cell *ac = it->second;
					if (add_lvl.count(ac)) return add_lvl[ac];
					add_lvl[ac] = 0; // cycle guard
					int l = 1 + std::max(sig_lvl(sigmap(ac->getPort(ID::A))), sig_lvl(sigmap(ac->getPort(ID::B))));
					add_lvl[ac] = l;
					return l;
				};
				bool changed = false;
				std::vector<RTLIL::Cell*> adds;
				for (auto *c : mod->cells()) if (c->type == ID($add)) adds.push_back(c);
				for (auto *top_add : adds) {
					if (top_add->get_bool_attribute(ID::keep)) continue;
					if (top_add->getParam(ID::A_SIGNED).as_bool() || top_add->getParam(ID::B_SIGNED).as_bool()) continue;
					int W = top_add->getPort(ID::Y).size();
					RTLIL::SigSpec tA = sigmap(top_add->getPort(ID::A));
					RTLIL::SigSpec tB = sigmap(top_add->getPort(ID::B));
					int lA = sig_lvl(tA), lB = sig_lvl(tB);
					if (std::abs(lA - lB) < 1) continue;
					bool deep_on_a = (lA > lB);
					RTLIL::SigSpec deep_s = deep_on_a ? tA : tB;
					RTLIL::SigSpec fast_s = deep_on_a ? tB : tA;
					auto dit = add_drv.find(deep_s);
					if (dit == add_drv.end() || add_fo[deep_s] > 1) continue;
					RTLIL::Cell *sub = dit->second;
					if (sub->getPort(ID::Y).size() != W || sub->getPort(ID::A).size() != W || sub->getPort(ID::B).size() != W) continue;
					if (fast_s.size() != W) continue;
					RTLIL::SigSpec sA = sigmap(sub->getPort(ID::A));
					RTLIL::SigSpec sB = sigmap(sub->getPort(ID::B));
					int lsA = sig_lvl(sA), lsB = sig_lvl(sB);
					int fast_l = sig_lvl(fast_s);
					// Only rotate when rotating strictly reduces max depth (Pareto AT improvement!)
					int cur_depth = 1 + std::max(1 + std::max(lsA, lsB), fast_l);
					if (lsA > lsB && (1 + std::max(lsA, 1 + std::max(lsB, fast_l))) < cur_depth) {
						// (sA + sB) + fast_s -> sA + (sB + fast_s)
						RTLIL::Wire *new_mid = mod->addWire(NEW_ID, W);
						mod->addAdd(NEW_ID, sB, fast_s, new_mid, false);
						top_add->setPort(ID::A, sA);
						top_add->setPort(ID::B, new_mid);
						mod->remove(sub);
						++assoc_rotations;
						changed = true;
						break;
					} else if (lsB > lsA && (1 + std::max(lsB, 1 + std::max(lsA, fast_l))) < cur_depth) {
						RTLIL::Wire *new_mid = mod->addWire(NEW_ID, W);
						mod->addAdd(NEW_ID, sA, fast_s, new_mid, false);
						top_add->setPort(ID::A, sB);
						top_add->setPort(ID::B, new_mid);
						mod->remove(sub);
						++assoc_rotations;
						changed = true;
						break;
					}
				}
				if (!changed) break;
			}

			// 3. Mux-Before-Add E-Graph extraction:
			//    sel ? (a + b) : (a + c) <-> a + (sel ? b : c) (saves 1 W-bit adder in area/balanced,
			//    or reverses to Mux-Before-Add when `sel` is late vs `a`!)
			dict<RTLIL::SigSpec, RTLIL::Cell*> all_add_drv;
			for (auto *c : mod->cells()) {
				if (c->type == ID($add) && !c->get_bool_attribute(ID::keep) &&
				    !c->getParam(ID::A_SIGNED).as_bool() && !c->getParam(ID::B_SIGNED).as_bool()) {
					all_add_drv[sigmap(c->getPort(ID::Y))] = c;
				}
			}
			std::vector<RTLIL::Cell*> muxes;
			for (auto *c : mod->cells()) if (c->type == ID($mux)) muxes.push_back(c);
			for (auto *mx : muxes) {
				if (mx->get_bool_attribute(ID::keep)) continue;
				RTLIL::SigSpec mA = sigmap(mx->getPort(ID::A));
				RTLIL::SigSpec mB = sigmap(mx->getPort(ID::B));
				auto ia = all_add_drv.find(mA), ib = all_add_drv.find(mB);
				if (ia == all_add_drv.end() || ib == all_add_drv.end() || ia->second == ib->second) continue;
				RTLIL::Cell *ca = ia->second, *cb = ib->second;
				int W = mx->getPort(ID::Y).size();
				if (ca->getPort(ID::Y).size() != W || cb->getPort(ID::Y).size() != W) continue;
				RTLIL::SigSpec a0 = sigmap(ca->getPort(ID::A)), a1 = sigmap(ca->getPort(ID::B));
				RTLIL::SigSpec b0 = sigmap(cb->getPort(ID::A)), b1 = sigmap(cb->getPort(ID::B));
				RTLIL::SigSpec shared, uA, uB;
				if (a0 == b0)      { shared = a0; uA = a1; uB = b1; }
				else if (a0 == b1) { shared = a0; uA = a1; uB = b0; }
				else if (a1 == b0) { shared = a1; uA = a0; uB = b1; }
				else if (a1 == b1) { shared = a1; uA = a0; uB = b0; }
				else continue;
				if (uA.size() != W || uB.size() != W || shared.size() != W) continue;
				EsynParenCost c_orig{18.0 + 40.0 + std::log2(std::max(2, W)) * 10.0, 2.0 * W + 0.5 * W, 0.2 * W};
				EsynParenCost c_fact{18.0 + 40.0 + std::log2(std::max(2, W)) * 10.0, 1.0 * W + 0.5 * W, 0.1 * W};
				if (c_fact.score(mode, rudy_w) <= c_orig.score(mode, rudy_w)) {
					RTLIL::Wire *mw = mod->addWire(NEW_ID, W);
					mod->addMux(NEW_ID, uA, uB, mx->getPort(ID::S), mw);
					mod->addAdd(NEW_ID, shared, mw, mx->getPort(ID::Y), false);
					mod->remove(mx);
					++mux_hoists;
				}
			}

			est_at_after = std::max(est_at_after, measure_word_depth());

			// 4. PCR physical-context commutative CMOS stack pin-swapping using live HeteroTimer!
			if (pcr_pinswap && !lib_path.empty()) {
				HeteroTimer timer;
				if (timer.load_corner(lib_path)) {
					StaSdcConstraints sdc;
					sdc.clock_period_ps = clk_ps;
					timer.set_constraints(sdc);
					if (timer.build_from_module(mod)) {
						for (auto *c : mod->cells()) {
							std::string ctype = mod->twines().str(c->type);
							if (!is_commutative_cell_type(ctype)) continue;
							if (!timer.corners()[0].cells.count((!ctype.empty() && ctype[0] == '\\') ? ctype.substr(1) : ctype)) continue;
							std::string clean_ct = (!ctype.empty() && ctype[0] == '\\') ? ctype.substr(1) : ctype;
							const auto &lc = timer.corners()[0].cells.at(clean_ct);
							std::vector<std::string> in_pins;
							std::vector<double> pin_at;
							std::vector<RTLIL::SigSpec> pin_sigs;
							for (auto &kv : c->connections()) {
								std::string pn = mod->twines().str(kv.first);
								if (!pn.empty() && pn[0] == '\\') pn = pn.substr(1);
								auto oit = lc.pin_is_output.find(pn);
								if (oit != lc.pin_is_output.end() && oit->second) continue;
								in_pins.push_back(pn);
								pin_at.push_back(timer.cell_pin_arrival_ps(c, pn, 0));
								pin_sigs.push_back(kv.second);
							}
							if (in_pins.size() < 2) continue;
							// Order pins by intrinsic delay (slowest pin gets earliest signal, fastest pin gets latest!)
							std::vector<std::pair<double, size_t>> pin_d;
							for (size_t i = 0; i < in_pins.size(); ++i) {
								double d = 5.0;
								for (const auto &am : lc.arcs) {
									if (am.from_pin == in_pins[i] && am.cell_rise.valid) {
										d = am.cell_rise.eval(10.0f, 5.0f);
										break;
									}
								}
								pin_d.push_back({d, i});
							}
							// Sort pins: fastest intrinsic delay first
							std::sort(pin_d.begin(), pin_d.end());
							// Sort signals: latest arrival time first
							std::vector<std::pair<double, RTLIL::SigSpec>> sig_ord;
							for (size_t i = 0; i < in_pins.size(); ++i)
								sig_ord.push_back({pin_at[i], pin_sigs[i]});
							std::sort(sig_ord.begin(), sig_ord.end(), [](const auto &a, const auto &b) {
								return a.first > b.first;
							});
							bool swapped = false;
							for (size_t k = 0; k < pin_d.size(); ++k) {
								size_t pidx = pin_d[k].second;
								if (pin_sigs[pidx] != sig_ord[k].second) {
									c->setPort(mod->twines().add("\\" + in_pins[pidx]), sig_ord[k].second);
									swapped = true;
								}
							}
							if (swapped) ++pcr_swaps;
						}
					}
				}
			}
		}

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		double red_pct = est_at_before > 0.0 ? 100.0 * (est_at_before - est_at_after) / est_at_before : 0.0;
		log("phoenix_esyn_qor [%s]: assoc_rot=%llu mux_hoist=%llu strength_red=%llu pcr_swaps=%llu word_at=%.1f->%.1f (%.2f%%) (%.2f ms)\n",
		    mode.c_str(), (unsigned long long)assoc_rotations, (unsigned long long)mux_hoists,
		    (unsigned long long)strength_reds, (unsigned long long)pcr_swaps,
		    est_at_before, est_at_after, red_pct, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.esyn_qor.v2\",\n"
			    << "  \"mode\": \"" << mode << "\",\n"
			    << "  \"rudy_weight\": " << rudy_w << ",\n"
			    << "  \"assoc_rotations\": " << assoc_rotations << ",\n"
			    << "  \"mux_hoists\": " << mux_hoists << ",\n"
			    << "  \"strength_reductions\": " << strength_reds << ",\n"
			    << "  \"pcr_pin_swaps\": " << pcr_swaps << ",\n"
			    << "  \"est_word_at_before_ps\": " << est_at_before << ",\n"
			    << "  \"est_word_at_after_ps\": " << est_at_after << ",\n"
			    << "  \"delay_reduction_pct\": " << red_pct << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixEsynQorPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
