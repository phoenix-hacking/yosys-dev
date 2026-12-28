/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Passes:
 *    - phoenix_ispatial -liberty <lib> [-die_um W,H] [-max_fanout N] [-report_json <path>]
 *    - phoenix_mbff     -liberty <lib> [-max_dist_um D] [-slack_guard_ps S]
 *                       [-debank_critical] [-sim_wrappers <out.v>] [-report_json <path>]
 *
 *  In-memory quadratic/CG analytical placement + Abacus row legalization +
 *  HV-Steiner wirelength / RUDY congestion + timing-driven buffer-tree insertion,
 *  followed by capacitated geometric multi-bit flip-flop (MBFF2/MBFF4) banking
 *  and critical-path debanking across mock55..mock3 Liberty PDKs.
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/techmap/libparse.h"
#include "kernel/attributes/import_export.h"
#include "kernel/gzip.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <queue>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// ---------------------------------------------------------------------------
// Shared Liberty parser (supports pF/fF units, leakage_power(), multi-bit ff)
// ---------------------------------------------------------------------------

struct FfBitDesc {
	std::string clk_pin;
	std::string d_pin;
	std::string q_pin;
	std::string rn_pin; // empty if no async clear
	std::string sn_pin; // empty if no async preset
	bool clk_neg = false;
	bool rn_active_low = false;
	bool sn_active_low = false;
	bool has_preset = false;
	bool q_inv = false;
};

struct SpLibCell {
	std::string name;
	double area_um2 = 1.0;
	double leakage = 0.0;
	double clk_cap = 0.0;
	double avg_in_cap = 0.0;
	double drive = 1.0;
	bool dont_use = false;
	bool is_buf = false;
	bool is_seq = false;
	bool is_scan = false;
	std::string buf_in_pin;
	std::string buf_out_pin;
	std::vector<std::string> inputs;
	std::vector<std::string> outputs;
	dict<std::string, double> pin_cap;
	dict<std::string, std::string> out_fn;
	std::vector<FfBitDesc> ff_bits;
	// Derived timing model (in ps, normalized to cap unit)
	double d0_ps = 6.0;
	double r_drive = 10.0; // ps per Liberty cap unit
};

struct SpLiberty {
	std::string name;
	bool cap_is_ff = false; // true => fF (1e-15), false => pF (1e-12)
	dict<std::string, SpLibCell> cells;
};

static std::string strip_ws_parens(std::string s) {
	std::string out;
	for (char c : s) {
		if (!std::isspace(static_cast<unsigned char>(c)) && c != '(' && c != ')') out.push_back(c);
	}
	return out;
}

static std::string unquote_id(std::string s) {
	if (!s.empty() && s[0] == '\\') s = s.substr(1);
	if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
	return s;
}

static double parse_drive_num(const std::string &name) {
	static const std::regex drv_re(R"(([Xx])(\d+(?:p\d+)?))");
	std::smatch m;
	double best = 1.0;
	auto begin = std::sregex_iterator(name.begin(), name.end(), drv_re);
	auto end = std::sregex_iterator();
	for (auto it = begin; it != end; ++it) {
		std::string num = (*it)[2].str();
		for (char &ch : num) if (ch == 'p') ch = '.';
		best = std::max(0.25, std::atof(num.c_str()));
	}
	return best;
}

SpLiberty parse_sp_liberty(const std::string &path) {
	SpLiberty lib;
	std::istream *ifs = uncompressed(path);
	if (!ifs) log_error("phoenix_ispatial/mbff: cannot open liberty '%s'.\n", path.c_str());

	LibertyParser parser(*ifs, path, LibertyFilter::all());
	delete ifs;
	if (!parser.ast || parser.ast->id != "library") return lib;

	lib.name = parser.ast->args.empty() ? path : parser.ast->args[0];

	// Detect capacitive_load_unit (1,ff) vs (1,pf)
	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id == "capacitive_load_unit") {
			std::string joined = ch->value;
			for (const auto &a : ch->args) joined += "," + a;
			for (char &c : joined) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (joined.find("ff") != std::string::npos) lib.cap_is_ff = true;
		}
	}

	for (const LibertyAst *ch : parser.ast->children) {
		if (ch->id != "cell" || ch->args.empty()) continue;
		SpLibCell info;
		info.name = ch->args[0];
		info.drive = parse_drive_num(info.name);

		double cap_sum = 0.0;
		int cap_cnt = 0;
		double leak_val = -1.0;
		double leak_group_sum = 0.0;
		int leak_group_cnt = 0;

		struct RawFf {
			std::string iq;
			std::string iqn;
			std::string clk;
			std::string ns;
			std::string clr;
			std::string pre;
		};
		std::vector<RawFf> raw_ffs;

		for (const LibertyAst *cc : ch->children) {
			if (cc->id == "area" && !cc->value.empty()) {
				info.area_um2 = std::max(0.01, std::atof(cc->value.c_str()));
			} else if (cc->id == "cell_leakage_power" && !cc->value.empty()) {
				leak_val = std::atof(cc->value.c_str());
			} else if (cc->id == "leakage_power") {
				for (const LibertyAst *lc : cc->children) {
					if (lc->id == "value" && !lc->value.empty()) {
						leak_group_sum += std::atof(lc->value.c_str());
						++leak_group_cnt;
					}
				}
			} else if (cc->id == "dont_use" && (cc->value == "true" || cc->value == "1")) {
				info.dont_use = true;
			} else if (cc->id == "ff") {
				info.is_seq = true;
				RawFf rf;
				if (cc->args.size() >= 1) rf.iq = cc->args[0];
				if (cc->args.size() >= 2) rf.iqn = cc->args[1];
				for (const LibertyAst *fc : cc->children) {
					if (fc->id == "clocked_on") rf.clk = fc->value;
					else if (fc->id == "next_state") rf.ns = fc->value;
					else if (fc->id == "clear") rf.clr = fc->value;
					else if (fc->id == "preset") rf.pre = fc->value;
				}
				raw_ffs.push_back(rf);
			} else if (cc->id == "latch") {
				info.is_seq = true;
			} else if (cc->id == "pin" && !cc->args.empty()) {
				std::string pname = cc->args[0];
				std::string dir, fn;
				double cval = 0.0;
				for (const LibertyAst *pc : cc->children) {
					if (pc->id == "direction") dir = pc->value;
					else if (pc->id == "capacitance") cval = std::atof(pc->value.c_str());
					else if (pc->id == "function") fn = pc->value;
				}
				if (dir == "input") {
					info.inputs.push_back(pname);
					info.pin_cap[pname] = cval;
					if (cval > 0.0) { cap_sum += cval; ++cap_cnt; }
					if (pname == "SE" || pname == "SI" || pname == "se" || pname == "si") info.is_scan = true;
				} else if (dir == "output") {
					info.outputs.push_back(pname);
					if (!fn.empty()) info.out_fn[pname] = fn;
				}
			}
		}

		if (leak_val >= 0.0) info.leakage = leak_val;
		else if (leak_group_cnt > 0) info.leakage = leak_group_sum / leak_group_cnt;
		else info.leakage = info.area_um2 * 0.1;

		info.avg_in_cap = (cap_cnt > 0) ? (cap_sum / cap_cnt) : (lib.cap_is_ff ? 0.4 : 0.0004);

		// Map ff groups -> FfBitDesc
		for (const auto &rf : raw_ffs) {
			FfBitDesc fd;
			std::string ck = strip_ws_parens(rf.clk);
			if (!ck.empty() && (ck[0] == '!' || ck[0] == '~')) {
				fd.clk_neg = true;
				ck = ck.substr(1);
			}
			fd.clk_pin = ck;
			fd.d_pin = strip_ws_parens(rf.ns);
			if (!rf.clr.empty()) {
				std::string cl = strip_ws_parens(rf.clr);
				if (!cl.empty() && (cl[0] == '!' || cl[0] == '~')) {
					fd.rn_active_low = true;
					fd.rn_pin = cl.substr(1);
				} else {
					fd.rn_active_low = false;
					fd.rn_pin = cl;
				}
			}
			if (!rf.pre.empty()) {
				fd.has_preset = true;
				std::string pr = strip_ws_parens(rf.pre);
				if (!pr.empty() && (pr[0] == '!' || pr[0] == '~')) {
					fd.sn_active_low = true;
					fd.sn_pin = pr.substr(1);
				} else {
					fd.sn_active_low = false;
					fd.sn_pin = pr;
				}
			}
			// Find Q output matching IQ (prefer non-inverted Q)
			for (const auto &op : info.outputs) {
				auto it = info.out_fn.find(op);
				if (it == info.out_fn.end()) continue;
				std::string fn = strip_ws_parens(it->second);
				if (fn == rf.iq) { fd.q_pin = op; fd.q_inv = false; break; }
			}
			if (fd.q_pin.empty()) {
				for (const auto &op : info.outputs) {
					auto it = info.out_fn.find(op);
					if (it == info.out_fn.end()) continue;
					std::string fn = strip_ws_parens(it->second);
					if (fn == rf.iqn || fn == ("!" + rf.iq)) { fd.q_pin = op; fd.q_inv = true; break; }
				}
			}
			if (!fd.clk_pin.empty() && !fd.d_pin.empty() && !fd.q_pin.empty()) {
				if (info.pin_cap.count(fd.clk_pin)) info.clk_cap = info.pin_cap.at(fd.clk_pin);
				info.ff_bits.push_back(fd);
			}
		}

		// Detect single-input non-inverting buffer cell
		if (!info.is_seq && info.inputs.size() == 1 && info.outputs.size() == 1) {
			std::string ip = info.inputs[0], op = info.outputs[0];
			auto it = info.out_fn.find(op);
			if (it != info.out_fn.end() && strip_ws_parens(it->second) == ip) {
				std::string low = info.name;
				for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (low.find("buf") != std::string::npos && low.find("aobuf") == std::string::npos &&
				    low.find("gabuf") == std::string::npos && !low.starts_with("gbuf") &&
				    low.find("clk") == std::string::npos) {
					info.is_buf = true;
					info.buf_in_pin = ip;
					info.buf_out_pin = op;
				}
			}
		}

		// Calibrate delay/drive resistance cleanly in ps per Liberty cap unit
		double cap_scale = lib.cap_is_ff ? 1.0 : 1000.0; // convert Liberty cap unit -> fF
		double cin_ff = std::max(0.1, info.avg_in_cap * cap_scale);
		info.d0_ps = 4.5 * (1.0 + 0.05 * std::log2(std::max(1.0, info.drive)));
		// r_drive in ps / (cap_unit): ~ 14 ps/fF for x1, scaling inversely with drive
		info.r_drive = (14.0 / std::max(0.5, info.drive)) * cap_scale * std::clamp(0.7 + 0.15 * (cin_ff / 0.5), 0.7, 1.5);

		if (!lib.cells.count(info.name)) {
			lib.cells[info.name] = std::move(info);
		}
	}
	return lib;
}

