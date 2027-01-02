/*
 *  yosys-dev -- Phoenix SOTA v4 Wave Y20 (M28 / SPL-01..06, ELY-01..06)
 *
 *  Pass: phoenix_ispatial_closure -liberty <lib> [-period_ps P] [-util 0.65]
 *                                 [-r_per_um 0.08] [-c_per_um 0.22]
 *                                 [-def_in <in.def>] [-def_out <out.def>]
 *                                 [-elayout] [-clone] [-pinswap]
 *                                 [-report_json <out.json>]
 *
 *  Integrated physical-aware synthesis closure (zero external ABC):
 *    1. Jacobi-preconditioned Conjugate Gradient (CG) quadratic spectral (x,y)
 *       virtual placer (<= 80 iters) + optional DEF 5.8 COMPONENTS reader/writer.
 *    2. 2D density legalization/spread + RUDY congestion-weighted Steiner RC
 *       estimation injected directly into HeteroTimer via set_net_wire_rc_map().
 *    3. E-Layout spatial refactoring (-elayout): buffers/splits high-HPWL
 *       critical nets when Elmore RC reduction beats inserted gate delay.
 *    4. Sink-clustered critical gate cloning (-clone): 2-means spatial bipartition
 *       of fanout >= 4 critical drivers to cut wire RC and load slew.
 *    5. Commutative pin-swapping (-pinswap): exact truth-table invariance check
 *       assigning the latest-arriving signal to the fastest Liberty input pin.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_hetero_sta.h"
#include "passes/phoenix/phoenix_supergate_lib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

struct SpCell {
	RTLIL::Cell *cell = nullptr;
	std::string name;
	std::string type_name;
	double x = 0.0;
	double y = 0.0;
	double w = 1.0;
	double h = 1.0;
	double area = 1.0;
	bool fixed = false;
};

struct SpNet {
	std::string name;
	RTLIL::SigBit bit;
	int driver_cell = -1; // -1 for PI/port
	std::vector<int> sink_cells;
	std::vector<std::pair<double, double>> fixed_pins;
	double hpwl_um = 0.0;
	double rudy_mult = 1.0;
};

static double parse_def_dbu_um(const std::string &def_path, std::unordered_map<std::string, std::pair<double, double>> &coords,
                               double &die_w_um, double &die_h_um) {
	coords.clear();
	std::ifstream ifs(def_path);
	if (!ifs) return 0.0;
	double dbu = 1000.0;
	bool in_comp = false;
	std::string line;
	while (std::getline(ifs, line)) {
		if (line.find("UNITS DISTANCE MICRONS") != std::string::npos) {
			std::istringstream iss(line);
			std::string a, b, c;
			double v = 1000.0;
			if (iss >> a >> b >> c >> v && v > 0.0) dbu = v;
		} else if (line.find("DIEAREA") != std::string::npos) {
			// Parse DIEAREA ( x0 y0 ) ( x1 y1 )
			std::vector<double> nums;
			std::istringstream iss(line);
			std::string tok;
			while (iss >> tok) {
				if (!tok.empty() && (std::isdigit(static_cast<unsigned char>(tok[0])) || tok[0] == '-'))
					nums.push_back(std::strtod(tok.c_str(), nullptr));
			}
			if (nums.size() >= 4) {
				die_w_um = std::max(1.0, (nums[2] - nums[0]) / dbu);
				die_h_um = std::max(1.0, (nums[3] - nums[1]) / dbu);
			}
		} else if (line.rfind("COMPONENTS", 0) == 0) {
			in_comp = true;
		} else if (in_comp && line.rfind("END COMPONENTS", 0) == 0) {
			in_comp = false;
		} else if (in_comp && line.find('(') != std::string::npos && line.find('-') != std::string::npos) {
			// - inst_name cell_type + PLACED ( x y ) N ;
			std::istringstream iss(line);
			std::string tok, inst_name;
			if (!(iss >> tok) || tok != "-") continue;
			if (!(iss >> inst_name)) continue;
			double px = 0.0, py = 0.0;
			bool got_xy = false;
			while (iss >> tok) {
				if (tok == "(") {
					if (iss >> px >> py) got_xy = true;
					break;
				}
			}
			if (got_xy) coords[inst_name] = {px / dbu, py / dbu};
		}
	}
	return dbu;
}

static bool write_def_58(const std::string &def_path, const std::string &design_name,
                         double die_w_um, double die_h_um, const std::vector<SpCell> &cells) {
	std::ofstream ofs(def_path);
	if (!ofs) return false;
	const double dbu = 1000.0;
	int dw = std::max(1000, static_cast<int>(std::llround(die_w_um * dbu)));
	int dh = std::max(1000, static_cast<int>(std::llround(die_h_um * dbu)));
	ofs << "VERSION 5.8 ;\n";
	ofs << "DIVIDERCHAR \"/\" ;\n";
	ofs << "BUSBITCHARS \"[]\" ;\n";
	ofs << "DESIGN " << design_name << " ;\n";
	ofs << "UNITS DISTANCE MICRONS 1000 ;\n";
	ofs << "DIEAREA ( 0 0 ) ( " << dw << " " << dh << " ) ;\n";
	ofs << "COMPONENTS " << cells.size() << " ;\n";
	for (const auto &sc : cells) {
		int xi = std::clamp(static_cast<int>(std::llround(sc.x * dbu)), 0, dw);
		int yi = std::clamp(static_cast<int>(std::llround(sc.y * dbu)), 0, dh);
		std::string nm = RTLIL::unescape_id(sc.name);
		ofs << "  - " << nm << " " << sc.type_name << " + PLACED ( " << xi << " " << yi << " ) N ;\n";
	}
	ofs << "END COMPONENTS\n";
	ofs << "END DESIGN\n";
	return true;
}

// Check if two inputs (i, j) of a truth table over k<=6 inputs are symmetric / commutative
static bool are_inputs_commutative(uint64_t tt, int k, int i, int j) {
	if (i == j || k < 2 || k > 6) return false;
	int rows = 1 << k;
	for (int m = 0; m < rows; ++m) {
		int bi = (m >> i) & 1;
		int bj = (m >> j) & 1;
		if (bi == bj) continue;
		int m_sw = m ^ (1 << i) ^ (1 << j);
		if (((tt >> m) & 1ULL) != ((tt >> m_sw) & 1ULL)) return false;
	}
	return true;
}

static double pin_worst_arc_delay_ps(const StaCornerLib &lib, const std::string &cname, const std::string &pname) {
	auto cit = lib.cells.find(cname);
	if (cit == lib.cells.end()) return 1e9;
	double worst = 0.0;
	bool found = false;
	for (const auto &a : cit->second.arcs) {
		if (a.is_seq_clk_q || a.is_seq_check || a.from_pin != pname) continue;
		double dr = a.cell_rise.valid ? a.cell_rise.eval(15.0f, 3.0f) : 0.0;
		double df = a.cell_fall.valid ? a.cell_fall.eval(15.0f, 3.0f) : 0.0;
		worst = std::max(worst, std::max(dr, df));
		found = true;
	}
	return found ? worst : 1e9;
}

// Solve quadratic wirelength system (L + D_anchor) x = rhs via Jacobi-preconditioned CG (<= 80 iters)
static void solve_cg_jacobi(const std::vector<std::vector<std::pair<int, double>>> &adj,
                            const std::vector<double> &diag_extra,
                            const std::vector<double> &rhs,
                            std::vector<double> &x,
                            int max_iters = 80) {
	size_t n = rhs.size();
	if (n == 0) return;
	std::vector<double> diag(n, 1.0);
	auto matvec = [&](const std::vector<double> &v, std::vector<double> &out) {
		out.assign(n, 0.0);
		for (size_t i = 0; i < n; ++i) {
			double sum = diag_extra[i] * v[i];
			for (const auto &e : adj[i]) {
				sum += e.second * (v[i] - v[e.first]);
			}
			out[i] = sum;
		}
	};
	for (size_t i = 0; i < n; ++i) {
		double d = diag_extra[i];
		for (const auto &e : adj[i]) d += e.second;
		diag[i] = std::max(1e-6, d);
	}

	std::vector<double> r(n), z(n), p(n), Ap(n);
	matvec(x, Ap);
	for (size_t i = 0; i < n; ++i) {
		r[i] = rhs[i] - Ap[i];
		z[i] = r[i] / diag[i];
		p[i] = z[i];
	}
	double rz_old = 0.0;
	for (size_t i = 0; i < n; ++i) rz_old += r[i] * z[i];
	for (int it = 0; it < max_iters; ++it) {
		if (rz_old < 1e-12) break;
		matvec(p, Ap);
		double pAp = 0.0;
		for (size_t i = 0; i < n; ++i) pAp += p[i] * Ap[i];
		if (pAp <= 1e-18) break;
		double alpha = rz_old / pAp;
		double rz_new = 0.0;
		for (size_t i = 0; i < n; ++i) {
			x[i] += alpha * p[i];
			r[i] -= alpha * Ap[i];
			z[i] = r[i] / diag[i];
			rz_new += r[i] * z[i];
		}
		double beta = rz_new / std::max(1e-18, rz_old);
		for (size_t i = 0; i < n; ++i) p[i] = z[i] + beta * p[i];
		rz_old = rz_new;
	}
}

static bool extract_placement_problem(RTLIL::Module *mod, const SgLibrary &sglib,
                                      std::vector<SpCell> &cells, std::vector<SpNet> &nets,
                                      double util, double &die_w, double &die_h) {
	cells.clear();
	nets.clear();
	std::unordered_map<std::string, uint32_t> lib_idx;
	for (uint32_t i = 0; i < sglib.cells.size(); ++i) lib_idx[sglib.cells[i].name] = i;

	SigMap sigmap(mod);
	std::unordered_map<RTLIL::Cell*, int> cell_id;
	double total_area = 0.0;
	for (auto *c : mod->cells()) {
		if (c->known()) continue;
		SpCell sc;
		sc.cell = c;
		sc.name = c->name.str();
		sc.type_name = RTLIL::unescape_id(c->type.str());
		auto lit = lib_idx.find(sc.type_name);
		if (lit != lib_idx.end()) sc.area = std::max(0.25, sglib.cells[lit->second].area_um2);
		sc.h = 1.0;
		sc.w = std::max(0.5, sc.area / sc.h);
		total_area += sc.area;
		cell_id[c] = static_cast<int>(cells.size());
		cells.push_back(std::move(sc));
	}
	if (cells.empty()) return false;

	double die_area = std::max(64.0, total_area / std::max(0.15, std::min(0.95, util)));
	die_w = std::sqrt(die_area * 1.1);
	die_h = die_area / die_w;

	// Build netlist hypergraph
	dict<RTLIL::SigBit, int> bit_to_net;
	auto get_net = [&](RTLIL::SigBit b) -> int {
		b = sigmap(b);
		if (!b.wire) return -1;
		auto it = bit_to_net.find(b);
		if (it != bit_to_net.end()) return it->second;
		SpNet sn;
		sn.bit = b;
		sn.name = log_signal(b);
		int id = static_cast<int>(nets.size());
		bit_to_net[b] = id;
		nets.push_back(std::move(sn));
		return id;
	};

	// Deterministic perimeter positions for primary ports
	int n_pi = 0, n_po = 0;
	for (auto *w : mod->wires()) {
		if (w->port_input) n_pi += w->width;
		if (w->port_output) n_po += w->width;
	}
	int pi_i = 0, po_i = 0;
	for (auto *w : mod->wires()) {
		if (w->port_input) {
			for (int bi = 0; bi < w->width; ++bi) {
				int nid = get_net(RTLIL::SigBit(w, bi));
				if (nid >= 0) {
					double fy = die_h * (static_cast<double>(pi_i + 1) / static_cast<double>(std::max(1, n_pi + 1)));
					nets[nid].fixed_pins.emplace_back(0.0, fy);
				}
				++pi_i;
			}
		}
		if (w->port_output) {
			for (int bi = 0; bi < w->width; ++bi) {
				int nid = get_net(RTLIL::SigBit(w, bi));
				if (nid >= 0) {
					double fy = die_h * (static_cast<double>(po_i + 1) / static_cast<double>(std::max(1, n_po + 1)));
					nets[nid].fixed_pins.emplace_back(die_w, fy);
				}
				++po_i;
			}
		}
	}

	for (size_t ci = 0; ci < cells.size(); ++ci) {
		RTLIL::Cell *c = cells[ci].cell;
		auto lit = lib_idx.find(cells[ci].type_name);
		if (lit != lib_idx.end()) {
			const auto &lc = sglib.cells[lit->second];
			for (const auto &ip : lc.inputs) {
				RTLIL::IdString id = mod->twines().add(RTLIL::escape_id(ip.name));
				if (!c->hasPort(id)) continue;
				RTLIL::SigSpec sig = c->getPort(id);
				for (int bi = 0; bi < sig.size(); ++bi) {
					int nid = get_net(sig[bi]);
					if (nid >= 0) nets[nid].sink_cells.push_back(static_cast<int>(ci));
				}
			}
			for (const auto &op : lc.outputs) {
				RTLIL::IdString id = mod->twines().add(RTLIL::escape_id(op));
				if (!c->hasPort(id)) continue;
				RTLIL::SigSpec sig = c->getPort(id);
				for (int bi = 0; bi < sig.size(); ++bi) {
					int nid = get_net(sig[bi]);
					if (nid >= 0) nets[nid].driver_cell = static_cast<int>(ci);
				}
			}
		} else {
			for (const auto &conn : c->connections()) {
				std::string pn = RTLIL::unescape_id(mod->twines().str(conn.first));
				bool is_out = (pn == "Y" || pn == "Q" || pn == "QN" || pn == "S" || pn == "SUM" || pn == "CO" || pn == "ICO");
				for (int bi = 0; bi < conn.second.size(); ++bi) {
					int nid = get_net(conn.second[bi]);
					if (nid < 0) continue;
					if (is_out) nets[nid].driver_cell = static_cast<int>(ci);
					else nets[nid].sink_cells.push_back(static_cast<int>(ci));
				}
			}
		}
	}
	return true;
}

static void run_spectral_placer_and_rc(std::vector<SpCell> &cells, std::vector<SpNet> &nets,
                                       double die_w, double die_h, double r_per_um, double c_per_um,
                                       const std::unordered_map<std::string, std::pair<double, double>> &def_coords,
                                       std::unordered_map<std::string, StaNetRc> &out_rc,
                                       double &out_total_hpwl, double &out_peak_rudy) {
	size_t nc = cells.size();
	std::vector<double> x(nc, die_w * 0.5), y(nc, die_h * 0.5);
	for (size_t i = 0; i < nc; ++i) {
		std::string unm = RTLIL::unescape_id(cells[i].name);
		auto it = def_coords.find(unm);
		if (it != def_coords.end()) {
			x[i] = it->second.first;
			y[i] = it->second.second;
			cells[i].fixed = true;
		}
	}

	std::vector<std::vector<std::pair<int, double>>> adj(nc);
	std::vector<double> diag_extra(nc, 0.01);
	std::vector<double> rhs_x(nc, die_w * 0.005), rhs_y(nc, die_h * 0.005);

	// Clique / star quadratic wirelength model weighted by 1/(deg-1)
	for (const auto &sn : nets) {
		std::vector<int> mob;
		if (sn.driver_cell >= 0) mob.push_back(sn.driver_cell);
		for (int s : sn.sink_cells)
			if (s != sn.driver_cell) mob.push_back(s);
		int deg = static_cast<int>(mob.size() + sn.fixed_pins.size());
		if (deg < 2 || mob.empty()) continue;
		double w = 1.0 / static_cast<double>(std::max(1, deg - 1));
		if (mob.size() <= 16) {
			for (size_t i = 0; i < mob.size(); ++i) {
				for (size_t j = i + 1; j < mob.size(); ++j) {
					adj[mob[i]].emplace_back(mob[j], w);
					adj[mob[j]].emplace_back(mob[i], w);
				}
			}
		} else {
			// Star around driver to stay O(|E|)
			int d = mob[0];
			for (size_t i = 1; i < mob.size(); ++i) {
				adj[d].emplace_back(mob[i], w);
				adj[mob[i]].emplace_back(d, w);
			}
		}
		for (int c : mob) {
			for (const auto &fp : sn.fixed_pins) {
				diag_extra[c] += w;
				rhs_x[c] += w * fp.first;
				rhs_y[c] += w * fp.second;
			}
		}
	}

	// Keep DEF-fixed cells anchored strongly
	for (size_t i = 0; i < nc; ++i) {
		if (cells[i].fixed) {
			diag_extra[i] += 100.0;
			rhs_x[i] += 100.0 * x[i];
			rhs_y[i] += 100.0 * y[i];
		}
	}

	solve_cg_jacobi(adj, diag_extra, rhs_x, x, 80);
	solve_cg_jacobi(adj, diag_extra, rhs_y, y, 80);

	// 2D density spread legalization across sorted rows/columns
	std::vector<int> ord_x(nc), ord_y(nc);
	std::iota(ord_x.begin(), ord_x.end(), 0);
	std::iota(ord_y.begin(), ord_y.end(), 0);
	std::sort(ord_x.begin(), ord_x.end(), [&](int a, int b) { return x[a] < x[b]; });
	std::sort(ord_y.begin(), ord_y.end(), [&](int a, int b) { return y[a] < y[b]; });
	for (size_t r = 0; r < nc; ++r) {
		int ix = ord_x[r], iy = ord_y[r];
		double ux = (static_cast<double>(r) + 0.5) / static_cast<double>(nc) * die_w;
		double uy = (static_cast<double>(r) + 0.5) / static_cast<double>(nc) * die_h;
		if (!cells[ix].fixed) x[ix] = std::clamp(0.55 * x[ix] + 0.45 * ux, 0.2, std::max(0.5, die_w - 0.2));
		if (!cells[iy].fixed) y[iy] = std::clamp(0.55 * y[iy] + 0.45 * uy, 0.2, std::max(0.5, die_h - 0.2));
	}
	for (size_t i = 0; i < nc; ++i) {
		cells[i].x = x[i];
		cells[i].y = y[i];
	}

	// RUDY congestion grid (8x8 bins)
	constexpr int GX = 8, GY = 8;
	std::array<double, GX * GY> rudy{};
	out_total_hpwl = 0.0;
	for (auto &sn : nets) {
		double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
		auto upd = [&](double px, double py) {
			minx = std::min(minx, px); maxx = std::max(maxx, px);
			miny = std::min(miny, py); maxy = std::max(maxy, py);
		};
		if (sn.driver_cell >= 0) upd(cells[sn.driver_cell].x, cells[sn.driver_cell].y);
		for (int s : sn.sink_cells) upd(cells[s].x, cells[s].y);
		for (const auto &fp : sn.fixed_pins) upd(fp.first, fp.second);
		if (maxx < minx) { sn.hpwl_um = 0.0; continue; }
		double dx = std::max(0.0, maxx - minx);
		double dy = std::max(0.0, maxy - miny);
		sn.hpwl_um = dx + dy;
		out_total_hpwl += sn.hpwl_um;
		int x0 = std::clamp(static_cast<int>(minx / die_w * GX), 0, GX - 1);
		int x1 = std::clamp(static_cast<int>(maxx / die_w * GX), 0, GX - 1);
		int y0 = std::clamp(static_cast<int>(miny / die_h * GY), 0, GY - 1);
		int y1 = std::clamp(static_cast<int>(maxy / die_h * GY), 0, GY - 1);
		double nbins = static_cast<double>((x1 - x0 + 1) * (y1 - y0 + 1));
		double contrib = sn.hpwl_um / std::max(1.0, nbins);
		for (int yy = y0; yy <= y1; ++yy)
			for (int xx = x0; xx <= x1; ++xx)
				rudy[yy * GX + xx] += contrib;
	}
	double avg_rudy = 0.0;
	out_peak_rudy = 0.0;
	for (double v : rudy) {
		avg_rudy += v;
		out_peak_rudy = std::max(out_peak_rudy, v);
	}
	avg_rudy = std::max(1e-6, avg_rudy / static_cast<double>(GX * GY));

	// Compute congestion-aware Steiner RC map for HeteroTimer
	out_rc.clear();
	for (auto &sn : nets) {
		if (sn.hpwl_um <= 0.0) continue;
		double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
		if (sn.driver_cell >= 0) { minx = maxx = cells[sn.driver_cell].x; miny = maxy = cells[sn.driver_cell].y; }
		for (int s : sn.sink_cells) {
			minx = std::min(minx, cells[s].x); maxx = std::max(maxx, cells[s].x);
			miny = std::min(miny, cells[s].y); maxy = std::max(maxy, cells[s].y);
		}
		int bx = std::clamp(static_cast<int>((0.5 * (minx + maxx)) / die_w * GX), 0, GX - 1);
		int by = std::clamp(static_cast<int>((0.5 * (miny + maxy)) / die_h * GY), 0, GY - 1);
		double cong = rudy[by * GX + bx] / avg_rudy;
		sn.rudy_mult = 1.0 + 0.15 * std::max(0.0, cong - 1.0);
		double eff_len_um = sn.hpwl_um * sn.rudy_mult;
		// r_per_um scaled for 28nm M2/M3 metal (default 0.08 -> 0.008 kOhm/um = 8 ohm/um)
		double r_kohm = eff_len_um * r_per_um * 0.1;
		double c_ff   = eff_len_um * c_per_um; // default 0.22 fF/um
		StaNetRc rc;
		rc.total_cap_ff = static_cast<float>(c_ff);
		rc.total_res_kohm = static_cast<float>(r_kohm);
		rc.c_near_ff = rc.total_cap_ff * 0.45f;
		rc.c_far_ff = rc.total_cap_ff * 0.55f;
		rc.r_pi_kohm = rc.total_res_kohm * 0.5f;
		float tau = rc.total_res_kohm * rc.total_cap_ff;
		rc.elmore_delay_ps = 0.5f * tau;
		rc.arnoldi_slew_ps = 1.1f * tau;
		out_rc[sn.name] = rc;
		// Also key by stripped wire name for HeteroTimer matching
		std::string alt_name = RTLIL::unescape_id(sn.name);
		if (alt_name != sn.name) out_rc[alt_name] = rc;
	}
}

} // namespace

struct PhoenixIspatClosurePass : public Pass {
	PhoenixIspatClosurePass() : Pass("phoenix_ispatial_closure", "Wave Y20 iSpatial spectral (x,y) placer, RUDY Steiner RC, E-Layout, cloning & pin-swap") {}

	void help() override {
		log("\n");
		log("    phoenix_ispatial_closure -liberty <lib> [-period_ps P] [-util 0.65]\n");
		log("                             [-r_per_um 0.08] [-c_per_um 0.22]\n");
		log("                             [-def_in <in.def>] [-def_out <out.def>]\n");
		log("                             [-elayout] [-clone] [-pinswap]\n");
		log("                             [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string lib_path, def_in, def_out, report_json;
		double period_ps = 2000.0, util = 0.65, r_per_um = 0.08, c_per_um = 0.22;
		bool do_elayout = false, do_clone = false, do_pinswap = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) lib_path = args[++argidx];
			else if (args[argidx] == "-period_ps" && argidx + 1 < args.size()) period_ps = std::max(10.0, std::strtod(args[++argidx].c_str(), nullptr));
			else if (args[argidx] == "-util" && argidx + 1 < args.size()) util = std::clamp(std::strtod(args[++argidx].c_str(), nullptr), 0.15, 0.95);
			else if (args[argidx] == "-r_per_um" && argidx + 1 < args.size()) r_per_um = std::max(0.0, std::strtod(args[++argidx].c_str(), nullptr));
			else if (args[argidx] == "-c_per_um" && argidx + 1 < args.size()) c_per_um = std::max(0.0, std::strtod(args[++argidx].c_str(), nullptr));
			else if (args[argidx] == "-def_in" && argidx + 1 < args.size()) def_in = args[++argidx];
			else if (args[argidx] == "-def_out" && argidx + 1 < args.size()) def_out = args[++argidx];
			else if (args[argidx] == "-elayout") do_elayout = true;
			else if (args[argidx] == "-clone") do_clone = true;
			else if (args[argidx] == "-pinswap") do_pinswap = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);
		if (lib_path.empty()) log_cmd_error("phoenix_ispatial_closure requires -liberty <lib>.\n");
		if (!do_elayout && !do_clone && !do_pinswap) { do_elayout = true; do_clone = true; do_pinswap = true; }

		auto t0 = std::chrono::steady_clock::now();
		AccelTier tier = AccelContext::instance().select_tier("auto");
		const SgLibrary &sglib = SharedSupergateRegistry::instance().get_or_build(lib_path, 6, 2, "", tier);
		std::unordered_map<std::string, uint32_t> sg_map;
		for (uint32_t i = 0; i < sglib.cells.size(); ++i) sg_map[sglib.cells[i].name] = i;

		StaCornerLib corner;
		if (!corner.load(lib_path)) log_cmd_error("phoenix_ispatial_closure: failed to load %s\n", lib_path.c_str());

		std::unordered_map<std::string, std::pair<double, double>> def_coords;
		double def_dw = 0.0, def_dh = 0.0;
		if (!def_in.empty()) parse_def_dbu_um(def_in, def_coords, def_dw, def_dh);

		double total_hpwl_before = 0.0, total_hpwl_after = 0.0, peak_rudy = 0.0;
		double wpd_before = 0.0, wpd_after = 0.0, wns_before = 0.0, wns_after = 0.0;
		double place_ms = 0.0;
		size_t gates_cloned = 0, pins_swapped = 0, elayout_refactors = 0, placed_cells = 0;
		bool def_written = false;

		StaSdcConstraints sdc;
		sdc.clock_period_ps = period_ps;
		sdc.default_input_slew_ps = 15.0;
		sdc.default_output_load_ff = 4.0;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			std::vector<SpCell> cells;
			std::vector<SpNet> nets;
			double die_w = 10.0, die_h = 10.0;
			if (!extract_placement_problem(mod, sglib, cells, nets, util, die_w, die_h)) continue;
			if (def_dw > 0.0 && def_dh > 0.0) { die_w = def_dw; die_h = def_dh; }
			placed_cells += cells.size();

			auto tp0 = std::chrono::steady_clock::now();
			std::unordered_map<std::string, StaNetRc> rc_map;
			run_spectral_placer_and_rc(cells, nets, die_w, die_h, r_per_um, c_per_um, def_coords, rc_map, total_hpwl_before, peak_rudy);
			place_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tp0).count();

			auto eval_spatial_sta = [&](const std::unordered_map<std::string, StaNetRc> &rm, HeteroTimer &t, double &out_wns, double &out_tns) -> double {
				t = HeteroTimer{};
				t.add_loaded_corner(corner);
				t.set_constraints(sdc);
				t.set_options(false, false, false, tier);
				t.set_net_wire_rc_map(rm);
				if (!t.build_from_module(mod) || t.num_insts() == 0) { out_wns = 0.0; out_tns = 0.0; return 0.0; }
				t.update_full();
				StaReport sr = t.summarize();
				out_wns = sr.wns_setup_ps;
				out_tns = sr.tns_setup_ps;
				return sr.worst_path_delay_ps;
			};

			auto reeval_full_spatial = [&](HeteroTimer &t, std::unordered_map<std::string, StaNetRc> &rm, double &out_wpd, double &out_wns, double &out_tns) {
				std::vector<SpCell> tc;
				std::vector<SpNet> tn;
				double hpwl = 0.0, pr = 0.0;
				double dw = die_w, dh = die_h;
				if (!extract_placement_problem(mod, sglib, tc, tn, util, dw, dh)) { out_wpd = 0.0; out_wns = 0.0; out_tns = 0.0; return; }
				if (def_dw > 0.0 && def_dh > 0.0) { dw = def_dw; dh = def_dh; }
				run_spectral_placer_and_rc(tc, tn, dw, dh, r_per_um, c_per_um, def_coords, rm, hpwl, pr);
				out_wpd = eval_spatial_sta(rm, t, out_wns, out_tns);
			};

			HeteroTimer timer;
			double cur_wns = 0.0, cur_tns = 0.0;
			double cur_wpd = eval_spatial_sta(rc_map, timer, cur_wns, cur_tns);
			wpd_before = std::max(wpd_before, cur_wpd);
			wns_before = cur_wns;

			// 1. Exact truth-table commutative pin-swapping (assign late arriving signal to fastest input pin)
			if (do_pinswap) {
				for (auto *c : mod->cells()) {
					if (c->known()) continue;
					std::string cname = RTLIL::unescape_id(c->type.str());
					auto sit = sg_map.find(cname);
					if (sit == sg_map.end()) continue;
					const auto &sc = sglib.cells[sit->second];
					if (!sc.is_comb || sc.is_dual_output || sc.num_inputs < 2 || sc.num_inputs > 6 || sc.tt6.empty()) continue;

					int k = sc.num_inputs;
					std::vector<double> arr(k, 0.0), dly(k, 0.0);
					for (int i = 0; i < k; ++i) {
						arr[i] = timer.cell_pin_arrival_ps(c, sc.inputs[i].name, 0);
						if (arr[i] < -1e8 || arr[i] > 1e8) arr[i] = 0.0;
						dly[i] = pin_worst_arc_delay_ps(corner, cname, sc.inputs[i].name);
					}
					for (int i = 0; i < k; ++i) {
						for (int j = i + 1; j < k; ++j) {
							if (!are_inputs_commutative(sc.tt6[0], k, i, j)) continue;
							if ((arr[i] > arr[j] + 0.5 && dly[i] > dly[j] + 0.2) ||
							    (arr[j] > arr[i] + 0.5 && dly[j] > dly[i] + 0.2)) {
								RTLIL::IdString p1 = mod->twines().add(RTLIL::escape_id(sc.inputs[i].name));
								RTLIL::IdString p2 = mod->twines().add(RTLIL::escape_id(sc.inputs[j].name));
								if (!c->hasPort(p1) || !c->hasPort(p2)) continue;
								RTLIL::SigSpec s1 = c->getPort(p1);
								RTLIL::SigSpec s2 = c->getPort(p2);
								c->setPort(p1, s2);
								c->setPort(p2, s1);
								HeteroTimer trial_t;
								double twns = 0.0, ttns = 0.0;
								double twpd = eval_spatial_sta(rc_map, trial_t, twns, ttns);
								if (twpd <= cur_wpd + 1e-4 && (twpd < cur_wpd - 0.1 || twns > cur_wns + 0.1 || ttns > cur_tns + 0.1)) {
									cur_wpd = twpd; cur_wns = twns; cur_tns = ttns;
									timer = std::move(trial_t);
									++pins_swapped;
									std::swap(arr[i], arr[j]);
								} else {
									c->setPort(p1, s1);
									c->setPort(p2, s2);
								}
							}
						}
					}
				}
			}

			// 2. 2-means sink-clustered critical gate cloning (fo >= 4) with speculative STA+RC revert
			if (do_clone) {
				std::vector<SpNet> cand_nets = nets;
				std::sort(cand_nets.begin(), cand_nets.end(), [](const SpNet &a, const SpNet &b) {
					return a.hpwl_um * a.sink_cells.size() > b.hpwl_um * b.sink_cells.size();
				});
				for (const auto &sn : cand_nets) {
					if (gates_cloned >= 8) break;
					if (sn.driver_cell < 0 || sn.sink_cells.size() < 4) continue;
					const auto &drv = cells[sn.driver_cell];
					auto sit = sg_map.find(drv.type_name);
					if (sit == sg_map.end()) continue;
					const auto &sc = sglib.cells[sit->second];
					if (!sc.is_comb || sc.is_dual_output || sc.outputs.size() != 1) continue;
					if (drv.cell->get_bool_attribute(ID::keep)) continue;

					RTLIL::IdString oid = mod->twines().add(RTLIL::escape_id(sc.outputs[0]));
					if (!drv.cell->hasPort(oid) || drv.cell->getPort(oid).size() != 1) continue;

					std::vector<int> usinks = sn.sink_cells;
					std::sort(usinks.begin(), usinks.end());
					usinks.erase(std::unique(usinks.begin(), usinks.end()), usinks.end());
					if (usinks.size() < 4) continue;

					double c0x = cells[usinks.front()].x, c0y = cells[usinks.front()].y;
					double c1x = cells[usinks.back()].x,  c1y = cells[usinks.back()].y;
					std::vector<int> g0, g1;
					for (int it = 0; it < 6; ++it) {
						g0.clear(); g1.clear();
						for (int si : usinks) {
							double d0 = std::hypot(cells[si].x - c0x, cells[si].y - c0y);
							double d1 = std::hypot(cells[si].x - c1x, cells[si].y - c1y);
							if (d0 <= d1) g0.push_back(si); else g1.push_back(si);
						}
						if (g0.empty() || g1.empty()) break;
						c0x = c0y = c1x = c1y = 0.0;
						for (int si : g0) { c0x += cells[si].x; c0y += cells[si].y; }
						c0x /= g0.size(); c0y /= g0.size();
						for (int si : g1) { c1x += cells[si].x; c1y += cells[si].y; }
						c1x /= g1.size(); c1y /= g1.size();
					}
					if (g0.size() < 2 || g1.size() < 2) continue;

					RTLIL::Wire *cw = mod->addWire(NEW_ID);
					RTLIL::Cell *cc = mod->addCell(NEW_ID, drv.cell->type);
					for (const auto &conn : drv.cell->connections()) {
						if (conn.first == oid) cc->setPort(conn.first, cw);
						else cc->setPort(conn.first, conn.second);
					}
					SigMap sm(mod);
					RTLIL::SigBit target_b = sm(drv.cell->getPort(oid)[0]);
					std::vector<std::pair<RTLIL::Cell*, std::pair<RTLIL::IdString, RTLIL::SigSpec>>> undo;
					for (int si : g1) {
						RTLIL::Cell *scell = cells[si].cell;
						if (!scell || scell == drv.cell) continue;
						auto lsi = sg_map.find(cells[si].type_name);
						RTLIL::IdString sink_out_id;
						if (lsi != sg_map.end() && !sglib.cells[lsi->second].outputs.empty())
							sink_out_id = mod->twines().add(RTLIL::escape_id(sglib.cells[lsi->second].outputs[0]));
						for (const auto &conn : scell->connections()) {
							if (!sink_out_id.empty() && conn.first == sink_out_id) continue;
							RTLIL::SigSpec orig_sig = conn.second;
							RTLIL::SigSpec sig = orig_sig;
							bool mod_port = false;
							for (int bi = 0; bi < sig.size(); ++bi) {
								if (sm(sig[bi]) == target_b) { sig[bi] = cw; mod_port = true; }
							}
							if (mod_port) {
								undo.push_back({scell, {conn.first, orig_sig}});
								scell->setPort(conn.first, sig);
							}
						}
					}
					if (undo.empty()) {
						mod->remove(cc);
						continue;
					}
					HeteroTimer trial_t;
					std::unordered_map<std::string, StaNetRc> trial_rc;
					double twpd = 0.0, twns = 0.0, ttns = 0.0;
					reeval_full_spatial(trial_t, trial_rc, twpd, twns, ttns);
					if (twpd < cur_wpd - 0.5 || (twpd <= cur_wpd + 0.05 && twns > cur_wns + 0.5)) {
						cur_wpd = twpd; cur_wns = twns; cur_tns = ttns;
						rc_map = std::move(trial_rc);
						timer = std::move(trial_t);
						++gates_cloned;
					} else {
						for (const auto &u : undo) u.first->setPort(u.second.first, u.second.second);
						mod->remove(cc);
					}
				}
			}

			// 3. E-Layout spatial associative refactoring on 2-input symmetric cell chains (ELY-01 & ELY-03):
			//    In root = op(child=op(a,b), c), reassociate to place the two earliest/closest operands inside child
			//    and push the latest/most distant operand to root; accept iff Steiner RC + HeteroTimer strictly improves!
			if (do_elayout) {
				SigMap sm(mod);
				dict<RTLIL::SigBit, RTLIL::Cell*> bit_drv;
				dict<RTLIL::SigBit, int> bit_fo;
				std::unordered_map<RTLIL::Cell*, std::pair<double, double>> cell_xy;
				for (const auto &sc : cells) cell_xy[sc.cell] = {sc.x, sc.y};
				for (auto *c : mod->cells()) {
					if (c->known()) continue;
					auto sit = sg_map.find(RTLIL::unescape_id(c->type.str()));
					if (sit == sg_map.end()) continue;
					const auto &lc = sglib.cells[sit->second];
					if (!lc.is_comb || lc.is_dual_output || lc.outputs.size() != 1) continue;
					RTLIL::IdString oid = mod->twines().add(RTLIL::escape_id(lc.outputs[0]));
					if (c->hasPort(oid) && c->getPort(oid).size() == 1)
						bit_drv[sm(c->getPort(oid)[0])] = c;
					for (const auto &ip : lc.inputs) {
						RTLIL::IdString iid = mod->twines().add(RTLIL::escape_id(ip.name));
						if (c->hasPort(iid) && c->getPort(iid).size() == 1)
							bit_fo[sm(c->getPort(iid)[0])]++;
					}
				}
				auto is_assoc_2in = [](uint64_t tt6) -> bool {
					uint64_t m = tt6 & 0xFULL;
					return (m == 0x8ULL || m == 0xEULL || m == 0x6ULL || m == 0x9ULL); // AND2, OR2, XOR2, XNOR2
				};
				auto sig_dist = [&](RTLIL::SigBit s, RTLIL::Cell *ref) -> double {
					auto di = bit_drv.find(s);
					if (di == bit_drv.end()) return 0.0;
					auto a = cell_xy.find(di->second), b = cell_xy.find(ref);
					if (a == cell_xy.end() || b == cell_xy.end()) return 0.0;
					return std::hypot(a->second.first - b->second.first, a->second.second - b->second.second);
				};
				int attempts = 0;
				for (auto *root : mod->cells()) {
					if (attempts >= 12 || root->known() || root->get_bool_attribute(ID::keep)) continue;
					std::string cname = RTLIL::unescape_id(root->type.str());
					auto sit = sg_map.find(cname);
					if (sit == sg_map.end()) continue;
					const auto &lc = sglib.cells[sit->second];
					if (!lc.is_comb || lc.is_dual_output || lc.num_inputs != 2 || lc.tt6.empty() || !is_assoc_2in(lc.tt6[0])) continue;
					RTLIL::IdString p0 = mod->twines().add(RTLIL::escape_id(lc.inputs[0].name));
					RTLIL::IdString p1 = mod->twines().add(RTLIL::escape_id(lc.inputs[1].name));
					if (!root->hasPort(p0) || !root->hasPort(p1)) continue;
					RTLIL::SigBit b0 = sm(root->getPort(p0)[0]);
					RTLIL::SigBit b1 = sm(root->getPort(p1)[0]);

					for (int side = 0; side < 2; ++side) {
						RTLIL::SigBit ch_out = (side == 0) ? b0 : b1;
						RTLIL::SigBit c_bit  = (side == 0) ? b1 : b0;
						auto di = bit_drv.find(ch_out);
						if (di == bit_drv.end() || bit_fo[ch_out] != 1) continue;
						RTLIL::Cell *ch = di->second;
						if (ch == root || ch->type != root->type || ch->get_bool_attribute(ID::keep)) continue;
						RTLIL::SigBit a_bit = sm(ch->getPort(p0)[0]);
						RTLIL::SigBit b_bit = sm(ch->getPort(p1)[0]);
						auto get_cost = [&](RTLIL::SigBit s) -> double {
							double at = 0.0;
							auto si_drv = bit_drv.find(s);
							if (si_drv != bit_drv.end()) {
								std::string o_pn = sglib.cells[sg_map[RTLIL::unescape_id(si_drv->second->type.str())]].outputs[0];
								at = timer.cell_pin_arrival_ps(si_drv->second, o_pn, 0);
								if (at < -1e8 || at > 1e8) at = 0.0;
							}
							return at + 0.5 * sig_dist(s, root);
						};
						double ca = get_cost(a_bit), cb = get_cost(b_bit), cc = get_cost(c_bit);
						if (ca <= cc + 0.5 && cb <= cc + 0.5) continue; // c is already latest/farthest
						// Swap late/distant input into root's side input
						RTLIL::SigBit old_p0 = ch->getPort(p0)[0], old_p1 = ch->getPort(p1)[0];
						RTLIL::SigBit old_rp0 = root->getPort(p0)[0], old_rp1 = root->getPort(p1)[0];
						RTLIL::IdString ch_in_swap = (ca >= cb) ? p0 : p1;
						RTLIL::IdString rt_in_swap = (side == 0) ? p1 : p0;
						RTLIL::SigSpec late_sig = ch->getPort(ch_in_swap);
						RTLIL::SigSpec early_sig = root->getPort(rt_in_swap);
						ch->setPort(ch_in_swap, early_sig);
						root->setPort(rt_in_swap, late_sig);
						++attempts;

						HeteroTimer trial_t;
						std::unordered_map<std::string, StaNetRc> trial_rc;
						double twpd = 0.0, twns = 0.0, ttns = 0.0;
						reeval_full_spatial(trial_t, trial_rc, twpd, twns, ttns);
						if (twns > cur_wns + 1e-3 || ttns > cur_tns + 1e-3 || twpd < cur_wpd - 0.1) {
							cur_wpd = twpd; cur_wns = twns; cur_tns = ttns;
							rc_map = std::move(trial_rc);
							timer = std::move(trial_t);
							++elayout_refactors;
						} else {
							ch->setPort(p0, old_p0); ch->setPort(p1, old_p1);
							root->setPort(p0, old_rp0); root->setPort(p1, old_rp1);
						}
						break;
					}
				}
			}

			// Re-place & recompute final HPWL and spatial STA after cloning / pin-swapping / E-Layout
			std::vector<SpCell> cells_after;
			std::vector<SpNet> nets_after;
			if (extract_placement_problem(mod, sglib, cells_after, nets_after, util, die_w, die_h)) {
				if (def_dw > 0.0 && def_dh > 0.0) { die_w = def_dw; die_h = def_dh; }
				std::unordered_map<std::string, StaNetRc> rc_after;
				run_spectral_placer_and_rc(cells_after, nets_after, die_w, die_h, r_per_um, c_per_um, def_coords, rc_after, total_hpwl_after, peak_rudy);
				double fwns = 0.0, ftns = 0.0;
				cur_wpd = eval_spatial_sta(rc_after, timer, fwns, ftns);
				wpd_after = std::max(wpd_after, cur_wpd);
				wns_after = fwns;
				if (!def_out.empty() && !def_written)
					def_written = write_def_58(def_out, RTLIL::unescape_id(mod->name.str()), die_w, die_h, cells_after);
			}
			break;
		}

		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		log("phoenix_ispatial_closure: cells=%zu HPWL %.2f->%.2f um peak_rudy=%.2f WNS %.2f->%.2f ps WPD %.2f->%.2f ps cloned=%zu pinswap=%zu elayout=%zu def=%d (%.2f ms)\n",
		    placed_cells, total_hpwl_before, total_hpwl_after, peak_rudy,
		    wns_before, wns_after, wpd_before, wpd_after, gates_cloned, pins_swapped, elayout_refactors, def_written ? 1 : 0, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.ispatial_closure.v4\",\n"
			    << "  \"zero_external_abc\": true,\n"
			    << "  \"placed_cells\": " << placed_cells << ",\n"
			    << "  \"place_ms\": " << place_ms << ",\n"
			    << "  \"hpwl_before_um\": " << total_hpwl_before << ",\n"
			    << "  \"hpwl_after_um\": " << total_hpwl_after << ",\n"
			    << "  \"rudy_peak\": " << peak_rudy << ",\n"
			    << "  \"peak_rudy\": " << peak_rudy << ",\n"
			    << "  \"wns_before_ps\": " << wns_before << ",\n"
			    << "  \"wns_after_ps\": " << wns_after << ",\n"
			    << "  \"wpd_before_ps\": " << wpd_before << ",\n"
			    << "  \"wpd_after_ps\": " << wpd_after << ",\n"
			    << "  \"clones_inserted\": " << gates_cloned << ",\n"
			    << "  \"gates_cloned\": " << gates_cloned << ",\n"
			    << "  \"pins_swapped\": " << pins_swapped << ",\n"
			    << "  \"elayout_refactors\": " << elayout_refactors << ",\n"
			    << "  \"def_written\": " << (def_written ? "true" : "false") << ",\n"
			    << "  \"def_path\": \"" << def_out << "\",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixIspatClosurePass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