static bool get_attr_double(RTLIL::Cell *c, const std::string &attr_name, double &out) {
	auto val = export_attribute(c, c->module->twines().add("\\" + attr_name));
	if (!val.has_value()) return false;
	std::string s = val->decode_string();
	if (s.empty()) return false;
	out = std::atof(s.c_str());
	return std::isfinite(out);
}

static void set_attr_double(RTLIL::Cell *c, const std::string &attr_name, double v) {
	import_attribute(c, c->module->twines().add("\\" + attr_name), RTLIL::Const(stringf("%.4f", v)));
}

static bool sp_is_cell_seq(const RTLIL::Cell *c, const SpLiberty &lib) {
	if (is_ff_cell(c)) return true;
	auto it = lib.cells.find(unquote_id(c->type.str()));
	return it != lib.cells.end() && it->second.is_seq;
}

static std::vector<RTLIL::IdString> sp_cell_outputs(RTLIL::Cell *c, const SpLiberty &lib) {
	std::vector<RTLIL::IdString> outs;
	auto it = lib.cells.find(unquote_id(c->type.str()));
	if (it != lib.cells.end()) {
		for (const auto &op : it->second.outputs) {
			RTLIL::IdString pid = c->module->twines().add("\\" + op);
			if (c->hasPort(pid)) outs.push_back(pid);
		}
		return outs;
	}
	for (const auto &conn : c->connections()) {
		if (c->output(conn.first)) outs.push_back(conn.first);
	}
	return outs;
}

static std::vector<RTLIL::IdString> sp_cell_inputs(RTLIL::Cell *c, const SpLiberty &lib) {
	std::vector<RTLIL::IdString> ins;
	auto it = lib.cells.find(unquote_id(c->type.str()));
	if (it != lib.cells.end()) {
		for (const auto &ip : it->second.inputs) {
			RTLIL::IdString pid = c->module->twines().add("\\" + ip);
			if (c->hasPort(pid)) ins.push_back(pid);
		}
		return ins;
	}
	for (const auto &conn : c->connections()) {
		if (c->input(conn.first)) ins.push_back(conn.first);
	}
	return ins;
}

// ---------------------------------------------------------------------------
// Conjugate Gradient solver for symmetric positive definite linear system
// ---------------------------------------------------------------------------

struct CsrRow {
	std::vector<std::pair<int, double>> entries;
};

void solve_cg(const std::vector<CsrRow> &A, const std::vector<double> &b, std::vector<double> &x, int max_iters = 200) {
	int n = static_cast<int>(b.size());
	if (n == 0) return;
	auto matvec = [&](const std::vector<double> &v, std::vector<double> &out) {
		out.assign(n, 0.0);
		for (int i = 0; i < n; ++i) {
			double acc = 0.0;
			for (const auto &kv : A[i].entries) acc += kv.second * v[kv.first];
			out[i] = acc;
		}
	};
	std::vector<double> r(n, 0.0), p(n, 0.0), Ap(n, 0.0);
	matvec(x, Ap);
	double rs_old = 0.0;
	for (int i = 0; i < n; ++i) {
		r[i] = b[i] - Ap[i];
		p[i] = r[i];
		rs_old += r[i] * r[i];
	}
	if (rs_old < 1e-12) return;
	for (int it = 0; it < max_iters; ++it) {
		matvec(p, Ap);
		double denom = 0.0;
		for (int i = 0; i < n; ++i) denom += p[i] * Ap[i];
		if (std::abs(denom) < 1e-18) break;
		double alpha = rs_old / denom;
		double rs_new = 0.0;
		for (int i = 0; i < n; ++i) {
			x[i] += alpha * p[i];
			r[i] -= alpha * Ap[i];
			rs_new += r[i] * r[i];
		}
		if (std::sqrt(rs_new) < 1e-5) break;
		double beta = rs_new / std::max(1e-18, rs_old);
		for (int i = 0; i < n; ++i) p[i] = r[i] + beta * p[i];
		rs_old = rs_new;
	}
}

// ---------------------------------------------------------------------------
// Abacus Row Legalization
// ---------------------------------------------------------------------------

void legalize_abacus(std::vector<double> &cx, std::vector<double> &cy,
                     const std::vector<double> &cw, double die_w, double die_h, double row_h) {
	int n = static_cast<int>(cx.size());
	if (n == 0) return;
	int num_rows = std::max(1, static_cast<int>(std::floor(die_h / std::max(0.1, row_h))));
	double actual_rh = die_h / num_rows;

	std::vector<int> order(n);
	for (int i = 0; i < n; ++i) order[i] = i;
	std::sort(order.begin(), order.end(), [&](int a, int b) {
		if (std::abs(cx[a] - cx[b]) > 1e-9) return cx[a] < cx[b];
		return a < b;
	});

	struct Cluster {
		double x = 0.0;
		double e = 0.0; // weight
		double q = 0.0; // weighted ideal x
		double w = 0.0;
		std::vector<int> cells;
	};
	std::vector<std::vector<Cluster>> rows(num_rows);

	auto collapse = [&](std::vector<Cluster> &rc) {
		while (true) {
			if (rc.empty()) break;
			Cluster &last = rc.back();
			last.x = last.q / std::max(1e-9, last.e);
			if (last.x < 0.0) last.x = 0.0;
			if (last.x > die_w - last.w) last.x = std::max(0.0, die_w - last.w);
			if (rc.size() >= 2) {
				Cluster &prev = rc[rc.size() - 2];
				if (prev.x + prev.w > last.x) {
					prev.q += last.q - last.e * prev.w;
					prev.e += last.e;
					prev.w += last.w;
					prev.cells.insert(prev.cells.end(), last.cells.begin(), last.cells.end());
					rc.pop_back();
					continue;
				}
			}
			break;
		}
	};

	auto trial_cost = [&](int r, int cid, double &out_x) -> double {
		std::vector<Cluster> tmp = rows[r];
		double ideal_x = std::clamp(cx[cid], 0.0, std::max(0.0, die_w - cw[cid]));
		double row_y = (r + 0.5) * actual_rh;
		double dy = row_y - cy[cid];
		Cluster nc{ideal_x, 1.0, ideal_x, cw[cid], {cid}};
		tmp.push_back(nc);
		collapse(tmp);
		double dx = 0.0;
		const Cluster &cl = tmp.back();
		double pos = cl.x;
		for (int c : cl.cells) {
			if (c == cid) { out_x = pos; dx = pos - cx[cid]; break; }
			pos += cw[c];
		}
		return dx * dx + dy * dy;
	};

	for (int cid : order) {
		int ideal_r = std::clamp(static_cast<int>(std::floor(cy[cid] / actual_rh)), 0, num_rows - 1);
		int best_r = ideal_r;
		double best_cost = std::numeric_limits<double>::infinity();
		int win = std::min(num_rows, 8);
		for (int r = std::max(0, ideal_r - win); r <= std::min(num_rows - 1, ideal_r + win); ++r) {
			double tx = 0.0;
			double cost = trial_cost(r, cid, tx);
			// Prefer rows that don't overflow die_w
			double r_used = cw[cid];
			for (const auto &cl : rows[r]) r_used += cl.w;
			if (r_used > die_w) cost += 1e6;
			if (cost < best_cost) {
				best_cost = cost;
				best_r = r;
			}
		}
		double ideal_x = std::clamp(cx[cid], 0.0, std::max(0.0, die_w - cw[cid]));
		rows[best_r].push_back(Cluster{ideal_x, 1.0, ideal_x, cw[cid], {cid}});
		collapse(rows[best_r]);
	}

	for (int r = 0; r < num_rows; ++r) {
		double row_y = (r + 0.5) * actual_rh;
		for (const auto &cl : rows[r]) {
			double x = cl.x;
			for (int cid : cl.cells) {
				cx[cid] = x + 0.5 * cw[cid];
				cy[cid] = row_y;
				x += cw[cid];
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Rectilinear Steiner Minimum Tree approximation (Prim MST + L-shape union)
// ---------------------------------------------------------------------------

struct NetGeom {
	double hpwl = 0.0;
	double steiner_wl = 0.0;
	double min_x = 0.0, max_x = 0.0, min_y = 0.0, max_y = 0.0;
};

NetGeom estimate_net_geom(const std::vector<std::pair<double, double>> &pts) {
	NetGeom ng;
	if (pts.size() <= 1) return ng;
	ng.min_x = ng.max_x = pts[0].first;
	ng.min_y = ng.max_y = pts[0].second;
	for (const auto &p : pts) {
		ng.min_x = std::min(ng.min_x, p.first);
		ng.max_x = std::max(ng.max_x, p.first);
		ng.min_y = std::min(ng.min_y, p.second);
		ng.max_y = std::max(ng.max_y, p.second);
	}
	ng.hpwl = (ng.max_x - ng.min_x) + (ng.max_y - ng.min_y);
	if (pts.size() == 2) {
		ng.steiner_wl = ng.hpwl;
		return ng;
	}
	// Prim's MST on Manhattan distance
	int k = static_cast<int>(pts.size());
	std::vector<double> best_d(k, 1e18);
	std::vector<int> parent(k, -1);
	std::vector<uint8_t> in_mst(k, 0);
	best_d[0] = 0.0;
	double mst_wl = 0.0;
	for (int it = 0; it < k; ++it) {
		int u = -1;
		for (int i = 0; i < k; ++i) {
			if (!in_mst[i] && (u < 0 || best_d[i] < best_d[u])) u = i;
		}
		if (u < 0) break;
		in_mst[u] = 1;
		if (parent[u] >= 0) mst_wl += best_d[u];
		for (int v = 0; v < k; ++v) {
			if (in_mst[v]) continue;
			double d = std::abs(pts[u].first - pts[v].first) + std::abs(pts[u].second - pts[v].second);
			if (d < best_d[v]) {
				best_d[v] = d;
				parent[v] = u;
			}
		}
	}
	// Deduplicate overlapping H/V trunk segments via L-shape routing (HV overlap discount)
	struct Seg { double fixed, lo, hi; };
	std::vector<Seg> h_segs, v_segs;
	auto add_seg = [](std::vector<Seg> &list, double fixed, double a, double b) {
		if (b < a) std::swap(a, b);
		if (b - a < 1e-6) return;
		list.push_back({fixed, a, b});
	};
	for (int i = 1; i < k; ++i) {
		int p = parent[i];
		if (p < 0) continue;
		// Choose corner sharing existing horizontal/vertical track if possible
		double x1 = pts[p].first, y1 = pts[p].second;
		double x2 = pts[i].first, y2 = pts[i].second;
		add_seg(h_segs, y1, x1, x2);
		add_seg(v_segs, x2, y1, y2);
	}
	auto union_len = [](std::vector<Seg> &segs) -> double {
		std::sort(segs.begin(), segs.end(), [](const Seg &a, const Seg &b) {
			if (std::abs(a.fixed - b.fixed) > 0.05) return a.fixed < b.fixed;
			return a.lo < b.lo;
		});
		double tot = 0.0;
		size_t i = 0;
		while (i < segs.size()) {
			size_t j = i + 1;
			double f = segs[i].fixed, lo = segs[i].lo, hi = segs[i].hi;
			while (j < segs.size() && std::abs(segs[j].fixed - f) <= 0.05) {
				if (segs[j].lo <= hi) hi = std::max(hi, segs[j].hi);
				else { tot += (hi - lo); lo = segs[j].lo; hi = segs[j].hi; }
				++j;
			}
			tot += (hi - lo);
			i = j;
		}
		return tot;
	};
	double sv = union_len(h_segs) + union_len(v_segs);
	// Steiner WL lies in [HPWL, MST_WL]
	ng.steiner_wl = std::clamp(std::min(mst_wl, sv), ng.hpwl, std::max(ng.hpwl, mst_wl));
	return ng;
}

// ---------------------------------------------------------------------------
// Pass 1: phoenix_ispatial
// ---------------------------------------------------------------------------

struct SpNet {
	RTLIL::SigBit sig;
	int drv_cell = -1; // -1 if PI anchor
	std::vector<int> sink_cells;
	std::vector<std::pair<int, RTLIL::IdString>> sink_pins;
	std::vector<std::pair<double, double>> fixed_pts;
	double hpwl = 0.0;
	double steiner_wl = 0.0;
	double rudy_factor = 1.0;
	double wire_cap = 0.0;
};

struct SpStaSummary {
	double wns_ps = 0.0;
	double tns_ps = 0.0;
	std::vector<double> cell_slack_ps;
	std::vector<double> cell_at_ps;
};

SpStaSummary run_sp_sta(RTLIL::Module *mod, const SpLiberty &lib,
                        const std::vector<RTLIL::Cell*> &cells,
                        const std::vector<double> &cx, const std::vector<double> &cy,
                        double die_w, double die_h,
                        double c_unit_per_um, double r_wire_ohm_per_um,
                        double &hpwl_out, double &steiner_out, double &rudy_peak_out,
                        std::vector<SpNet> &nets_out) {
	SigMap sigmap(mod);
	int nc = static_cast<int>(cells.size());
	dict<RTLIL::Cell*, int> cell_idx;
	for (int i = 0; i < nc; ++i) cell_idx[cells[i]] = i;

	// Build fixed perimeter coordinates for PI / PO ports
	std::vector<RTLIL::SigBit> io_bits;
	pool<RTLIL::SigBit> io_set;
	for (auto *w : mod->wires()) {
		if (w->port_input || w->port_output) {
			for (auto b : sigmap(RTLIL::SigSpec(w))) {
				if (b.wire && !io_set.count(b)) { io_set.insert(b); io_bits.push_back(b); }
			}
		}
	}
	dict<RTLIL::SigBit, std::pair<double, double>> io_pos;
	for (size_t i = 0; i < io_bits.size(); ++i) {
		double t = static_cast<double>(i) / std::max<size_t>(1, io_bits.size());
		double px = 0.0, py = 0.0;
		if (t < 0.25)      { px = (t / 0.25) * die_w; py = 0.0; }
		else if (t < 0.50) { px = die_w; py = ((t - 0.25) / 0.25) * die_h; }
		else if (t < 0.75) { px = die_w * (1.0 - (t - 0.50) / 0.25); py = die_h; }
		else               { px = 0.0; py = die_h * (1.0 - (t - 0.75) / 0.25); }
		io_pos[io_bits[i]] = {px, py};
	}

	dict<RTLIL::SigBit, int> net_by_sig;
	nets_out.clear();
	for (int i = 0; i < nc; ++i) {
		RTLIL::Cell *c = cells[i];
		for (auto op : sp_cell_outputs(c, lib)) {
			for (auto b : sigmap(c->getPort(op))) {
				if (!b.wire) continue;
				if (!net_by_sig.count(b)) {
					int nid = static_cast<int>(nets_out.size());
					net_by_sig[b] = nid;
					SpNet sn;
					sn.sig = b;
					sn.drv_cell = i;
					if (io_pos.count(b)) sn.fixed_pts.push_back(io_pos.at(b));
					nets_out.push_back(sn);
				}
			}
		}
	}
	for (int i = 0; i < nc; ++i) {
		RTLIL::Cell *c = cells[i];
		for (auto ip : sp_cell_inputs(c, lib)) {
			for (auto b : sigmap(c->getPort(ip))) {
				auto it = net_by_sig.find(b);
				if (it == net_by_sig.end()) continue;
				auto &sn = nets_out[it->second];
				if (sn.drv_cell == i) continue;
				sn.sink_cells.push_back(i);
				sn.sink_pins.push_back({i, ip});
			}
		}
	}

	// RUDY 8x8 congestion grid
	const int GX = 8, GY = 8;
	double bin_w = std::max(0.5, die_w / GX);
	double bin_h = std::max(0.5, die_h / GY);
	std::vector<double> rudy(GX * GY, 0.0);

	hpwl_out = 0.0;
	steiner_out = 0.0;
	for (auto &sn : nets_out) {
		std::vector<std::pair<double, double>> pts = sn.fixed_pts;
		if (sn.drv_cell >= 0) pts.push_back({cx[sn.drv_cell], cy[sn.drv_cell]});
		for (int s : sn.sink_cells) pts.push_back({cx[s], cy[s]});
		NetGeom ng = estimate_net_geom(pts);
		sn.hpwl = ng.hpwl;
		sn.steiner_wl = ng.steiner_wl;
		hpwl_out += ng.hpwl;
		steiner_out += ng.steiner_wl;
		if (ng.hpwl > 1e-6) {
			int ix0 = std::clamp(static_cast<int>(ng.min_x / bin_w), 0, GX - 1);
			int ix1 = std::clamp(static_cast<int>(ng.max_x / bin_w), 0, GX - 1);
			int iy0 = std::clamp(static_cast<int>(ng.min_y / bin_h), 0, GY - 1);
			int iy1 = std::clamp(static_cast<int>(ng.max_y / bin_h), 0, GY - 1);
			double barea = std::max(1.0, (ix1 - ix0 + 1) * (iy1 - iy0 + 1) * bin_w * bin_h);
			double dens = ng.steiner_wl / barea;
			for (int iy = iy0; iy <= iy1; ++iy)
				for (int ix = ix0; ix <= ix1; ++ix)
					rudy[iy * GX + ix] += dens;
		}
	}
	rudy_peak_out = 0.0;
	for (double v : rudy) rudy_peak_out = std::max(rudy_peak_out, v);

	// Annotate wire cap with local RUDY congestion factor
	double cap_to_ff = lib.cap_is_ff ? 1.0 : 1000.0;
	std::vector<double> cell_delay_ps(nc, 0.0);
	std::vector<double> cell_wire_rc_ps(nc, 0.0);
	std::vector<std::vector<int>> fanin(nc), fanout(nc);
	std::vector<bool> is_seq(nc, false);

	for (int i = 0; i < nc; ++i) is_seq[i] = sp_is_cell_seq(cells[i], lib);

	for (auto &sn : nets_out) {
		int u = sn.drv_cell;
		if (u < 0 || is_seq[u]) continue;
		// Local RUDY factor at driver bin
		int bx = std::clamp(static_cast<int>(cx[u] / bin_w), 0, GX - 1);
		int by = std::clamp(static_cast<int>(cy[u] / bin_h), 0, GY - 1);
		sn.rudy_factor = 1.0 + 0.15 * std::max(0.0, rudy[by * GX + bx] - 0.5);
		sn.wire_cap = c_unit_per_um * sn.steiner_wl * sn.rudy_factor;

		double c_sink = 0.0;
		for (int v : sn.sink_cells) {
			auto vit = lib.cells.find(unquote_id(cells[v]->type.str()));
			c_sink += (vit != lib.cells.end()) ? vit->second.avg_in_cap : (lib.cap_is_ff ? 0.4 : 0.0004);
			if (!is_seq[v]) {
				fanin[v].push_back(u);
				fanout[u].push_back(v);
			}
		}
		double c_total = sn.wire_cap + c_sink;
		auto uit = lib.cells.find(unquote_id(cells[u]->type.str()));
		double d0 = (uit != lib.cells.end()) ? uit->second.d0_ps : 5.0;
		double rd = (uit != lib.cells.end()) ? uit->second.r_drive : 12.0;
		// Elmore wire RC term (in ps): 0.5 * R_wire * C_wire_ff * WL -> converts Ohm * fF * 1e-3 = ps
		double c_wire_ff = sn.wire_cap * cap_to_ff;
		double elmore_ps = 0.5 * (r_wire_ohm_per_um * sn.steiner_wl) * c_wire_ff * 1e-3;
		cell_delay_ps[u] = std::max(cell_delay_ps[u], d0 + rd * c_total + elmore_ps);
		cell_wire_rc_ps[u] = elmore_ps;
	}

	// Deduplicate fanin/fanout & topological sort
	std::vector<int> indeg(nc, 0);
	for (int i = 0; i < nc; ++i) {
		std::sort(fanin[i].begin(), fanin[i].end());
		fanin[i].erase(std::unique(fanin[i].begin(), fanin[i].end()), fanin[i].end());
		std::sort(fanout[i].begin(), fanout[i].end());
		fanout[i].erase(std::unique(fanout[i].begin(), fanout[i].end()), fanout[i].end());
		indeg[i] = static_cast<int>(fanin[i].size());
	}
	std::queue<int> q;
	std::vector<int> topo;
	for (int i = 0; i < nc; ++i) if (indeg[i] == 0) q.push(i);
	while (!q.empty()) {
		int u = q.front(); q.pop();
		topo.push_back(u);
		for (int v : fanout[u]) if (--indeg[v] == 0) q.push(v);
	}

	std::vector<double> at(nc, 0.0);
	double max_at = 0.0;
	for (int u : topo) {
		if (is_seq[u]) continue;
		double arr = 0.0;
		for (int p : fanin[u]) arr = std::max(arr, at[p] + cell_delay_ps[p]);
		at[u] = arr;
		max_at = std::max(max_at, at[u] + cell_delay_ps[u]);
	}
	// Reference target period anchored at 85% of worst arrival so WNS is clearly observable
	double target_clk = 120.0;
	if (max_at > 0.0) target_clk = std::max(100.0, max_at * 0.85);
	// Caller overrides clock reference for apples-to-apples before/after comparison
	SpStaSummary res;
	res.cell_at_ps = at;
	res.cell_slack_ps.assign(nc, 0.0);
	std::vector<double> rt(nc, max_at);
	for (auto it = topo.rbegin(); it != topo.rend(); ++it) {
		int u = *it;
		double req = max_at;
		for (int v : fanout[u]) req = std::min(req, rt[v]);
		rt[u] = req;
		res.cell_slack_ps[u] = rt[u] - (at[u] + cell_delay_ps[u]);
	}
	res.wns_ps = -max_at; // caller computes (ref_period - max_at)
	res.tns_ps = 0.0;
	(void)target_clk;
	return res;
}

struct PhoenixISpatialPass : public Pass {
	PhoenixISpatialPass() : Pass("phoenix_ispatial", "in-memory quadratic/CG placement, Abacus legalization, Steiner/RUDY, and buffer insertion") {}

	void help() override {
		log("\n");
		log("    phoenix_ispatial -liberty <lib> [-die_um W,H] [-max_fanout N] [-report_json <path>]\n");
		log("\n");
		log("Perform fast in-memory conjugate-gradient quadratic analytical placement,\n");
		log("Abacus row legalization, HV-Steiner wirelength and RUDY congestion estimation,\n");
		log("and timing-driven high-fanout buffer-tree insertion using real Liberty BUF cells.\n");
		log("Annotates \\phoenix_x_um and \\phoenix_y_um on every cell.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_ISPATIAL pass (CG placement + Abacus + Steiner/RUDY + buffering).\n");

		std::string lib_path;
		std::string die_arg;
		int max_fanout = 4;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) { lib_path = args[++argidx]; continue; }
			if (args[argidx] == "-die_um" && argidx + 1 < args.size()) { die_arg = args[++argidx]; continue; }
			if (args[argidx] == "-max_fanout" && argidx + 1 < args.size()) { max_fanout = std::max(2, std::atoi(args[++argidx].c_str())); continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = args[++argidx]; continue; }
			break;
		}
		extra_args(args, argidx, design);

		if (lib_path.empty()) log_cmd_error("Missing required -liberty <lib>.\n");
		SpLiberty lib = parse_sp_liberty(lib_path);

		// Pick best Liberty buffer cell(s) sorted by drive strength
		std::vector<const SpLibCell*> buf_cells;
		for (const auto &kv : lib.cells) {
			if (kv.second.is_buf && !kv.second.dont_use) buf_cells.push_back(&kv.second);
		}
		std::sort(buf_cells.begin(), buf_cells.end(), [](const SpLibCell *a, const SpLibCell *b) {
			return a->drive < b->drive;
		});
		const SpLibCell *buf_med = nullptr;
		const SpLibCell *buf_big = nullptr;
		if (!buf_cells.empty()) {
			buf_med = buf_cells[std::min<size_t>(buf_cells.size() - 1, buf_cells.size() / 4)];
			buf_big = buf_cells[std::min<size_t>(buf_cells.size() - 1, (buf_cells.size() * 2) / 3)];
			for (const auto *bc : buf_cells) {
				if (bc->drive >= 2.0 && bc->drive <= 4.1) { buf_med = bc; break; }
			}
			for (const auto *bc : buf_cells) {
				if (bc->drive >= 4.0 && bc->drive <= 8.5) { buf_big = bc; break; }
			}
		}

		// Wire parasitics: realistic M2/M3 average (0.18 fF/um, 12 Ohm/um) scaled to Liberty cap unit
		double c_unit_per_um = lib.cap_is_ff ? 0.18 : 0.00018;
		double r_wire_ohm_per_um = 12.0;

		int total_cells = 0;
		double total_hpwl = 0.0;
		double total_steiner = 0.0;
		double max_rudy = 0.0;
		int buffers_inserted = 0;
		double wns_before_ps = 0.0;
		double wns_after_ps = 0.0;
		double die_w = 0.0, die_h = 0.0;
		std::string buf_used = buf_med ? buf_med->name : "";

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			std::vector<RTLIL::Cell*> cells;
			for (auto *c : mod->cells()) cells.push_back(c);
			std::sort(cells.begin(), cells.end(), [](const RTLIL::Cell *a, const RTLIL::Cell *b) {
				return a->name.str() < b->name.str();
			});
			int nc = static_cast<int>(cells.size());
			if (nc == 0) continue;

			// Compute cell widths/areas and die size
			std::vector<double> carea(nc, 1.0);
			double sum_area = 0.0;
			for (int i = 0; i < nc; ++i) {
				auto it = lib.cells.find(unquote_id(cells[i]->type.str()));
				carea[i] = (it != lib.cells.end()) ? std::max(0.05, it->second.area_um2) : 1.0;
				sum_area += carea[i];
			}
			std::vector<double> sorted_a = carea;
			std::sort(sorted_a.begin(), sorted_a.end());
			double med_a = sorted_a[sorted_a.size() / 2];
			double row_h = std::max(0.25, std::sqrt(med_a * 2.0));

			if (!die_arg.empty()) {
				size_t comma = die_arg.find(',');
				if (comma != std::string::npos) {
					die_w = std::max(5.0, std::atof(die_arg.substr(0, comma).c_str()));
					die_h = std::max(5.0, std::atof(die_arg.substr(comma + 1).c_str()));
				}
			}
			if (die_w <= 0.0 || die_h <= 0.0) {
				double side = std::max(20.0, std::sqrt(sum_area / 0.55));
				die_w = side;
				die_h = side;
			}
			std::vector<double> cw(nc, 1.0);
			for (int i = 0; i < nc; ++i) cw[i] = std::max(0.1, carea[i] / row_h);

			// Build fixed IO anchor positions
			SigMap sigmap(mod);
			std::vector<RTLIL::SigBit> io_bits;
			pool<RTLIL::SigBit> io_set;
			for (auto *w : mod->wires()) {
				if (w->port_input || w->port_output) {
					for (auto b : sigmap(RTLIL::SigSpec(w))) {
						if (b.wire && !io_set.count(b)) { io_set.insert(b); io_bits.push_back(b); }
					}
				}
			}
			dict<RTLIL::SigBit, std::pair<double, double>> io_pos;
			for (size_t i = 0; i < io_bits.size(); ++i) {
				double t = static_cast<double>(i) / std::max<size_t>(1, io_bits.size());
				double px = 0.0, py = 0.0;
				if (t < 0.25)      { px = (t / 0.25) * die_w; py = 0.0; }
				else if (t < 0.50) { px = die_w; py = ((t - 0.25) / 0.25) * die_h; }
				else if (t < 0.75) { px = die_w * (1.0 - (t - 0.50) / 0.25); py = die_h; }
				else               { px = 0.0; py = die_h * (1.0 - (t - 0.75) / 0.25); }
				io_pos[io_bits[i]] = {px, py};
			}

			// Build net adjacency for quadratic placement (clique model)
			dict<RTLIL::SigBit, std::vector<int>> net_cells;
			dict<RTLIL::SigBit, std::vector<std::pair<double, double>>> net_anchors;
			for (int i = 0; i < nc; ++i) {
				for (const auto &conn : cells[i]->connections()) {
					for (auto b : sigmap(conn.second)) {
						if (!b.wire) continue;
						net_cells[b].push_back(i);
						if (io_pos.count(b)) net_anchors[b].push_back(io_pos.at(b));
					}
				}
			}

			// Assemble SPD matrix A and RHS bx, by
			std::vector<std::map<int, double>> adj(nc);
			std::vector<double> diag(nc, 1e-3), bx(nc, 0.5 * die_w * 1e-3), by(nc, 0.5 * die_h * 1e-3);
			for (auto &kv : net_cells) {
				auto &list = kv.second;
				std::sort(list.begin(), list.end());
				list.erase(std::unique(list.begin(), list.end()), list.end());
				int k = static_cast<int>(list.size());
				auto ait = net_anchors.find(kv.first);
				int na = (ait == net_anchors.end()) ? 0 : static_cast<int>(ait->second.size());
				if (k + na <= 1) continue;
				double w = 1.0 / std::max(1, k + na - 1);
				for (int i = 0; i < k; ++i) {
					for (int j = i + 1; j < k; ++j) {
						int u = list[i], v = list[j];
						diag[u] += w;
						diag[v] += w;
						adj[u][v] -= w;
						adj[v][u] -= w;
					}
					if (na > 0) {
						for (const auto &ap : ait->second) {
							diag[list[i]] += w;
							bx[list[i]] += w * ap.first;
							by[list[i]] += w * ap.second;
						}
					}
				}
			}

			// 3 CG analytical spreading iterations
			std::vector<double> cx(nc, 0.5 * die_w), cy(nc, 0.5 * die_h);
			for (int round = 0; round < 3; ++round) {
				std::vector<CsrRow> A(nc);
				std::vector<double> rbx = bx, rby = by;
				double anchor_w = (round == 0) ? 0.0 : 0.25 * round;
				for (int i = 0; i < nc; ++i) {
					double dval = diag[i] + anchor_w;
					A[i].entries.push_back({i, dval});
					for (const auto &kv : adj[i]) A[i].entries.push_back(kv);
					if (round > 0) {
						// Gentle spreading toward uniform grid rank
						rbx[i] += anchor_w * cx[i];
						rby[i] += anchor_w * cy[i];
					}
				}
				solve_cg(A, rbx, cx, 150);
				solve_cg(A, rby, cy, 150);
				if (round < 2) {
					// Spread x and y smoothly across [0.05*W, 0.95*W] x [0.05*H, 0.95*H]
					std::vector<int> ox(nc), oy(nc);
					for (int i = 0; i < nc; ++i) { ox[i] = i; oy[i] = i; }
					std::sort(ox.begin(), ox.end(), [&](int a, int b) { return cx[a] < cx[b]; });
					std::sort(oy.begin(), oy.end(), [&](int a, int b) { return cy[a] < cy[b]; });
					for (int r = 0; r < nc; ++r) {
						double tx = die_w * (0.08 + 0.84 * (r + 0.5) / nc);
						double ty = die_h * (0.08 + 0.84 * (r + 0.5) / nc);
						cx[ox[r]] = 0.5 * cx[ox[r]] + 0.5 * tx;
						cy[oy[r]] = 0.5 * cy[oy[r]] + 0.5 * ty;
					}
				}
			}

			legalize_abacus(cx, cy, cw, die_w, die_h, row_h);

			// Evaluate pre-buffer Steiner/RUDY/STA
			double hpwl_b = 0.0, steiner_b = 0.0, rudy_b = 0.0;
			std::vector<SpNet> nets;
			auto sta_b = run_sp_sta(mod, lib, cells, cx, cy, die_w, die_h, c_unit_per_um, r_wire_ohm_per_um, hpwl_b, steiner_b, rudy_b, nets);
			double max_at_before = -sta_b.wns_ps;
			double ref_period_ps = std::max(100.0, max_at_before * 0.85);
			wns_before_ps = std::min(wns_before_ps, ref_period_ps - max_at_before);
			if (total_cells == 0) wns_before_ps = ref_period_ps - max_at_before;

			// Timing-driven high-fanout buffer-tree insertion using real Liberty BUF cells
			int mod_bufs = 0;
			if (buf_med != nullptr) {
				// Identify high-fanout combinational nets (fanout > max_fanout)
				int buf_id = 0;
				std::vector<SpNet> cand_nets = nets;
				for (const auto &sn : cand_nets) {
					if (sn.drv_cell < 0) continue;
					if (sp_is_cell_seq(cells[sn.drv_cell], lib)) continue;
					if (static_cast<int>(sn.sink_pins.size()) <= max_fanout) continue;

					// Geometrically sort sinks by X or Y (larger span) and partition into balanced clusters
					double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
					for (const auto &sp : sn.sink_pins) {
						minx = std::min(minx, cx[sp.first]); maxx = std::max(maxx, cx[sp.first]);
						miny = std::min(miny, cy[sp.first]); maxy = std::max(maxy, cy[sp.first]);
					}
					bool split_x = (maxx - minx) >= (maxy - miny);
					auto sinks = sn.sink_pins;
					std::sort(sinks.begin(), sinks.end(), [&](const auto &a, const auto &b) {
						return split_x ? (cx[a.first] < cx[b.first]) : (cy[a.first] < cy[b.first]);
					});

					// Upgrade driver cell to higher drive in same family? Skip here to stay pin-safe;
					// instead insert balanced 1-level (or 2-level if huge) real BUF tree!
					const SpLibCell *bcell = (static_cast<int>(sinks.size()) > max_fanout * 3 && buf_big) ? buf_big : buf_med;
					int chunk = std::max(2, max_fanout);
					for (size_t off = 0; off < sinks.size(); off += chunk) {
						size_t end = std::min(sinks.size(), off + chunk);
						double sx = 0.0, sy = 0.0;
						for (size_t k = off; k < end; ++k) { sx += cx[sinks[k].first]; sy += cy[sinks[k].first]; }
						sx /= (end - off);
						sy /= (end - off);

						RTLIL::Wire *bw = mod->addWire(mod->twines().add(stringf("\\phx_ispatial_buf_net_%d", buf_id)), 1);
						RTLIL::Cell *bc = mod->addCell(mod->twines().add(stringf("\\phx_ispatial_buf_%d", buf_id++)),
						                               mod->twines().add("\\" + bcell->name));
						bc->setPort(mod->twines().add("\\" + bcell->buf_in_pin), sn.sig);
						bc->setPort(mod->twines().add("\\" + bcell->buf_out_pin), bw);
						import_attribute(bc, mod->twines().add("\\phoenix_ispatial_buf"), RTLIL::Const(1));

						for (size_t k = off; k < end; ++k) {
							RTLIL::Cell *sc = cells[sinks[k].first];
							RTLIL::IdString pin = sinks[k].second;
							RTLIL::SigSpec ns = sc->getPort(pin);
							for (int bi = 0; bi < GetSize(ns); ++bi) {
								if (sigmap(ns[bi]) == sn.sig) ns[bi] = RTLIL::SigBit(bw, 0);
							}
							sc->setPort(pin, ns);
						}

						cells.push_back(bc);
						cx.push_back(sx);
						cy.push_back(sy);
						cw.push_back(std::max(0.1, bcell->area_um2 / row_h));
						++mod_bufs;
					}
				}
			}

			if (mod_bufs > 0) {
				legalize_abacus(cx, cy, cw, die_w, die_h, row_h);
			}

			// Re-evaluate post-buffer metrics
			double hpwl_a = 0.0, steiner_a = 0.0, rudy_a = 0.0;
			std::vector<SpNet> nets_a;
			auto sta_a = run_sp_sta(mod, lib, cells, cx, cy, die_w, die_h, c_unit_per_um, r_wire_ohm_per_um, hpwl_a, steiner_a, rudy_a, nets_a);
			double max_at_after = -sta_a.wns_ps;
			double mod_wns_after = ref_period_ps - max_at_after;

			// Annotate \phoenix_x_um and \phoenix_y_um on every placed cell via import_attribute
			for (size_t i = 0; i < cells.size(); ++i) {
				set_attr_double(cells[i], "phoenix_x_um", cx[i]);
				set_attr_double(cells[i], "phoenix_y_um", cy[i]);
			}

			if (total_cells == 0) wns_after_ps = mod_wns_after;
			else wns_after_ps = std::min(wns_after_ps, mod_wns_after);

			total_cells += static_cast<int>(cells.size());
			total_hpwl += hpwl_a;
			total_steiner += steiner_a;
			max_rudy = std::max(max_rudy, rudy_a);
			buffers_inserted += mod_bufs;

			auto &mon = get_or_install_monitor(design);
			mon.bump_module(mod);
		}

		log("phoenix_ispatial: cells=%d die=%.1fx%.1fum hpwl=%.1f steiner=%.1f rudy_peak=%.4f bufs=%d wns=%.2f->%.2fps\n",
		    total_cells, die_w, die_h, total_hpwl, total_steiner, max_rudy, buffers_inserted, wns_before_ps, wns_after_ps);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.ispatial.v1\",\n"
			    << "  \"cells\": " << total_cells << ",\n"
			    << "  \"die_w_um\": " << die_w << ",\n"
			    << "  \"die_h_um\": " << die_h << ",\n"
			    << "  \"hpwl_um\": " << total_hpwl << ",\n"
			    << "  \"steiner_wl_um\": " << total_steiner << ",\n"
			    << "  \"rudy_peak\": " << max_rudy << ",\n"
			    << "  \"buffers_inserted\": " << buffers_inserted << ",\n"
			    << "  \"buffer_cell_used\": \"" << json_escape(buf_used) << "\",\n"
			    << "  \"wns_wire_before_ps\": " << wns_before_ps << ",\n"
			    << "  \"wns_wire_after_ps\": " << wns_after_ps << "\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_ispatial: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixISpatialPass;

// ---------------------------------------------------------------------------
// Pass 2: phoenix_mbff (2-bit & 4-bit geometric banking + critical debanking)
// ---------------------------------------------------------------------------

struct PhoenixMbffPass : public Pass {
	PhoenixMbffPass() : Pass("phoenix_mbff", "geometric multi-bit flip-flop (MBFF2/MBFF4) banking and critical-path debanking") {}

	void help() override {
		log("\n");
		log("    phoenix_mbff -liberty <lib> [-max_dist_um D] [-slack_guard_ps S]\n");
		log("                 [-debank_critical] [-sim_wrappers <out.v>] [-report_json <path>]\n");
		log("\n");
		log("Dynamically parses real 2-bit and 4-bit MBDFF*/gt3_6t_mbdff* and 1-bit DFF*\n");
		log("cells from Liberty, banks compatible single-bit FFs sharing (CLK, RN) within\n");
		log("max_dist_um using placed \\phoenix_x_um/\\phoenix_y_um coordinates, supports\n");
		log("-debank_critical to split timing-critical MBFFs back into single-bit DFFs, and\n");
		log("emits exact behavioral Verilog wrappers for formal sequential equivalence.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_MBFF pass (MBFF2/MBFF4 banking & debanking).\n");

		std::string lib_path;
		double max_dist_um = 50.0;
		double slack_guard_ps = 0.0;
		bool debank_critical = false;
		std::string sim_wrappers_path;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) { lib_path = args[++argidx]; continue; }
			if (args[argidx] == "-max_dist_um" && argidx + 1 < args.size()) { max_dist_um = std::max(0.1, std::atof(args[++argidx].c_str())); continue; }
			if (args[argidx] == "-slack_guard_ps" && argidx + 1 < args.size()) { slack_guard_ps = std::atof(args[++argidx].c_str()); continue; }
			if (args[argidx] == "-debank_critical") { debank_critical = true; continue; }
			if (args[argidx] == "-sim_wrappers" && argidx + 1 < args.size()) { sim_wrappers_path = args[++argidx]; continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = args[++argidx]; continue; }
			break;
		}
		extra_args(args, argidx, design);

		if (lib_path.empty()) log_cmd_error("Missing required -liberty <lib>.\n");
		SpLiberty lib = parse_sp_liberty(lib_path);

		// Classify non-scan, non-preset posedge 1-bit DFFs and 2/4-bit MBFFs by (bits, has_rn, rn_active_low)
		using FfBucket = std::tuple<int, bool, bool>;
		std::map<FfBucket, const SpLibCell*> best_ff;
		for (const auto &kv : lib.cells) {
			const auto &c = kv.second;
			if (!c.is_seq || c.dont_use || c.is_scan) continue;
			int k = static_cast<int>(c.ff_bits.size());
			if (k != 1 && k != 2 && k != 4) continue;
			// Require non-inverted Q, posedge CLK, uniform optional RN, no preset
			bool ok = true;
			bool has_rn = !c.ff_bits[0].rn_pin.empty();
			bool rn_al = c.ff_bits[0].rn_active_low;
			std::string clk0 = c.ff_bits[0].clk_pin;
			std::string rn0 = c.ff_bits[0].rn_pin;
			for (const auto &fb : c.ff_bits) {
				if (fb.clk_neg || fb.has_preset || fb.q_inv) { ok = false; break; }
				if (fb.clk_pin != clk0 || fb.rn_pin != rn0 || fb.rn_active_low != rn_al) { ok = false; break; }
			}
			if (!ok) continue;
			// Prefer smallest drive/area for MBFF banking (skip _gdff / _gadff spare cells)
			std::string low = c.name;
			for (char &ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (k == 1 && (low.starts_with("gdff") || low.find("gadff") != std::string::npos)) continue;
			if (k > 1 && low.find("mbdff") == std::string::npos) continue;

			FfBucket bk{k, has_rn, rn_al};
			auto it = best_ff.find(bk);
			if (it == best_ff.end() ||
			    c.drive < it->second->drive - 1e-6 ||
			    (std::abs(c.drive - it->second->drive) < 1e-6 && c.area_um2 < it->second->area_um2)) {
				best_ff[bk] = &c;
			}
		}

		int single_ffs_before = 0;
		int single_ffs_after = 0;
		int mbff2_created = 0;
		int mbff4_created = 0;
		int mbffs_debanked = 0;
		int clk_pins_before = 0;
		int clk_pins_after = 0;
		double clk_cap_before = 0.0;
		double clk_cap_after = 0.0;
		double area_before = 0.0;
		double area_after = 0.0;
		double leak_before = 0.0;
		double leak_after = 0.0;

		std::set<std::string> wrapper_cells;

		// Find a minimal Liberty INV cell (used if banking inverted-Q cells like DFFHQNx1_ASAP7_75t_R)
		const SpLibCell *inv_cell = nullptr;
		std::string inv_in_pin, inv_out_pin;
		for (const auto &kv : lib.cells) {
			const auto &c = kv.second;
			if (c.is_seq || c.dont_use || c.inputs.size() != 1 || c.outputs.size() != 1) continue;
			std::string ip = c.inputs[0], op = c.outputs[0];
			auto oit = c.out_fn.find(op);
			if (oit == c.out_fn.end()) continue;
			std::string fn = strip_ws_parens(oit->second);
			if (fn == ("!" + ip) || fn == ("~" + ip) || fn == (ip + "'")) {
				if (!inv_cell || c.area_um2 < inv_cell->area_um2) {
					inv_cell = &c;
					inv_in_pin = ip;
					inv_out_pin = op;
				}
			}
		}

		// Track all remaining seq cells for -sim_wrappers
		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			SigMap sigmap(mod);

			// Compute rough per-cell logic-depth slack estimate if debanking or slack guard is active
			std::vector<RTLIL::Cell*> all_cells;
			for (auto *c : mod->cells()) all_cells.push_back(c);
			dict<RTLIL::Cell*, double> est_slack;
			if (debank_critical || slack_guard_ps > 0.0) {
				std::vector<double> cx_t, cy_t;
				double h_t = 0.0, s_t = 0.0, r_t = 0.0;
				std::vector<SpNet> nets_t;
				for (size_t i = 0; i < all_cells.size(); ++i) {
					double x = 0.0, y = 0.0;
					get_attr_double(all_cells[i], "phoenix_x_um", x);
					get_attr_double(all_cells[i], "phoenix_y_um", y);
					cx_t.push_back(x);
					cy_t.push_back(y);
				}
				auto sta_t = run_sp_sta(mod, lib, all_cells, cx_t, cy_t, 50.0, 50.0,
				                        lib.cap_is_ff ? 0.18 : 0.00018, 12.0, h_t, s_t, r_t, nets_t);
				double max_at = -sta_t.wns_ps;
				for (size_t i = 0; i < all_cells.size(); ++i) {
					double s_attr = 0.0;
					if (get_attr_double(all_cells[i], "phoenix_slack_ps", s_attr)) {
						est_slack[all_cells[i]] = s_attr;
					} else {
						double d_at = 0.0;
						auto it = lib.cells.find(unquote_id(all_cells[i]->type.str()));
						if (it != lib.cells.end() && it->second.is_seq) {
							for (const auto &fb : it->second.ff_bits) {
								RTLIL::IdString dp = mod->twines().add("\\" + fb.d_pin);
								if (!all_cells[i]->hasPort(dp)) continue;
								for (auto b : sigmap(all_cells[i]->getPort(dp))) {
									for (const auto &sn : nets_t) {
										if (sn.sig == b && sn.drv_cell >= 0) d_at = std::max(d_at, sta_t.cell_at_ps[sn.drv_cell] + 10.0);
									}
								}
							}
							est_slack[all_cells[i]] = (max_at > 0.0 ? max_at : 50.0) - d_at;
						} else {
							est_slack[all_cells[i]] = sta_t.cell_slack_ps[i];
						}
					}
				}
			}

			// Step 1: If -debank_critical is set, split any existing MBFF with slack < slack_guard_ps back to 1-bit DFFs
			int gen_id = 0;
			if (debank_critical) {
				std::vector<RTLIL::Cell*> mbffs_to_check;
				for (auto *c : all_cells) {
					auto it = lib.cells.find(unquote_id(c->type.str()));
					if (it != lib.cells.end() && it->second.is_seq && it->second.ff_bits.size() > 1) {
						mbffs_to_check.push_back(c);
					}
				}
				for (auto *mc : mbffs_to_check) {
					const auto &mci = lib.cells.at(unquote_id(mc->type.str()));
					double slk = est_slack.count(mc) ? est_slack.at(mc) : 1e9;
					if (slk >= slack_guard_ps) continue;

					bool has_rn = !mci.ff_bits[0].rn_pin.empty();
					bool rn_al = mci.ff_bits[0].rn_active_low;
					FfBucket bk1{1, has_rn, rn_al};
					if (!best_ff.count(bk1)) continue;
					const SpLibCell *dff1 = best_ff.at(bk1);
					const auto &fb1 = dff1->ff_bits[0];

					double mx = 0.0, my = 0.0;
					get_attr_double(mc, "phoenix_x_um", mx);
					get_attr_double(mc, "phoenix_y_um", my);

					for (size_t b = 0; b < mci.ff_bits.size(); ++b) {
						const auto &mfb = mci.ff_bits[b];
						RTLIL::Cell *nf = mod->addCell(mod->twines().add(stringf("\\phx_debank_%d", gen_id++)),
						                               mod->twines().add("\\" + dff1->name));
						nf->setPort(mod->twines().add("\\" + fb1.clk_pin), mc->getPort(mod->twines().add("\\" + mfb.clk_pin)));
						nf->setPort(mod->twines().add("\\" + fb1.d_pin), mc->getPort(mod->twines().add("\\" + mfb.d_pin)));
						nf->setPort(mod->twines().add("\\" + fb1.q_pin), mc->getPort(mod->twines().add("\\" + mfb.q_pin)));
						if (has_rn) {
							nf->setPort(mod->twines().add("\\" + fb1.rn_pin), mc->getPort(mod->twines().add("\\" + mfb.rn_pin)));
						}
						set_attr_double(nf, "phoenix_x_um", mx + b * 0.5);
						set_attr_double(nf, "phoenix_y_um", my);
						import_attribute(nf, mod->twines().add("\\phoenix_debanked"), RTLIL::Const(1));
						wrapper_cells.insert(dff1->name);
						++single_ffs_after;
					}
					clk_pins_before += 1;
					clk_cap_before += mci.clk_cap;
					area_before += mci.area_um2;
					leak_before += mci.leakage;
					clk_pins_after += static_cast<int>(mci.ff_bits.size());
					clk_cap_after += mci.ff_bits.size() * dff1->clk_cap;
					area_after += mci.ff_bits.size() * dff1->area_um2;
					leak_after += mci.ff_bits.size() * dff1->leakage;
					++mbffs_debanked;
					mod->remove(mc);
				}
				for (auto *c : mod->cells()) {
					auto it = lib.cells.find(unquote_id(c->type.str()));
					if (it != lib.cells.end() && it->second.is_seq) wrapper_cells.insert(it->second.name);
				}
				auto &mon = get_or_install_monitor(design);
				mon.bump_module(mod);
				continue;
			}

			// Step 2: Collect eligible 1-bit FFs grouped by (clk_sig, has_rn, rn_active_low, rn_sig)
			struct FfInst {
				RTLIL::Cell *cell;
				const SpLibCell *info;
				RTLIL::SigBit clk;
				RTLIL::SigBit d;
				RTLIL::SigBit q;
				bool q_inv = false;
				bool has_rn = false;
				bool rn_al = false;
				RTLIL::SigBit rn;
				double x = 0.0, y = 0.0;
				bool used = false;
			};
			struct GroupKey {
				RTLIL::SigBit clk;
				bool has_rn;
				bool rn_al;
				RTLIL::SigBit rn;
				bool operator<(const GroupKey &o) const {
					if (clk != o.clk) return clk < o.clk;
					if (has_rn != o.has_rn) return has_rn < o.has_rn;
					if (rn_al != o.rn_al) return rn_al < o.rn_al;
					return rn < o.rn;
				}
			};
			std::map<GroupKey, std::vector<FfInst>> groups;
			int fallback_idx = 0;
			for (auto *c : mod->cells()) {
				auto it = lib.cells.find(unquote_id(c->type.str()));
				if (it == lib.cells.end()) continue;
				const auto &ci = it->second;
				if (!ci.is_seq || ci.ff_bits.size() != 1) continue;
				const auto &fb = ci.ff_bits[0];
				if (fb.clk_neg || fb.has_preset) {
					wrapper_cells.insert(ci.name);
					continue;
				}
				if (fb.q_inv && !inv_cell) {
					wrapper_cells.insert(ci.name);
					continue;
				}
				RTLIL::IdString cp = mod->twines().add("\\" + fb.clk_pin);
				RTLIL::IdString dp = mod->twines().add("\\" + fb.d_pin);
				RTLIL::IdString qp = mod->twines().add("\\" + fb.q_pin);
				if (!c->hasPort(cp) || !c->hasPort(dp) || !c->hasPort(qp)) {
					wrapper_cells.insert(ci.name);
					continue;
				}
				bool has_other_out = false;
				for (const auto &conn : c->connections()) {
					if (!c->output(conn.first) || conn.first == qp) continue;
					if (GetSize(conn.second) > 0) { has_other_out = true; break; }
				}
				if (has_other_out) {
					wrapper_cells.insert(ci.name);
					++single_ffs_before; ++single_ffs_after;
					clk_pins_before += 1; clk_pins_after += 1;
					clk_cap_before += ci.clk_cap; clk_cap_after += ci.clk_cap;
					area_before += ci.area_um2; area_after += ci.area_um2;
					leak_before += ci.leakage; leak_after += ci.leakage;
					continue;
				}
				bool has_rn = !fb.rn_pin.empty();
				RTLIL::SigBit rn_b = RTLIL::S1;
				if (has_rn) {
					RTLIL::IdString rp = mod->twines().add("\\" + fb.rn_pin);
					if (!c->hasPort(rp)) { wrapper_cells.insert(ci.name); continue; }
					rn_b = sigmap(c->getPort(rp))[0];
				}
				FfInst inst;
				inst.cell = c;
				inst.info = &ci;
				inst.clk = sigmap(c->getPort(cp))[0];
				inst.d = sigmap(c->getPort(dp))[0];
				inst.q = sigmap(c->getPort(qp))[0];
				inst.q_inv = fb.q_inv;
				inst.has_rn = has_rn;
				inst.rn_al = fb.rn_active_low;
				inst.rn = rn_b;
				if (!get_attr_double(c, "phoenix_x_um", inst.x)) inst.x = (fallback_idx % 8) * 1.5;
				if (!get_attr_double(c, "phoenix_y_um", inst.y)) inst.y = (fallback_idx / 8) * 1.5;
				++fallback_idx;

				++single_ffs_before;
				clk_pins_before += 1;
				clk_cap_before += ci.clk_cap;
				area_before += ci.area_um2;
				leak_before += ci.leakage;

				if (slack_guard_ps > 0.0 && est_slack.count(c) && est_slack.at(c) < slack_guard_ps) {
					++single_ffs_after;
					clk_pins_after += 1;
					clk_cap_after += ci.clk_cap;
					area_after += ci.area_um2;
					leak_after += ci.leakage;
					wrapper_cells.insert(ci.name);
					continue;
				}
				groups[GroupKey{inst.clk, inst.has_rn, inst.rn_al, inst.rn}].push_back(inst);
			}

			auto bind_mb_q = [&](RTLIL::Cell *mbc, const std::string &mb_q_pin, const FfInst &fi) {
				RTLIL::IdString qp = mod->twines().add("\\" + mb_q_pin);
				if (!fi.q_inv) {
					mbc->setPort(qp, fi.q);
					return;
				}
				RTLIL::Wire *qw = mod->addWire(mod->twines().add(stringf("\\phx_mbff_qinv_%d", gen_id)), 1);
				RTLIL::Cell *ic = mod->addCell(mod->twines().add(stringf("\\phx_mbff_inv_%d", gen_id++)),
				                               mod->twines().add("\\" + inv_cell->name));
				ic->setPort(mod->twines().add("\\" + inv_in_pin), qw);
				ic->setPort(mod->twines().add("\\" + inv_out_pin), fi.q);
				mbc->setPort(qp, qw);
			};

			auto dist_xy = [](const FfInst &a, const FfInst &b) {
				return std::hypot(a.x - b.x, a.y - b.y);
			};

			for (auto &gkv : groups) {
				const GroupKey &gk = gkv.first;
				auto &list = gkv.second;
				const SpLibCell *mb4 = best_ff.count({4, gk.has_rn, gk.rn_al}) ? best_ff.at({4, gk.has_rn, gk.rn_al}) : nullptr;
				const SpLibCell *mb2 = best_ff.count({2, gk.has_rn, gk.rn_al}) ? best_ff.at({2, gk.has_rn, gk.rn_al}) : nullptr;

				if (mb4 != nullptr) {
					while (true) {
						std::vector<int> best_quad;
						double best_cost = std::numeric_limits<double>::infinity();
						for (size_t i = 0; i < list.size(); ++i) {
							if (list[i].used) continue;
							std::vector<std::pair<double, int>> nbrs;
							for (size_t j = 0; j < list.size(); ++j) {
								if (j == i || list[j].used) continue;
								double d = dist_xy(list[i], list[j]);
								if (d <= max_dist_um) nbrs.push_back({d, static_cast<int>(j)});
							}
							if (nbrs.size() < 3) continue;
							std::sort(nbrs.begin(), nbrs.end());
							std::vector<int> quad = {static_cast<int>(i), nbrs[0].second, nbrs[1].second, nbrs[2].second};
							double diam = 0.0, cost = 0.0;
							for (int a = 0; a < 4; ++a)
								for (int b = a + 1; b < 4; ++b) {
									double dd = dist_xy(list[quad[a]], list[quad[b]]);
									diam = std::max(diam, dd);
									cost += dd;
								}
							if (diam <= max_dist_um && cost < best_cost) {
								best_cost = cost;
								best_quad = quad;
							}
						}
						if (best_quad.empty()) break;

						double cx = 0.0, cy = 0.0;
						for (int idx : best_quad) { cx += list[idx].x; cy += list[idx].y; list[idx].used = true; }
						cx /= 4.0; cy /= 4.0;

						RTLIL::Cell *nc = mod->addCell(mod->twines().add(stringf("\\phx_mbff4_%d", gen_id++)),
						                               mod->twines().add("\\" + mb4->name));
						nc->setPort(mod->twines().add("\\" + mb4->ff_bits[0].clk_pin), gk.clk);
						if (gk.has_rn) nc->setPort(mod->twines().add("\\" + mb4->ff_bits[0].rn_pin), gk.rn);
						for (int b = 0; b < 4; ++b) {
							nc->setPort(mod->twines().add("\\" + mb4->ff_bits[b].d_pin), list[best_quad[b]].d);
							bind_mb_q(nc, mb4->ff_bits[b].q_pin, list[best_quad[b]]);
							mod->remove(list[best_quad[b]].cell);
						}
						set_attr_double(nc, "phoenix_x_um", cx);
						set_attr_double(nc, "phoenix_y_um", cy);
						wrapper_cells.insert(mb4->name);
						++mbff4_created;
						clk_pins_after += 1;
						clk_cap_after += mb4->clk_cap;
						area_after += mb4->area_um2;
						leak_after += mb4->leakage;
					}
				}

				if (mb2 != nullptr) {
					while (true) {
						int bi = -1, bj = -1;
						double best_d = max_dist_um + 1e-9;
						for (size_t i = 0; i < list.size(); ++i) {
							if (list[i].used) continue;
							for (size_t j = i + 1; j < list.size(); ++j) {
								if (list[j].used) continue;
								double d = dist_xy(list[i], list[j]);
								if (d < best_d) { best_d = d; bi = static_cast<int>(i); bj = static_cast<int>(j); }
							}
						}
						if (bi < 0) break;
						list[bi].used = true;
						list[bj].used = true;
						double cx = 0.5 * (list[bi].x + list[bj].x);
						double cy = 0.5 * (list[bi].y + list[bj].y);

						RTLIL::Cell *nc = mod->addCell(mod->twines().add(stringf("\\phx_mbff2_%d", gen_id++)),
						                               mod->twines().add("\\" + mb2->name));
						nc->setPort(mod->twines().add("\\" + mb2->ff_bits[0].clk_pin), gk.clk);
						if (gk.has_rn) nc->setPort(mod->twines().add("\\" + mb2->ff_bits[0].rn_pin), gk.rn);
						nc->setPort(mod->twines().add("\\" + mb2->ff_bits[0].d_pin), list[bi].d);
						bind_mb_q(nc, mb2->ff_bits[0].q_pin, list[bi]);
						nc->setPort(mod->twines().add("\\" + mb2->ff_bits[1].d_pin), list[bj].d);
						bind_mb_q(nc, mb2->ff_bits[1].q_pin, list[bj]);
						mod->remove(list[bi].cell);
						mod->remove(list[bj].cell);
						set_attr_double(nc, "phoenix_x_um", cx);
						set_attr_double(nc, "phoenix_y_um", cy);
						wrapper_cells.insert(mb2->name);
						++mbff2_created;
						clk_pins_after += 1;
						clk_cap_after += mb2->clk_cap;
						area_after += mb2->area_um2;
						leak_after += mb2->leakage;
					}
				}

				for (const auto &f : list) {
					if (f.used) continue;
					++single_ffs_after;
					clk_pins_after += 1;
					clk_cap_after += f.info->clk_cap;
					area_after += f.info->area_um2;
					leak_after += f.info->leakage;
					wrapper_cells.insert(f.info->name);
				}
			}

			// Ensure every sequential cell remaining in mod has a wrapper emitted
			for (auto *c : mod->cells()) {
				auto it = lib.cells.find(unquote_id(c->type.str()));
				if (it != lib.cells.end() && it->second.is_seq) wrapper_cells.insert(it->second.name);
			}

			auto &mon = get_or_install_monitor(design);
			mon.bump_module(mod);
		}

		// Emit exact behavioral Verilog simulation wrappers for formal equiv_induct
		if (!sim_wrappers_path.empty()) {
			std::ostringstream vs;
			for (const auto &cname : wrapper_cells) {
				auto it = lib.cells.find(cname);
				if (it == lib.cells.end()) continue;
				const auto &c = it->second;
				std::vector<std::string> ports = c.inputs;
				ports.insert(ports.end(), c.outputs.begin(), c.outputs.end());
				vs << "module " << c.name << "(";
				for (size_t i = 0; i < ports.size(); ++i) vs << (i ? ", " : "") << ports[i];
				vs << ");\n";
				if (!c.inputs.empty()) {
					vs << "  input ";
					for (size_t i = 0; i < c.inputs.size(); ++i) vs << (i ? ", " : "") << c.inputs[i];
					vs << ";\n";
				}
				if (!c.outputs.empty()) {
					vs << "  output ";
					for (size_t i = 0; i < c.outputs.size(); ++i) vs << (i ? ", " : "") << c.outputs[i];
					vs << ";\n";
				}
				for (size_t b = 0; b < c.ff_bits.size(); ++b) {
					const auto &fb = c.ff_bits[b];
					std::string iq = "iq" + std::to_string(b);
					vs << "  reg " << iq << ";\n";
					std::string clk_edge = fb.clk_neg ? ("negedge " + fb.clk_pin) : ("posedge " + fb.clk_pin);
					if (!fb.rn_pin.empty() && !fb.sn_pin.empty()) {
						std::string r_edge = fb.rn_active_low ? ("negedge " + fb.rn_pin) : ("posedge " + fb.rn_pin);
						std::string r_cond = fb.rn_active_low ? ("!" + fb.rn_pin) : fb.rn_pin;
						std::string s_edge = fb.sn_active_low ? ("negedge " + fb.sn_pin) : ("posedge " + fb.sn_pin);
						std::string s_cond = fb.sn_active_low ? ("!" + fb.sn_pin) : fb.sn_pin;
						vs << "  always @(" << clk_edge << " or " << r_edge << " or " << s_edge << ") begin\n"
						   << "    if (" << r_cond << ") " << iq << " <= 1'b0;\n"
						   << "    else if (" << s_cond << ") " << iq << " <= 1'b1;\n"
						   << "    else " << iq << " <= " << fb.d_pin << ";\n"
						   << "  end\n";
					} else if (!fb.rn_pin.empty()) {
						std::string edge = fb.rn_active_low ? ("negedge " + fb.rn_pin) : ("posedge " + fb.rn_pin);
						std::string cond = fb.rn_active_low ? ("!" + fb.rn_pin) : fb.rn_pin;
						vs << "  always @(" << clk_edge << " or " << edge << ") begin\n"
						   << "    if (" << cond << ") " << iq << " <= 1'b0;\n"
						   << "    else " << iq << " <= " << fb.d_pin << ";\n"
						   << "  end\n";
					} else if (!fb.sn_pin.empty()) {
						std::string edge = fb.sn_active_low ? ("negedge " + fb.sn_pin) : ("posedge " + fb.sn_pin);
						std::string cond = fb.sn_active_low ? ("!" + fb.sn_pin) : fb.sn_pin;
						vs << "  always @(" << clk_edge << " or " << edge << ") begin\n"
						   << "    if (" << cond << ") " << iq << " <= 1'b1;\n"
						   << "    else " << iq << " <= " << fb.d_pin << ";\n"
						   << "  end\n";
					} else {
						vs << "  always @(" << clk_edge << ") " << iq << " <= " << fb.d_pin << ";\n";
					}
					vs << "  assign " << fb.q_pin << " = " << (fb.q_inv ? "~" : "") << iq << ";\n";
					for (const auto &op : c.outputs) {
						if (op == fb.q_pin) continue;
						auto oit = c.out_fn.find(op);
						if (oit == c.out_fn.end()) continue;
						std::string fn = strip_ws_parens(oit->second);
						if (fn.find("IQN") != std::string::npos || fn.starts_with("!")) {
							vs << "  assign " << op << " = ~" << iq << ";\n";
						} else if (fn.find("IQ") != std::string::npos && c.ff_bits.size() == 1) {
							vs << "  assign " << op << " = " << iq << ";\n";
						}
					}
				}
				vs << "endmodule\n\n";
			}
			std::ofstream ofs(sim_wrappers_path, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_mbff: cannot write sim wrappers '%s'.\n", sim_wrappers_path.c_str());
			ofs << vs.str();
		}

		auto pct_red = [](double before, double after) -> double {
			if (before <= 1e-12) return 0.0;
			return 100.0 * (before - after) / before;
		};
		double clk_pin_red = pct_red(clk_pins_before, clk_pins_after);
		double clk_cap_red = pct_red(clk_cap_before, clk_cap_after);
		double area_red = pct_red(area_before, area_after);
		double leak_red = pct_red(leak_before, leak_after);

		log("phoenix_mbff: 1b_before=%d mbff2=%d mbff4=%d debanked=%d clk_pins=%d->%d (%.1f%%) clk_cap_red=%.1f%% area_red=%.1f%% leak_red=%.1f%%\n",
		    single_ffs_before, mbff2_created, mbff4_created, mbffs_debanked,
		    clk_pins_before, clk_pins_after, clk_pin_red, clk_cap_red, area_red, leak_red);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.mbff.v1\",\n"
			    << "  \"single_ffs_before\": " << single_ffs_before << ",\n"
			    << "  \"single_ffs_after\": " << single_ffs_after << ",\n"
			    << "  \"mbff2_created\": " << mbff2_created << ",\n"
			    << "  \"mbff4_created\": " << mbff4_created << ",\n"
			    << "  \"mbffs_debanked\": " << mbffs_debanked << ",\n"
			    << "  \"clock_pins_before\": " << clk_pins_before << ",\n"
			    << "  \"clock_pins_after\": " << clk_pins_after << ",\n"
			    << "  \"clock_pin_count_reduction_pct\": " << clk_pin_red << ",\n"
			    << "  \"clock_cap_before\": " << clk_cap_before << ",\n"
			    << "  \"clock_cap_after\": " << clk_cap_after << ",\n"
			    << "  \"clock_cap_reduction_pct\": " << clk_cap_red << ",\n"
			    << "  \"ff_area_before\": " << area_before << ",\n"
			    << "  \"ff_area_after\": " << area_after << ",\n"
			    << "  \"ff_area_reduction_pct\": " << area_red << ",\n"
			    << "  \"ff_leakage_before\": " << leak_before << ",\n"
			    << "  \"ff_leakage_after\": " << leak_after << ",\n"
			    << "  \"ff_leakage_reduction_pct\": " << leak_red << "\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_mbff: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixMbffPass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
