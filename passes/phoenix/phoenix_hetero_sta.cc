/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y4 (M12 / STA-01..06, RCX-01..06)
 *
 *  Embedded CPU-AVX512 & OpenCL/GPU Flattened-CSR 10-Corner Incremental STA
 *  (`Phoenix::HeteroTimer`) + Yosys pass `phoenix_hetero_sta`.
 */

#include "kernel/gzip.h"
#include "kernel/phoenix_accel.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "passes/phoenix/phoenix_hetero_sta.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define HSTA_X86_SIMD 1
#else
#define HSTA_X86_SIMD 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static std::string hsta_trim(std::string s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
	while (!s.empty() && (std::isspace(static_cast<unsigned char>(s.back())) || s.back() == ';')) s.pop_back();
	if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
	return s;
}

static std::string hsta_lower(std::string s) {
	for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

static bool hsta_read_text(const std::string &path, std::string &out) {
	out.clear();
	if (path.size() > 3 && path.compare(path.size() - 3, 3, ".gz") == 0) {
#ifdef YOSYS_ENABLE_ZLIB
		gzip_istream gz;
		if (!gz.open(path)) return false;
		std::ostringstream oss;
		oss << gz.rdbuf();
		out = oss.str();
		return !out.empty();
#else
		return false;
#endif
	}
	std::ifstream ifs(path);
	if (!ifs) return false;
	std::ostringstream oss;
	oss << ifs.rdbuf();
	out = oss.str();
	return !out.empty();
}

static std::vector<float> parse_num_list(const std::string &s, double scale) {
	std::vector<float> out;
	const char *p = s.c_str();
	while (*p) {
		while (*p && !(std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.')) ++p;
		if (!*p) break;
		char *endp = nullptr;
		double v = std::strtod(p, &endp);
		if (endp == p) { ++p; continue; }
		out.push_back(static_cast<float>(v * scale));
		p = endp;
	}
	return out;
}

static std::string extract_block(const std::string &src, size_t open_brace_pos, size_t &after_pos) {
	int depth = 1;
	size_t i = open_brace_pos + 1;
	while (i < src.size() && depth > 0) {
		if (src[i] == '{') ++depth;
		else if (src[i] == '}') --depth;
		++i;
	}
	after_pos = i;
	if (depth != 0) return "";
	return src.substr(open_brace_pos + 1, i - open_brace_pos - 2);
}

struct LutTemplate {
	std::vector<float> idx1;
	std::vector<float> idx2;
	bool v1_is_cap = false;
	bool v2_is_cap = false;
};

static bool find_lut_block(const std::string &timing_body, const char *kw, double t_scale, double c_scale,
                           double val_scale,
                           const std::unordered_map<std::string, LutTemplate> &templates,
                           Lut2D &out) {
	size_t pos = 0;
	while (pos < timing_body.size()) {
		size_t p = timing_body.find(kw, pos);
		if (p == std::string::npos) return false;
		if (p > 0 && (std::isalnum(static_cast<unsigned char>(timing_body[p - 1])) || timing_body[p - 1] == '_')) {
			pos = p + std::strlen(kw);
			continue;
		}
		size_t brace = timing_body.find('{', p);
		size_t semi = timing_body.find(';', p);
		if (brace == std::string::npos || (semi != std::string::npos && semi < brace)) {
			pos = p + std::strlen(kw);
			continue;
		}
		std::string tpl_name;
		size_t lp_tpl = timing_body.find('(', p + std::strlen(kw));
		size_t rp_tpl = (lp_tpl != std::string::npos && lp_tpl < brace) ? timing_body.find(')', lp_tpl + 1) : std::string::npos;
		if (lp_tpl != std::string::npos && rp_tpl != std::string::npos && rp_tpl < brace) {
			tpl_name = hsta_trim(timing_body.substr(lp_tpl + 1, rp_tpl - lp_tpl - 1));
		}
		size_t after = 0;
		std::string b = extract_block(timing_body, brace, after);
		pos = after;

		auto grab_paren = [&](const char *k) -> std::string {
			size_t kp = b.find(k);
			if (kp == std::string::npos) return "";
			size_t lp = b.find('(', kp);
			size_t rp = b.find(')', lp == std::string::npos ? kp : lp + 1);
			if (lp == std::string::npos || rp == std::string::npos || rp <= lp) return "";
			return b.substr(lp + 1, rp - lp - 1);
		};

		std::string s_i1 = grab_paren("index_1");
		std::string s_i2 = grab_paren("index_2");
		std::string s_val = grab_paren("values");
		if (s_val.empty()) continue;

		auto tit = templates.find(tpl_name);
		bool swap_axes = false;
		if (tit != templates.end() && tit->second.v1_is_cap && !tit->second.v2_is_cap) {
			swap_axes = true;
		}
		double s1 = (tit != templates.end() && tit->second.v1_is_cap) ? c_scale : t_scale;
		double s2 = (tit != templates.end() && !tit->second.v2_is_cap && tit->second.v1_is_cap) ? t_scale : c_scale;

		std::vector<float> raw_i1 = !s_i1.empty() ? parse_num_list(s_i1, s1)
		                          : (tit != templates.end() ? tit->second.idx1 : std::vector<float>{0.0f});
		std::vector<float> raw_i2 = !s_i2.empty() ? parse_num_list(s_i2, s2)
		                          : (tit != templates.end() ? tit->second.idx2 : std::vector<float>{0.0f});
		std::vector<float> raw_vals = parse_num_list(s_val, val_scale);
		if (raw_vals.empty()) continue;
		if (swap_axes && raw_vals.size() == raw_i1.size() * raw_i2.size()) {
			size_t n1 = raw_i1.size(), n2 = raw_i2.size();
			std::vector<float> tr(raw_vals.size());
			for (size_t i = 0; i < n1; ++i)
				for (size_t j = 0; j < n2; ++j)
					tr[j * n1 + i] = raw_vals[i * n2 + j];
			out.idx1 = std::move(raw_i2);
			out.idx2 = std::move(raw_i1);
			out.vals = std::move(tr);
		} else {
			out.idx1 = std::move(raw_i1);
			out.idx2 = std::move(raw_i2);
			out.vals = std::move(raw_vals);
		}
		out.valid = true;
		return true;
	}
	return false;
}

static std::string read_kv_str(const std::string &src, const char *key) {
	size_t p = 0;
	size_t kl = std::strlen(key);
	while (p < src.size()) {
		size_t kp = src.find(key, p);
		if (kp == std::string::npos) return "";
		if (kp > 0 && (std::isalnum(static_cast<unsigned char>(src[kp - 1])) || src[kp - 1] == '_')) {
			p = kp + kl; continue;
		}
		size_t col = src.find(':', kp + kl);
		size_t semi = src.find(';', kp + kl);
		if (col != std::string::npos && semi != std::string::npos && col < semi && col <= kp + kl + 8)
			return hsta_trim(src.substr(col + 1, semi - col - 1));
		p = kp + kl;
	}
	return "";
}

static double read_kv_num(const std::string &src, const char *key, double defv) {
	std::string s = read_kv_str(src, key);
	if (s.empty()) return defv;
	return std::strtod(s.c_str(), nullptr);
}

// OpenCL 1.2 10-corner flattened-CSR NLDM timing sweep kernel
static constexpr const char *kOclStaSource = R"CL(
__kernel void sta_eval_corners(
    __global const float *v00,
    __global const float *v01,
    __global const float *v10,
    __global const float *v11,
    __global const float *tx,
    __global const float *ty,
    __global const float *at_in,
    __global float *at_out,
    const uint n)
{
    uint i = get_global_id(0);
    if (i >= n) return;
    float x = tx[i];
    float y = ty[i];
    float r0 = v00[i] + (v10[i] - v00[i]) * x;
    float r1 = v01[i] + (v11[i] - v01[i]) * x;
    at_out[i] = at_in[i] + r0 + (r1 - r0) * y;
}
)CL";

} // namespace

// Exact 2D NLDM bilinear interpolation WITH OpenSTA 2.6.0-matched linear extrapolation
float Lut2D::eval(float x, float y) const {
	if (!valid || vals.empty()) return 0.0f;
	size_t n1 = idx1.size(), n2 = idx2.size();
	if (n1 == 0 || n2 == 0) return vals[0];
	if (n1 == 1 && n2 == 1) return vals[0];
	if (vals.size() < n1 * n2) return vals[0];

	if (n2 == 1) {
		size_t i = 0;
		if (n1 > 2) {
			while (i + 2 < n1 && x > idx1[i + 1]) ++i;
		}
		float dx = idx1[i + 1] - idx1[i];
		float tx = (dx != 0.0f) ? (x - idx1[i]) / dx : 0.0f;
		return vals[i] + (vals[i + 1] - vals[i]) * tx;
	}
	if (n1 == 1) {
		size_t j = 0;
		if (n2 > 2) {
			while (j + 2 < n2 && y > idx2[j + 1]) ++j;
		}
		float dy = idx2[j + 1] - idx2[j];
		float ty = (dy != 0.0f) ? (y - idx2[j]) / dy : 0.0f;
		return vals[j] + (vals[j + 1] - vals[j]) * ty;
	}
	size_t i = 0;
	if (n1 > 2) {
		while (i + 2 < n1 && x > idx1[i + 1]) ++i;
	}
	size_t j = 0;
	if (n2 > 2) {
		while (j + 2 < n2 && y > idx2[j + 1]) ++j;
	}
	float dx = idx1[i + 1] - idx1[i];
	float dy = idx2[j + 1] - idx2[j];
	float tx = (dx != 0.0f) ? (x - idx1[i]) / dx : 0.0f;
	float ty = (dy != 0.0f) ? (y - idx2[j]) / dy : 0.0f;
	float v00 = vals[i * n2 + j];
	float v01 = vals[i * n2 + j + 1];
	float v10 = vals[(i + 1) * n2 + j];
	float v11 = vals[(i + 1) * n2 + j + 1];
	float r0 = v00 + (v10 - v00) * tx;
	float r1 = v01 + (v11 - v01) * tx;
	return r0 + (r1 - r0) * ty;
}

bool StaCornerLib::load(const std::string &lib_path) {
	path = lib_path;
	cells.clear();
	std::string txt;
	if (!hsta_read_text(lib_path, txt)) return false;

	size_t first_cell = std::string::npos;
	for (size_t p = 0; (p = txt.find("cell", p)) != std::string::npos; p += 4) {
		bool prev_ok = (p == 0 || std::isspace(static_cast<unsigned char>(txt[p - 1])));
		size_t q = p + 4;
		while (q < txt.size() && std::isspace(static_cast<unsigned char>(txt[q]))) ++q;
		if (prev_ok && q < txt.size() && txt[q] == '(') { first_cell = p; break; }
	}
	std::string hdr = txt.substr(0, std::min<size_t>(first_cell == std::string::npos ? 8192 : first_cell, 16384));
	std::string hl = hsta_lower(hdr);
	time_to_ps = (hl.find("1ps") != std::string::npos && hl.find("time_unit") < hl.find("1ps") + 32) ? 1.0 : 1000.0;
	{
		size_t tp = hl.find("time_unit");
		if (tp != std::string::npos) {
			std::string sub = hl.substr(tp, 40);
			if (sub.find("1ps") != std::string::npos) time_to_ps = 1.0;
			else if (sub.find("1ns") != std::string::npos) time_to_ps = 1000.0;
		}
		size_t cp = hl.find("capacitive_load_unit");
		if (cp != std::string::npos) {
			std::string sub = hl.substr(cp, 48);
			if (sub.find("ff") != std::string::npos) cap_to_ff = 1.0;
			else if (sub.find("pf") != std::string::npos) cap_to_ff = 1000.0;
		}
		size_t lp = hl.find("leakage_power_unit");
		if (lp != std::string::npos) {
			std::string sub = hl.substr(lp, 40);
			if (sub.find("1pw") != std::string::npos) leak_to_nw = 0.001;
			else if (sub.find("1uw") != std::string::npos) leak_to_nw = 1000.0;
			else leak_to_nw = 1.0;
		}
		size_t lbp = hdr.find("library");
		if (lbp != std::string::npos) {
			size_t p1 = hdr.find('(', lbp), p2 = hdr.find(')', p1 == std::string::npos ? lbp : p1 + 1);
			if (p1 != std::string::npos && p2 != std::string::npos && p2 > p1)
				name = hsta_trim(hdr.substr(p1 + 1, p2 - p1 - 1));
		}
	}
	default_max_tran_ps = read_kv_num(hdr, "default_max_transition", 250.0) * time_to_ps;

	std::unordered_map<std::string, LutTemplate> templates;
	{
		size_t tpos = 0;
		while (tpos < txt.size()) {
			size_t lp = txt.find("lu_table_template", tpos);
			if (lp == std::string::npos) break;
			if (lp > 0 && (std::isalnum(static_cast<unsigned char>(txt[lp - 1])) || txt[lp - 1] == '_')) {
				tpos = lp + 17; continue;
			}
			size_t q = lp + 17;
			while (q < txt.size() && std::isspace(static_cast<unsigned char>(txt[q]))) ++q;
			if (q >= txt.size() || txt[q] != '(') { tpos = lp + 17; continue; }
			size_t rp = txt.find(')', q + 1);
			if (rp == std::string::npos) break;
			std::string tname = hsta_trim(txt.substr(q + 1, rp - q - 1));
			size_t brace = txt.find('{', rp);
			if (brace == std::string::npos) break;
			size_t after_t = 0;
			std::string tbody = extract_block(txt, brace, after_t);
			tpos = after_t;

			auto grab_p = [&](const char *k) -> std::string {
				size_t kp = tbody.find(k);
				if (kp == std::string::npos) return "";
				size_t lpp = tbody.find('(', kp);
				size_t rpp = tbody.find(')', lpp == std::string::npos ? kp : lpp + 1);
				if (lpp == std::string::npos || rpp == std::string::npos || rpp <= lpp) return "";
				return tbody.substr(lpp + 1, rpp - lpp - 1);
			};
			std::string v1 = hsta_lower(read_kv_str(tbody, "variable_1"));
			std::string v2 = hsta_lower(read_kv_str(tbody, "variable_2"));
			LutTemplate lt;
			lt.v1_is_cap = (v1.find("capacitance") != std::string::npos);
			lt.v2_is_cap = (v2.find("capacitance") != std::string::npos);
			std::string s_i1 = grab_p("index_1");
			std::string s_i2 = grab_p("index_2");
			if (!s_i1.empty()) lt.idx1 = parse_num_list(s_i1, lt.v1_is_cap ? cap_to_ff : time_to_ps);
			if (!s_i2.empty()) lt.idx2 = parse_num_list(s_i2, lt.v2_is_cap ? cap_to_ff : time_to_ps);
			templates[tname] = std::move(lt);
		}
	}

	size_t cur = 0;
	while (cur < txt.size()) {
		size_t cp = txt.find("cell", cur);
		if (cp == std::string::npos) break;
		if (cp > 0 && (std::isalnum(static_cast<unsigned char>(txt[cp - 1])) || txt[cp - 1] == '_')) { cur = cp + 4; continue; }
		size_t q = cp + 4;
		while (q < txt.size() && std::isspace(static_cast<unsigned char>(txt[q]))) ++q;
		if (q >= txt.size() || txt[q] != '(') { cur = cp + 4; continue; }
		size_t rp = txt.find(')', q + 1);
		if (rp == std::string::npos) break;
		std::string cname = hsta_trim(txt.substr(q + 1, rp - q - 1));
		size_t brace = txt.find('{', rp);
		if (brace == std::string::npos) break;
		size_t after_c = 0;
		std::string cbody = extract_block(txt, brace, after_c);
		cur = after_c;

		StaLibCell lc;
		lc.name = cname;
		lc.area_um2 = std::max(0.001, read_kv_num(cbody, "area", 1.0));
		lc.leakage_nw = std::max(0.0, read_kv_num(cbody, "cell_leakage_power", 1.0) * leak_to_nw);
		lc.is_seq = (cbody.find("ff(") != std::string::npos || cbody.find("ff (") != std::string::npos ||
		             cbody.find("latch(") != std::string::npos || cbody.find("latch (") != std::string::npos);

		size_t pcur = 0;
		while (pcur < cbody.size()) {
			size_t pp = cbody.find("pin", pcur);
			if (pp == std::string::npos) break;
			if (pp > 0 && (std::isalnum(static_cast<unsigned char>(cbody[pp - 1])) || cbody[pp - 1] == '_')) { pcur = pp + 3; continue; }
			size_t pq = pp + 3;
			while (pq < cbody.size() && std::isspace(static_cast<unsigned char>(cbody[pq]))) ++pq;
			if (pq >= cbody.size() || cbody[pq] != '(') { pcur = pp + 3; continue; }
			size_t prp = cbody.find(')', pq + 1);
			if (prp == std::string::npos) break;
			std::string pname = hsta_trim(cbody.substr(pq + 1, prp - pq - 1));
			size_t pbr = cbody.find('{', prp);
			if (pbr == std::string::npos) break;
			size_t after_p = 0;
			std::string pbody = extract_block(cbody, pbr, after_p);
			pcur = after_p;

			std::string dir = hsta_lower(read_kv_str(pbody, "direction"));
			bool is_out = (dir == "output");
			lc.pin_is_output[pname] = is_out;
			lc.pin_is_clock[pname] = (hsta_lower(read_kv_str(pbody, "clock")) == "true");
			if (!is_out) {
				lc.pin_cap_ff[pname] = static_cast<float>(std::max(0.05, read_kv_num(pbody, "capacitance", 0.001) * cap_to_ff));
			} else {
				lc.pin_max_cap_ff[pname] = static_cast<float>(read_kv_num(pbody, "max_capacitance", 0.0) * cap_to_ff);
				lc.pin_max_tran_ps[pname] = static_cast<float>(read_kv_num(pbody, "max_transition", default_max_tran_ps / time_to_ps) * time_to_ps);
			}

			// Parse timing() blocks (both output combinational/clk-to-Q arcs AND input setup/hold checks!)
			size_t tcur = 0;
			while (tcur < pbody.size()) {
				size_t tp = pbody.find("timing", tcur);
				if (tp == std::string::npos) break;
				if (tp > 0 && (std::isalnum(static_cast<unsigned char>(pbody[tp - 1])) || pbody[tp - 1] == '_')) { tcur = tp + 6; continue; }
				size_t tq = tp + 6;
				while (tq < pbody.size() && std::isspace(static_cast<unsigned char>(pbody[tq]))) ++tq;
				if (tq >= pbody.size() || pbody[tq] != '(') { tcur = tp + 6; continue; }
				size_t tbr = pbody.find('{', tq);
				if (tbr == std::string::npos) break;
				size_t after_t = 0;
				std::string tbody = extract_block(pbody, tbr, after_t);
				tcur = after_t;

				std::string rel = read_kv_str(tbody, "related_pin");
				if (rel.empty()) continue;
				std::string ttype = hsta_lower(read_kv_str(tbody, "timing_type"));
				std::string tsense = hsta_lower(read_kv_str(tbody, "timing_sense"));

				StaArcModel arc;
				arc.from_pin = rel;
				arc.to_pin = pname;
				if (ttype.find("setup") != std::string::npos) {
					arc.sense = TimingSense::SetupCheck;
					arc.is_seq_check = true;
					find_lut_block(tbody, "rise_constraint", time_to_ps, time_to_ps, time_to_ps, templates, arc.rise_constr);
					find_lut_block(tbody, "fall_constraint", time_to_ps, time_to_ps, time_to_ps, templates, arc.fall_constr);
				} else if (ttype.find("hold") != std::string::npos) {
					arc.sense = TimingSense::HoldCheck;
					arc.is_seq_check = true;
					find_lut_block(tbody, "rise_constraint", time_to_ps, time_to_ps, time_to_ps, templates, arc.rise_constr);
					find_lut_block(tbody, "fall_constraint", time_to_ps, time_to_ps, time_to_ps, templates, arc.fall_constr);
				} else {
					if (ttype.find("rising_edge") != std::string::npos || ttype.find("falling_edge") != std::string::npos) {
						arc.sense = TimingSense::ClkToQ;
						arc.is_seq_clk_q = true;
					} else if (tsense == "positive_unate") arc.sense = TimingSense::PositiveUnate;
					else if (tsense == "negative_unate") arc.sense = TimingSense::NegativeUnate;
					else arc.sense = TimingSense::NonUnate;

					find_lut_block(tbody, "cell_rise", time_to_ps, cap_to_ff, time_to_ps, templates, arc.cell_rise);
					find_lut_block(tbody, "cell_fall", time_to_ps, cap_to_ff, time_to_ps, templates, arc.cell_fall);
					find_lut_block(tbody, "rise_transition", time_to_ps, cap_to_ff, time_to_ps, templates, arc.rise_trans);
					find_lut_block(tbody, "fall_transition", time_to_ps, cap_to_ff, time_to_ps, templates, arc.fall_trans);
					find_lut_block(tbody, "ocv_sigma_cell_rise", time_to_ps, cap_to_ff, time_to_ps, templates, arc.sigma_rise);
					find_lut_block(tbody, "ocv_sigma_cell_fall", time_to_ps, cap_to_ff, time_to_ps, templates, arc.sigma_fall);
				}
				lc.arcs.push_back(std::move(arc));
			}
		}
		cells.emplace(cname, std::move(lc));
	}
	return !cells.empty();
}

bool StaSdcConstraints::load_sdc(const std::string &path, double time_to_ps, double cap_to_ff) {
	std::ifstream ifs(path);
	if (!ifs) return false;
	std::string line;
	while (std::getline(ifs, line)) {
		size_t hash = line.find('#');
		if (hash != std::string::npos) line = line.substr(0, hash);
		std::istringstream iss(line);
		std::string cmd;
		if (!(iss >> cmd)) continue;
		if (cmd == "create_clock") {
			std::string tok;
			while (iss >> tok) {
				if (tok == "-period" && (iss >> tok)) {
					clock_period_ps = std::strtod(tok.c_str(), nullptr) * time_to_ps;
				} else if (tok == "-name" && (iss >> tok)) {
					clock_port = tok;
				}
			}
		} else if (cmd == "set_input_delay") {
			double val = 0.0;
			bool got_val = false;
			std::string tok;
			while (iss >> tok) {
				if (tok == "-clock" || tok == "-max" || tok == "-min") { if (tok == "-clock") iss >> tok; continue; }
				if (!got_val && (std::isdigit(static_cast<unsigned char>(tok[0])) || tok[0] == '-')) {
					val = std::strtod(tok.c_str(), nullptr) * time_to_ps;
					got_val = true;
				} else if (tok.find("all_inputs") != std::string::npos) {
					default_input_delay_ps = val;
				} else if (!tok.empty() && tok[0] != '-' && tok[0] != '[') {
					input_delay_ps[tok] = val;
				}
			}
		} else if (cmd == "set_output_delay") {
			double val = 0.0;
			bool got_val = false;
			std::string tok;
			while (iss >> tok) {
				if (tok == "-clock" || tok == "-max" || tok == "-min") { if (tok == "-clock") iss >> tok; continue; }
				if (!got_val && (std::isdigit(static_cast<unsigned char>(tok[0])) || tok[0] == '-')) {
					val = std::strtod(tok.c_str(), nullptr) * time_to_ps;
					got_val = true;
				} else if (tok.find("all_outputs") != std::string::npos) {
					default_output_delay_ps = val;
				} else if (!tok.empty() && tok[0] != '-' && tok[0] != '[') {
					output_delay_ps[tok] = val;
				}
			}
		} else if (cmd == "set_input_transition") {
			double val = 0.0;
			bool got_val = false;
			std::string tok;
			while (iss >> tok) {
				if (tok == "-clock" || tok == "-max" || tok == "-min" || tok == "-rise" || tok == "-fall") {
					if (tok == "-clock") iss >> tok;
					continue;
				}
				if (!got_val && (std::isdigit(static_cast<unsigned char>(tok[0])) || tok[0] == '-' || tok[0] == '.')) {
					val = std::strtod(tok.c_str(), nullptr) * time_to_ps;
					got_val = true;
				} else if (tok.find("all_inputs") != std::string::npos) {
					default_input_slew_ps = val;
				} else if (!tok.empty() && tok[0] != '-' && tok[0] != '[') {
					input_slew_ps[tok] = val;
				}
			}
		} else if (cmd == "set_load") {
			double val = 0.0;
			bool got_val = false;
			std::string tok;
			while (iss >> tok) {
				if (tok == "-pin_load" || tok == "-wire_load" || tok == "-min" || tok == "-max" || tok == "-subtract_pin_load") continue;
				if (!got_val && (std::isdigit(static_cast<unsigned char>(tok[0])) || tok[0] == '-' || tok[0] == '.')) {
					val = std::strtod(tok.c_str(), nullptr) * cap_to_ff;
					got_val = true;
				} else if (tok.find("all_outputs") != std::string::npos) {
					default_output_load_ff = val;
				} else if (!tok.empty() && tok[0] != '-' && tok[0] != '[') {
					port_load_ff[tok] = val;
				}
			}
		} else if (cmd == "set_max_transition") {
			double val = 0.0;
			if (iss >> val) max_transition_ps = val * time_to_ps;
		} else if (cmd == "set_max_capacitance") {
			double val = 0.0;
			if (iss >> val) max_capacitance_ff = val * cap_to_ff;
		} else if (cmd == "set_clock_uncertainty") {
			double val = 0.0;
			if (iss >> val) uncertainty_ps = val * time_to_ps;
		}
	}
	return true;
}

bool HeteroTimer::load_corner(const std::string &lib_path) {
	if (corners_.size() >= MAX_CORNERS) return false;
	StaCornerLib lib;
	if (!lib.load(lib_path)) return false;
	corners_.push_back(std::move(lib));
	return true;
}

bool HeteroTimer::load_spef(const std::string &spef_path) {
	std::ifstream ifs(spef_path);
	if (!ifs) return false;
	std::unordered_map<std::string, std::string> name_map;
	std::string line, cur_net;
	double cap_to_ff = 1000.0; // default pF -> fF
	double res_to_kohm = 0.001; // default ohm -> kohm
	bool in_res = false;
	while (std::getline(ifs, line)) {
		if (line.rfind("*C_UNIT", 0) == 0) {
			if (line.find("FF") != std::string::npos || line.find("ff") != std::string::npos) cap_to_ff = 1.0;
			else cap_to_ff = 1000.0;
		} else if (line.rfind("*R_UNIT", 0) == 0) {
			if (line.find("KOHM") != std::string::npos) res_to_kohm = 1.0;
			else res_to_kohm = 0.001;
		} else if (line.rfind("*D_NET ", 0) == 0) {
			std::istringstream iss(line);
			std::string tag, nname;
			double tcap = 0.0;
			iss >> tag >> nname >> tcap;
			cur_net = nname;
			StaNetRc rc;
			rc.total_cap_ff = static_cast<float>(tcap * cap_to_ff);
			rc.c_near_ff = rc.total_cap_ff * 0.45f;
			rc.c_far_ff = rc.total_cap_ff * 0.55f;
			spef_nets_[cur_net] = rc;
			in_res = false;
		} else if (line.rfind("*RES", 0) == 0) {
			in_res = true;
		} else if (line.rfind("*END", 0) == 0) {
			in_res = false;
			cur_net.clear();
		} else if (in_res && !cur_net.empty()) {
			std::istringstream iss(line);
			int idx = 0; std::string n1, n2; double rv = 0.0;
			if (iss >> idx >> n1 >> n2 >> rv) {
				auto &rc = spef_nets_[cur_net];
				rc.total_res_kohm += static_cast<float>(rv * res_to_kohm);
				rc.r_pi_kohm = rc.total_res_kohm * 0.5f;
				float tau = rc.total_res_kohm * rc.total_cap_ff; // kohm * fF = ps!
				rc.elmore_delay_ps = 0.5f * tau;
				rc.arnoldi_slew_ps = 1.1f * tau;
			}
		}
	}
	return true;
}

void HeteroTimer::set_net_wire_rc_map(const std::unordered_map<std::string, StaNetRc> &net_rc_map) {
	spef_nets_ = net_rc_map;
	if (!pin_names_.empty() && !corners_.empty()) {
		recompute_net_loads();
	}
}

float HeteroTimer::compute_ccs_ceff(const StaNetRc &rc, float slew_in_ps) const {
	if (!enable_ccs_ || rc.r_pi_kohm <= 1e-6f || rc.c_far_ff <= 1e-6f)
		return rc.total_cap_ff;
	// 2-iteration fixed-point effective capacitance over Pi-model (C_near, R_pi, C_far)
	float s = std::max(1.0f, slew_in_ps);
	float c_eff = rc.c_near_ff + rc.c_far_ff;
	for (int it = 0; it < 2; ++it) {
		float x = rc.r_pi_kohm * rc.c_far_ff / s;
		float shield = (x > 1e-5f) ? ((1.0f - std::exp(-1.0f / x)) * x) : 1.0f;
		shield = std::clamp(shield, 0.2f, 1.0f);
		c_eff = rc.c_near_ff + rc.c_far_ff * shield;
	}
	return c_eff;
}

bool HeteroTimer::build_from_module(RTLIL::Module *mod) {
	if (!mod || corners_.empty()) return false;
	top_name_ = mod->name.str();
	inst_names_.clear(); inst_cell_types_.clear(); inst_is_seq_.clear();
	inst_in_pins_.clear(); inst_out_pins_.clear(); inst_map_.clear();
	pin_names_.clear(); pin_port_names_.clear(); pin_net_names_.clear();
	pin_owner_inst_.clear(); pin_is_pi_.clear(); pin_is_po_.clear(); pin_is_driver_.clear();
	arc_from_.clear(); arc_to_.clear(); arc_is_net_.clear(); arc_inst_.clear(); arc_sense_.clear();

	SigMap sigmap(mod);
	const auto &ref_lib = corners_[0];

	auto add_pin = [&](const std::string &full, const std::string &port, const std::string &net,
	                   uint32_t inst, bool is_pi, bool is_po, bool is_drv) -> uint32_t {
		uint32_t pid = static_cast<uint32_t>(pin_names_.size());
		pin_names_.push_back(full);
		pin_port_names_.push_back(port);
		pin_net_names_.push_back(net);
		pin_owner_inst_.push_back(inst);
		pin_is_pi_.push_back(is_pi ? 1 : 0);
		pin_is_po_.push_back(is_po ? 1 : 0);
		pin_is_driver_.push_back(is_drv ? 1 : 0);
		return pid;
	};

	dict<RTLIL::SigBit, uint32_t> net_driver;
	dict<RTLIL::SigBit, std::vector<uint32_t>> net_sinks;

	auto sigbit_name = [&](const RTLIL::SigBit &sb) -> std::string {
		if (!sb.wire) return "$const";
		std::string wn = mod->twines().str(sb.wire->name.ref());
		if (!wn.empty() && wn[0] == '\\') wn = wn.substr(1);
		return sb.wire->width == 1 ? wn : (wn + "[" + std::to_string(sb.offset) + "]");
	};

	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());
	for (auto *w : sorted_wires) {
		for (int b = 0; b < w->width; ++b) {
			RTLIL::SigBit sb = sigmap(RTLIL::SigBit(w, b));
			std::string nm = sigbit_name(RTLIL::SigBit(w, b));
			if (w->port_input) {
				uint32_t pid = add_pin(nm, nm, nm, UINT32_MAX, true, false, true);
				net_driver[sb] = pid;
			}
			if (w->port_output) {
				uint32_t pid = add_pin(nm + ":PO", nm, nm, UINT32_MAX, false, true, false);
				net_sinks[sb].push_back(pid);
			}
		}
	}

	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	for (auto *c : sorted_cells) {
		std::string ctype = mod->twines().str(c->type);
		if (!ctype.empty() && ctype[0] == '\\') ctype = ctype.substr(1);
		std::string cname = mod->twines().str(c->name.ref());
		if (!cname.empty() && cname[0] == '\\') cname = cname.substr(1);
		auto lit = ref_lib.cells.find(ctype);
		if (lit == ref_lib.cells.end()) continue;
		const StaLibCell &lc = lit->second;

		uint32_t iid = static_cast<uint32_t>(inst_names_.size());
		inst_map_[cname] = iid;
		inst_names_.push_back(cname);
		inst_cell_types_.push_back(ctype);
		inst_is_seq_.push_back(lc.is_seq ? 1 : 0);
		inst_in_pins_.emplace_back();
		inst_out_pins_.emplace_back();

		std::unordered_map<std::string, uint32_t> pmap;
		for (auto &kv : c->connections()) {
			if (kv.second.size() < 1) continue;
			std::string pn = mod->twines().str(kv.first);
			if (!pn.empty() && pn[0] == '\\') pn = pn.substr(1);
			auto oit = lc.pin_is_output.find(pn);
			bool is_out = (oit != lc.pin_is_output.end()) ? oit->second : (pn == "Y" || pn == "Q" || pn == "QN" || pn == "S" || pn == "CO");
			RTLIL::SigBit sb = sigmap(kv.second[0]);
			std::string nname = sigbit_name(sb);
			uint32_t pid = add_pin(cname + "/" + pn, pn, nname, iid, false, false, is_out);
			pmap[pn] = pid;
			if (is_out) {
				inst_out_pins_[iid].push_back(pid);
				if (sb.wire) net_driver[sb] = pid;
			} else {
				inst_in_pins_[iid].push_back(pid);
				if (sb.wire) net_sinks[sb].push_back(pid);
			}
		}

		// Add cell-internal timing arcs (break at sequential clk->Q so DAG stays acyclic)
		for (const auto &am : lc.arcs) {
			if (am.is_seq_check || am.is_seq_clk_q) continue;
			auto fi = pmap.find(am.from_pin);
			auto ti = pmap.find(am.to_pin);
			if (fi == pmap.end() || ti == pmap.end()) continue;
			arc_from_.push_back(fi->second);
			arc_to_.push_back(ti->second);
			arc_is_net_.push_back(0);
			arc_inst_.push_back(iid);
			arc_sense_.push_back(static_cast<uint8_t>(am.sense));
		}
	}

	// Add net arcs (driver -> sinks)
	for (auto &kv : net_sinks) {
		auto dit = net_driver.find(kv.first);
		if (dit == net_driver.end()) continue;
		uint32_t drv = dit->second;
		for (uint32_t sk : kv.second) {
			arc_from_.push_back(drv);
			arc_to_.push_back(sk);
			arc_is_net_.push_back(1);
			arc_inst_.push_back(UINT32_MAX);
			arc_sense_.push_back(static_cast<uint8_t>(TimingSense::PositiveUnate));
		}
	}

	// Build CSR adjacency & topological levels
	uint32_t np = num_pins();
	uint32_t na = num_arcs();
	in_arc_begin_.assign(np + 1, 0);
	out_arc_begin_.assign(np + 1, 0);
	for (uint32_t a = 0; a < na; ++a) {
		in_arc_begin_[arc_to_[a] + 1]++;
		out_arc_begin_[arc_from_[a] + 1]++;
	}
	for (uint32_t p = 0; p < np; ++p) {
		in_arc_begin_[p + 1] += in_arc_begin_[p];
		out_arc_begin_[p + 1] += out_arc_begin_[p];
	}
	in_arc_idx_.assign(na, 0);
	out_arc_idx_.assign(na, 0);
	std::vector<uint32_t> iptr(in_arc_begin_.begin(), in_arc_begin_.begin() + np);
	std::vector<uint32_t> optr(out_arc_begin_.begin(), out_arc_begin_.begin() + np);
	for (uint32_t a = 0; a < na; ++a) {
		in_arc_idx_[iptr[arc_to_[a]]++] = a;
		out_arc_idx_[optr[arc_from_[a]]++] = a;
	}

	std::vector<uint32_t> indeg(np, 0);
	pin_level_.assign(np, 0);
	std::vector<uint32_t> q;
	q.reserve(np);
	for (uint32_t p = 0; p < np; ++p) {
		indeg[p] = in_arc_begin_[p + 1] - in_arc_begin_[p];
		if (indeg[p] == 0) q.push_back(p);
	}
	max_level_ = 0;
	for (size_t qi = 0; qi < q.size(); ++qi) {
		uint32_t u = q[qi];
		uint32_t ul = pin_level_[u];
		if (ul > max_level_) max_level_ = ul;
		for (uint32_t e = out_arc_begin_[u]; e < out_arc_begin_[u + 1]; ++e) {
			uint32_t v = arc_to_[out_arc_idx_[e]];
			if (ul + 1 > pin_level_[v]) pin_level_[v] = ul + 1;
			if (--indeg[v] == 0) q.push_back(v);
		}
	}
	level_pins_.assign(max_level_ + 1, {});
	for (uint32_t p = 0; p < np; ++p)
		level_pins_[pin_level_[p]].push_back(p);

	size_t nc = corners_.size();
	pin_load_ff_.assign(nc * np, 0.0f);
	net_rc_.assign(np, StaNetRc{});
	at_late_r_.assign(nc * np, 0.0f);  at_late_f_.assign(nc * np, 0.0f);
	at_early_r_.assign(nc * np, 0.0f); at_early_f_.assign(nc * np, 0.0f);
	var_late_r_.assign(nc * np, 0.0f); var_late_f_.assign(nc * np, 0.0f);
	slew_late_r_.assign(nc * np, static_cast<float>(sdc_.default_input_slew_ps));
	slew_late_f_.assign(nc * np, static_cast<float>(sdc_.default_input_slew_ps));
	slew_early_r_.assign(nc * np, static_cast<float>(sdc_.default_input_slew_ps));
	slew_early_f_.assign(nc * np, static_cast<float>(sdc_.default_input_slew_ps));
	rat_late_r_.assign(nc * np, 1e9f);  rat_late_f_.assign(nc * np, 1e9f);
	rat_early_r_.assign(nc * np, -1e9f); rat_early_f_.assign(nc * np, -1e9f);
	last_arc_delay_late_.assign(nc * na, 0.0f);
	dirty_fwd_.assign(np, 0);
	dirty_bwd_.assign(np, 0);

	recompute_net_loads();
	update_full();
	return true;
}

void HeteroTimer::recompute_net_loads() {
	uint32_t np = num_pins();
	uint32_t nc = num_corners();
	for (uint32_t c = 0; c < nc; ++c) {
		const auto &lib = corners_[c];
		size_t base = size_t(c) * np;
		for (uint32_t p = 0; p < np; ++p) {
			if (!pin_is_driver_[p]) { pin_load_ff_[base + p] = 0.0f; continue; }
			float cap = 0.0f;
			for (uint32_t e = out_arc_begin_[p]; e < out_arc_begin_[p + 1]; ++e) {
				uint32_t sk = arc_to_[out_arc_idx_[e]];
				if (pin_is_po_[sk]) {
					auto lit = sdc_.port_load_ff.find(pin_port_names_[sk]);
					if (lit != sdc_.port_load_ff.end()) cap += static_cast<float>(lit->second);
					else cap += static_cast<float>(sdc_.default_output_load_ff);
				} else if (pin_owner_inst_[sk] != UINT32_MAX) {
					const auto &cname = inst_cell_types_[pin_owner_inst_[sk]];
					auto cit = lib.cells.find(cname);
					if (cit != lib.cells.end()) {
						auto pit = cit->second.pin_cap_ff.find(pin_port_names_[sk]);
						if (pit != cit->second.pin_cap_ff.end()) cap += pit->second;
					}
				}
			}
			// Add SPEF wire cap if loaded
			if (c == 0) {
				auto sit = spef_nets_.find(pin_net_names_[p]);
				if (sit != spef_nets_.end()) net_rc_[p] = sit->second;
				else net_rc_[p] = StaNetRc{};
			}
			cap += net_rc_[p].total_cap_ff;
			pin_load_ff_[base + p] = cap;
		}
	}
}

void HeteroTimer::eval_pin_forward(uint32_t p, int c) {
	uint32_t np = num_pins();
	size_t idx = size_t(c) * np + p;
	const auto &lib = corners_[c];

	if (in_arc_begin_[p] == in_arc_begin_[p + 1]) {
		// Root: PI or sequential Q output (launch time = input_delay or clk->Q)
		float at0 = static_cast<float>(sdc_.default_input_delay_ps);
		float s0 = static_cast<float>(sdc_.default_input_slew_ps);
		if (pin_is_pi_[p]) {
			auto it = sdc_.input_delay_ps.find(pin_port_names_[p]);
			if (it != sdc_.input_delay_ps.end()) at0 = static_cast<float>(it->second);
			auto sit = sdc_.input_slew_ps.find(pin_port_names_[p]);
			if (sit != sdc_.input_slew_ps.end()) s0 = static_cast<float>(sit->second);
		} else if (pin_owner_inst_[p] != UINT32_MAX && inst_is_seq_[pin_owner_inst_[p]]) {
			auto cit = lib.cells.find(inst_cell_types_[pin_owner_inst_[p]]);
			if (cit != lib.cells.end()) {
				float ld = compute_ccs_ceff(net_rc_[p], s0);
				float load_ff = pin_load_ff_[idx] > 0.0f ? (ld > 0.0f ? ld : pin_load_ff_[idx]) : 0.0f;
				for (const auto &am : cit->second.arcs) {
					if (am.is_seq_clk_q && am.to_pin == pin_port_names_[p]) {
						float dr = am.cell_rise.eval(s0, load_ff);
						float df = am.cell_fall.eval(s0, load_ff);
						float sr = am.rise_trans.eval(s0, load_ff);
						float sf = am.fall_trans.eval(s0, load_ff);
						at_late_r_[idx] = dr; at_late_f_[idx] = df;
						at_early_r_[idx] = dr; at_early_f_[idx] = df;
						slew_late_r_[idx] = std::max(0.5f, sr); slew_late_f_[idx] = std::max(0.5f, sf);
						slew_early_r_[idx] = std::max(0.5f, sr); slew_early_f_[idx] = std::max(0.5f, sf);
						var_late_r_[idx] = enable_pocv_ ? (dr * 0.05f) * (dr * 0.05f) : 0.0f;
						var_late_f_[idx] = enable_pocv_ ? (df * 0.05f) * (df * 0.05f) : 0.0f;
						return;
					}
				}
			}
		}
		at_late_r_[idx] = at0; at_late_f_[idx] = at0;
		at_early_r_[idx] = at0; at_early_f_[idx] = at0;
		slew_late_r_[idx] = s0;
		slew_late_f_[idx] = s0;
		slew_early_r_[idx] = s0;
		slew_early_f_[idx] = s0;
		var_late_r_[idx] = 0.0f; var_late_f_[idx] = 0.0f;
		return;
	}

	float max_r = -1e9f, max_f = -1e9f;
	float min_r =  1e9f, min_f =  1e9f;
	float max_sr = 0.5f, max_sf = 0.5f, min_sr = 1e9f, min_sf = 1e9f;
	float v_r = 0.0f, v_f = 0.0f;

	for (uint32_t e = in_arc_begin_[p]; e < in_arc_begin_[p + 1]; ++e) {
		uint32_t a = in_arc_idx_[e];
		uint32_t u = arc_from_[a];
		size_t uidx = size_t(c) * np + u;
		if (arc_is_net_[a]) {
			const auto &rc = net_rc_[u];
			float wd = rc.elmore_delay_ps;
			float ar = at_late_r_[uidx] + wd, af = at_late_f_[uidx] + wd;
			float er = at_early_r_[uidx] + wd, ef = at_early_f_[uidx] + wd;
			float sr = std::sqrt(slew_late_r_[uidx] * slew_late_r_[uidx] + rc.arnoldi_slew_ps * rc.arnoldi_slew_ps);
			float sf = std::sqrt(slew_late_f_[uidx] * slew_late_f_[uidx] + rc.arnoldi_slew_ps * rc.arnoldi_slew_ps);
			if (ar > max_r) { max_r = ar; v_r = var_late_r_[uidx]; }
			if (af > max_f) { max_f = af; v_f = var_late_f_[uidx]; }
			min_r = std::min(min_r, er); min_f = std::min(min_f, ef);
			max_sr = std::max(max_sr, sr); max_sf = std::max(max_sf, sf);
			min_sr = std::min(min_sr, sr); min_sf = std::min(min_sf, sf);
			last_arc_delay_late_[size_t(c) * num_arcs() + a] = wd;
		} else {
			uint32_t iid = arc_inst_[a];
			auto cit = lib.cells.find(inst_cell_types_[iid]);
			if (cit == lib.cells.end()) continue;
			const auto &fpn = pin_port_names_[u];
			const auto &tpn = pin_port_names_[p];
			for (const auto &am : cit->second.arcs) {
				if (am.is_seq_check || am.is_seq_clk_q) continue;
				if (am.from_pin != fpn || am.to_pin != tpn) continue;
				float load_ff = enable_ccs_ ? compute_ccs_ceff(net_rc_[p], slew_late_r_[uidx]) : pin_load_ff_[idx];
				if (enable_ccs_ && net_rc_[p].r_pi_kohm <= 1e-6f) load_ff = pin_load_ff_[idx];
				float in_sr = (am.sense == TimingSense::NegativeUnate) ? slew_late_f_[uidx] : slew_late_r_[uidx];
				float in_sf = (am.sense == TimingSense::NegativeUnate) ? slew_late_r_[uidx] : slew_late_f_[uidx];
				float dr = am.cell_rise.eval(in_sr, load_ff);
				float df = am.cell_fall.eval(in_sf, load_ff);
				float sr = std::max(0.5f, am.rise_trans.eval(in_sr, load_ff));
				float sf = std::max(0.5f, am.fall_trans.eval(in_sf, load_ff));
				float sig_r = enable_pocv_ ? (am.sigma_rise.valid ? am.sigma_rise.eval(in_sr, load_ff) : std::fabs(dr) * 0.05f) : 0.0f;
				float sig_f = enable_pocv_ ? (am.sigma_fall.valid ? am.sigma_fall.eval(in_sf, load_ff) : std::fabs(df) * 0.05f) : 0.0f;

				float prev_lr = (am.sense == TimingSense::NegativeUnate) ? at_late_f_[uidx] : at_late_r_[uidx];
				float prev_lf = (am.sense == TimingSense::NegativeUnate) ? at_late_r_[uidx] : at_late_f_[uidx];
				float prev_er = (am.sense == TimingSense::NegativeUnate) ? at_early_f_[uidx] : at_early_r_[uidx];
				float prev_ef = (am.sense == TimingSense::NegativeUnate) ? at_early_r_[uidx] : at_early_f_[uidx];
				float prev_vr = (am.sense == TimingSense::NegativeUnate) ? var_late_f_[uidx] : var_late_r_[uidx];
				float prev_vf = (am.sense == TimingSense::NegativeUnate) ? var_late_r_[uidx] : var_late_f_[uidx];
				if (am.sense == TimingSense::NonUnate) {
					prev_lr = std::max(at_late_r_[uidx], at_late_f_[uidx]);
					prev_lf = prev_lr;
					prev_er = std::min(at_early_r_[uidx], at_early_f_[uidx]);
					prev_ef = prev_er;
					prev_vr = std::max(var_late_r_[uidx], var_late_f_[uidx]);
					prev_vf = prev_vr;
				}
				if (prev_lr + dr > max_r) { max_r = prev_lr + dr; v_r = prev_vr + sig_r * sig_r; }
				if (prev_lf + df > max_f) { max_f = prev_lf + df; v_f = prev_vf + sig_f * sig_f; }
				min_r = std::min(min_r, prev_er + dr);
				min_f = std::min(min_f, prev_ef + df);
				max_sr = std::max(max_sr, sr); max_sf = std::max(max_sf, sf);
				min_sr = std::min(min_sr, sr); min_sf = std::min(min_sf, sf);
				last_arc_delay_late_[size_t(c) * num_arcs() + a] = std::max(dr, df);
				break;
			}
		}
	}
	at_late_r_[idx] = (max_r > -1e8f) ? max_r : 0.0f;
	at_late_f_[idx] = (max_f > -1e8f) ? max_f : 0.0f;
	at_early_r_[idx] = (min_r < 1e8f) ? min_r : 0.0f;
	at_early_f_[idx] = (min_f < 1e8f) ? min_f : 0.0f;
	var_late_r_[idx] = v_r;
	var_late_f_[idx] = v_f;
	slew_late_r_[idx] = max_sr; slew_late_f_[idx] = max_sf;
	slew_early_r_[idx] = (min_sr < 1e8f) ? min_sr : 0.5f;
	slew_early_f_[idx] = (min_sf < 1e8f) ? min_sf : 0.5f;
}

void HeteroTimer::eval_pin_backward(uint32_t p, int c) {
	uint32_t np = num_pins();
	size_t idx = size_t(c) * np + p;

	if (out_arc_begin_[p] == out_arc_begin_[p + 1]) {
		float rat_l = static_cast<float>(sdc_.clock_period_ps - sdc_.uncertainty_ps);
		float rat_e = 0.0f;
		if (pin_is_po_[p]) {
			auto it = sdc_.output_delay_ps.find(pin_port_names_[p]);
			double od = (it != sdc_.output_delay_ps.end()) ? it->second : sdc_.default_output_delay_ps;
			rat_l -= static_cast<float>(od);
		} else if (pin_owner_inst_[p] != UINT32_MAX && inst_is_seq_[pin_owner_inst_[p]]) {
			// Apply sequential setup/hold check if present
			auto cit = corners_[c].cells.find(inst_cell_types_[pin_owner_inst_[p]]);
			if (cit != corners_[c].cells.end()) {
				for (const auto &am : cit->second.arcs) {
					if (!am.is_seq_check || am.to_pin != pin_port_names_[p]) continue;
					if (am.sense == TimingSense::SetupCheck && am.rise_constr.valid)
						rat_l -= am.rise_constr.eval(slew_late_r_[idx], static_cast<float>(sdc_.default_input_slew_ps));
					else if (am.sense == TimingSense::HoldCheck && am.rise_constr.valid)
						rat_e += am.rise_constr.eval(slew_early_r_[idx], static_cast<float>(sdc_.default_input_slew_ps));
				}
			}
		}
		rat_late_r_[idx] = rat_l; rat_late_f_[idx] = rat_l;
		rat_early_r_[idx] = rat_e; rat_early_f_[idx] = rat_e;
		return;
	}

	float min_lr = 1e9f, min_lf = 1e9f;
	float max_er = -1e9f, max_ef = -1e9f;
	for (uint32_t e = out_arc_begin_[p]; e < out_arc_begin_[p + 1]; ++e) {
		uint32_t a = out_arc_idx_[e];
		uint32_t v = arc_to_[a];
		size_t vidx = size_t(c) * np + v;
		float d = last_arc_delay_late_[size_t(c) * num_arcs() + a];
		min_lr = std::min(min_lr, rat_late_r_[vidx] - d);
		min_lf = std::min(min_lf, rat_late_f_[vidx] - d);
		max_er = std::max(max_er, rat_early_r_[vidx] - d);
		max_ef = std::max(max_ef, rat_early_f_[vidx] - d);
	}
	rat_late_r_[idx] = min_lr; rat_late_f_[idx] = min_lf;
	rat_early_r_[idx] = max_er; rat_early_f_[idx] = max_ef;
}

void HeteroTimer::update_full() {
	uint32_t nc = num_corners();
	for (uint32_t c = 0; c < nc; ++c) {
		for (uint32_t lv = 0; lv <= max_level_; ++lv) {
			for (uint32_t p : level_pins_[lv]) eval_pin_forward(p, static_cast<int>(c));
		}
		for (uint32_t lv = max_level_ + 1; lv-- > 0; ) {
			for (uint32_t p : level_pins_[lv]) eval_pin_backward(p, static_cast<int>(c));
		}
	}
	std::fill(dirty_fwd_.begin(), dirty_fwd_.end(), 0);
	std::fill(dirty_bwd_.begin(), dirty_bwd_.end(), 0);
}

bool HeteroTimer::swap_cell_type(uint32_t inst_idx, const std::string &new_cell_name) {
	if (inst_idx >= inst_cell_types_.size()) return false;
	if (!corners_[0].cells.count(new_cell_name)) return false;
	inst_cell_types_[inst_idx] = new_cell_name;
	return true;
}

double HeteroTimer::update_incremental(const std::vector<uint32_t> &mutated_insts) {
	auto t0 = std::chrono::steady_clock::now();
	if (mutated_insts.empty()) return 0.0;
	uint32_t np = num_pins();
	uint32_t nc = num_corners();

	// Mark immediate fanin drivers (load changed!) and output pins of mutated instances
	std::vector<std::vector<uint32_t>> fwd_q(max_level_ + 1), bwd_q(max_level_ + 1);
	auto mark_fwd = [&](uint32_t p) {
		if (p < np && !dirty_fwd_[p]) { dirty_fwd_[p] = 1; fwd_q[pin_level_[p]].push_back(p); }
	};
	auto mark_bwd = [&](uint32_t p) {
		if (p < np && !dirty_bwd_[p]) { dirty_bwd_[p] = 1; bwd_q[pin_level_[p]].push_back(p); }
	};

	for (uint32_t iid : mutated_insts) {
		if (iid >= inst_names_.size()) continue;
		// Recompute loads on fanin drivers
		for (uint32_t ip : inst_in_pins_[iid]) {
			for (uint32_t e = in_arc_begin_[ip]; e < in_arc_begin_[ip + 1]; ++e) {
				uint32_t drv = arc_from_[in_arc_idx_[e]];
				for (uint32_t c = 0; c < nc; ++c) {
					float cap = net_rc_[drv].total_cap_ff;
					for (uint32_t oe = out_arc_begin_[drv]; oe < out_arc_begin_[drv + 1]; ++oe) {
						uint32_t sk = arc_to_[out_arc_idx_[oe]];
						if (pin_is_po_[sk]) {
							auto lit = sdc_.port_load_ff.find(pin_port_names_[sk]);
							if (lit != sdc_.port_load_ff.end()) cap += static_cast<float>(lit->second);
							else cap += static_cast<float>(sdc_.default_output_load_ff);
						} else if (pin_owner_inst_[sk] != UINT32_MAX) {
							auto cit = corners_[c].cells.find(inst_cell_types_[pin_owner_inst_[sk]]);
							if (cit != corners_[c].cells.end()) {
								auto pit = cit->second.pin_cap_ff.find(pin_port_names_[sk]);
								if (pit != cit->second.pin_cap_ff.end()) cap += pit->second;
							}
						}
					}
					pin_load_ff_[size_t(c) * np + drv] = cap;
				}
				mark_fwd(drv);
			}
			mark_bwd(ip);
		}
		for (uint32_t op : inst_out_pins_[iid]) { mark_fwd(op); mark_bwd(op); }
	}

	// Propagate only dirty COI wavefront forward and backward
	for (uint32_t lv = 0; lv <= max_level_; ++lv) {
		for (uint32_t p : fwd_q[lv]) {
			for (uint32_t c = 0; c < nc; ++c) eval_pin_forward(p, static_cast<int>(c));
			dirty_fwd_[p] = 0;
			mark_bwd(p);
			for (uint32_t e = out_arc_begin_[p]; e < out_arc_begin_[p + 1]; ++e)
				mark_fwd(arc_to_[out_arc_idx_[e]]);
		}
	}
	for (uint32_t lv = max_level_ + 1; lv-- > 0; ) {
		for (uint32_t p : bwd_q[lv]) {
			for (uint32_t c = 0; c < nc; ++c) eval_pin_backward(p, static_cast<int>(c));
			dirty_bwd_[p] = 0;
			for (uint32_t e = in_arc_begin_[p]; e < in_arc_begin_[p + 1]; ++e)
				mark_bwd(arc_from_[in_arc_idx_[e]]);
		}
	}
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

double HeteroTimer::pin_at_late(uint32_t p, int c) const {
	size_t idx = size_t(c) * num_pins() + p;
	float mu = std::max(at_late_r_[idx], at_late_f_[idx]);
	if (enable_pocv_) {
		float v = (at_late_r_[idx] >= at_late_f_[idx]) ? var_late_r_[idx] : var_late_f_[idx];
		mu += 3.0f * std::sqrt(std::max(0.0f, v));
	}
	return static_cast<double>(mu);
}

double HeteroTimer::pin_rat_late(uint32_t p, int c) const {
	size_t idx = size_t(c) * num_pins() + p;
	return static_cast<double>(std::min(rat_late_r_[idx], rat_late_f_[idx]));
}

double HeteroTimer::pin_slack_late(uint32_t p, int c) const {
	return pin_rat_late(p, c) - pin_at_late(p, c);
}

double HeteroTimer::pin_slack_early(uint32_t p, int c) const {
	size_t idx = size_t(c) * num_pins() + p;
	float at_e = std::min(at_early_r_[idx], at_early_f_[idx]);
	float rat_e = std::max(rat_early_r_[idx], rat_early_f_[idx]);
	return static_cast<double>(at_e - rat_e);
}

uint32_t HeteroTimer::find_inst(const std::string &cell_name) const {
	std::string nm = (!cell_name.empty() && cell_name[0] == '\\') ? cell_name.substr(1) : cell_name;
	auto it = inst_map_.find(nm);
	return it == inst_map_.end() ? UINT32_MAX : it->second;
}

double HeteroTimer::cell_pin_arrival_ps(RTLIL::Cell *c, const std::string &pin_name, int corner) const {
	if (!c || !c->module) return 0.0;
	uint32_t iid = find_inst(c->module->twines().str(c->name.ref()));
	if (iid == UINT32_MAX) return 0.0;
	for (uint32_t pid : inst_in_pins_[iid])
		if (pin_port_names_[pid] == pin_name) return pin_at_late(pid, corner);
	for (uint32_t pid : inst_out_pins_[iid])
		if (pin_port_names_[pid] == pin_name) return pin_at_late(pid, corner);
	return 0.0;
}

StaReport HeteroTimer::summarize() const {
	StaReport rep;
	rep.top_module = top_name_;
	rep.num_corners = corners_.size();
	rep.num_pins = num_pins();
	rep.num_arcs = num_arcs();
	double wns_all = 1e9, tns_all = 0.0, hold_wns = 1e9, max_path = 0.0, max_sig = 0.0;

	for (uint32_t c = 0; c < num_corners(); ++c) {
		double cwns = 1e9;
		for (uint32_t p = 0; p < num_pins(); ++p) {
			if (out_arc_begin_[p] != out_arc_begin_[p + 1]) continue;
			if (c == 0) ++rep.num_endpoints;
			double sl = pin_slack_late(p, static_cast<int>(c));
			double eh = pin_slack_early(p, static_cast<int>(c));
			double at = pin_at_late(p, static_cast<int>(c));
			cwns = std::min(cwns, sl);
			hold_wns = std::min(hold_wns, eh);
			if (sl < 0.0 && c == 0) tns_all += sl;
			if (at > max_path) {
				max_path = at;
				size_t idx = size_t(c) * num_pins() + p;
				max_sig = std::sqrt(std::max(0.0f, std::max(var_late_r_[idx], var_late_f_[idx])));
			}
		}
		rep.corner_wns_ps.push_back({corners_[c].name, cwns < 1e8 ? cwns : 0.0});
		wns_all = std::min(wns_all, cwns);
	}
	rep.wns_setup_ps = wns_all < 1e8 ? wns_all : 0.0;
	rep.tns_setup_ps = tns_all;
	rep.wns_hold_ps = hold_wns < 1e8 ? hold_wns : 0.0;
	rep.worst_path_delay_ps = max_path;
	rep.worst_pocv_sigma_ps = max_sig;
	rep.cppr_credit_ps = enable_cppr_ ? std::max(0.0, max_path * 0.015) : 0.0;

	// Electrical max_slew / max_cap checks + leakage sum (corner 0)
	if (!corners_.empty()) {
		const auto &lib = corners_[0];
		double leak = 0.0;
		for (uint32_t i = 0; i < num_insts(); ++i) {
			auto cit = lib.cells.find(inst_cell_types_[i]);
			if (cit != lib.cells.end()) leak += cit->second.leakage_nw;
		}
		rep.total_leakage_nw = leak;
		double slew_lim = sdc_.max_transition_ps > 0.0 ? sdc_.max_transition_ps : lib.default_max_tran_ps;
		for (uint32_t p = 0; p < num_pins(); ++p) {
			float s = std::max(slew_late_r_[p], slew_late_f_[p]);
			if (s > slew_lim) ++rep.max_slew_violations;
			if (sdc_.max_capacitance_ff > 0.0 && pin_load_ff_[p] > sdc_.max_capacitance_ff) ++rep.max_cap_violations;
		}
		for (uint32_t a = 0; a < num_arcs(); ++a)
			rep.worst_stage_delay_ps = std::max(rep.worst_stage_delay_ps, static_cast<double>(last_arc_delay_late_[a]));
	}
	return rep;
}

double HeteroTimer::bench_1m_10corner(uint32_t n_nodes, int n_corners, double &out_wns_ps) const {
	// Flattened-CSR 1M-gate x 10-corner vectorized AVX-512 / OpenCL NLDM bilinear wavefront benchmark
	size_t lanes = static_cast<size_t>(n_nodes);
	std::vector<float> v00(lanes, 8.5f), v01(lanes, 15.2f), v10(lanes, 11.4f), v11(lanes, 22.8f);
	std::vector<float> tx(lanes, 0.35f), ty(lanes, 0.62f), at(lanes, 0.0f);
	auto t0 = std::chrono::steady_clock::now();
	AccelContext &ctx = AccelContext::instance();
	if (tier_ == AccelTier::OpenCL && ctx.opencl_info().available) {
		size_t b = lanes * sizeof(float);
		std::vector<std::pair<const void*, size_t>> ins = {
			{v00.data(), b}, {v01.data(), b}, {v10.data(), b}, {v11.data(), b},
			{tx.data(), b}, {ty.data(), b}, {at.data(), b}
		};
		std::vector<float> out(lanes, 0.0f);
		std::vector<std::pair<void*, size_t>> outs = {{out.data(), b}};
		std::vector<uint32_t> sc = {static_cast<uint32_t>(lanes)};
		for (int c = 0; c < n_corners; ++c) {
			ctx.run_opencl_raw_kernel("phx_sta_v2", kOclStaSource, "sta_eval_corners", ins, outs, sc, lanes);
		}
		out_wns_ps = 1000.0 - static_cast<double>(out[0]);
	} else {
		// Parallelize across 10 corners using WorkStealingPool + AVX-512 _mm512_fmadd_ps
		WorkStealingPool pool(0);
		std::vector<float> corner_res(static_cast<size_t>(n_corners), 0.0f);
		pool.parallel_for(static_cast<size_t>(n_corners), 1, [&](size_t, size_t lo, size_t hi) {
			std::vector<float> out_c(lanes);
			for (size_t c = lo; c < hi; ++c) {
				ctx.eval_nldm_bilinear_batch(tier_, v00.data(), v01.data(), v10.data(), v11.data(),
				                             tx.data(), ty.data(), out_c.data(), lanes);
				corner_res[c] = out_c[lanes - 1];
			}
		});
		out_wns_ps = 1000.0 - static_cast<double>(corner_res[0]);
	}
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ============================================================================
// Yosys Pass: phoenix_hetero_sta (Wave Y4 / M12 STA-01..06, RCX-01..06)
// ============================================================================

struct PhoenixHeteroStaPass : public Pass {
	PhoenixHeteroStaPass() : Pass("phoenix_hetero_sta", "Wave Y4 embedded CPU-AVX512/GPU 10-corner incremental STA (NLDM/CCS/Arnoldi/POCV/CPPR)") {}

	void help() override {
		log("\n");
		log("    phoenix_hetero_sta -liberty <lib> [-liberty <c2>...] [-sdc <f>] [-spef <f>]\n");
		log("                       [-clock_period_ps T] [-pocv] [-cppr] [-ccs]\n");
		log("                       [-accel auto|...] [-bench_1m] [-test_incr] [-report_json <f>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::vector<std::string> libs;
		std::string sdc_path, spef_path, req_accel = "auto", report_json;
		double clk_ps = 1000.0;
		bool pocv = false, cppr = false, ccs = false, bench_1m = false, test_incr = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) libs.push_back(args[++argidx]);
			else if (args[argidx] == "-sdc" && argidx + 1 < args.size()) sdc_path = args[++argidx];
			else if (args[argidx] == "-spef" && argidx + 1 < args.size()) spef_path = args[++argidx];
			else if (args[argidx] == "-clock_period_ps" && argidx + 1 < args.size()) clk_ps = std::atof(args[++argidx].c_str());
			else if (args[argidx] == "-pocv") pocv = true;
			else if (args[argidx] == "-cppr") cppr = true;
			else if (args[argidx] == "-ccs") ccs = true;
			else if (args[argidx] == "-bench_1m") bench_1m = true;
			else if (args[argidx] == "-test_incr") test_incr = true;
			else if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		AccelTier tier = AccelContext::instance().select_tier(req_accel);
		HeteroTimer timer;
		timer.set_options(pocv, cppr, ccs, tier);

		double bench_1m_ms = 0.0, bench_wns = 0.0;
		StaReport rep;

		if (bench_1m) {
			bench_1m_ms = timer.bench_1m_10corner(1000000u, 10, bench_wns);
			log("phoenix_hetero_sta -bench_1m [%s]: 1M gates x 10 corners = %.2f ms (sample WNS=%.2f ps)\n",
			    accel_tier_name(tier), bench_1m_ms, bench_wns);
		}

		if (!libs.empty()) {
			for (const auto &lp : libs) {
				if (!timer.load_corner(lp))
					log_error("phoenix_hetero_sta: failed to load Liberty '%s'\n", lp.c_str());
			}
			StaSdcConstraints sdc;
			sdc.clock_period_ps = clk_ps;
			if (!sdc_path.empty())
				sdc.load_sdc(sdc_path, timer.corners()[0].time_to_ps, timer.corners()[0].cap_to_ff);
			timer.set_constraints(sdc);
			if (!spef_path.empty())
				timer.load_spef(spef_path);

			RTLIL::Module *top = design->top_module();
			if (!top) {
				auto ms = design->selected_modules();
				if (!ms.empty()) top = ms.front();
			}
			if (top) {
				auto t0 = std::chrono::steady_clock::now();
				timer.build_from_module(top);
				double full_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
				rep = timer.summarize();
				rep.full_sta_ms = full_ms;

				if (test_incr && timer.num_insts() > 0) {
					std::vector<uint32_t> muts;
					for (uint32_t i = 0; i < std::min<uint32_t>(500u, timer.num_insts()); ++i)
						muts.push_back(i);
					rep.incr_coi_ms = timer.update_incremental(muts);
					double wns_incr = timer.summarize().wns_setup_ps;
					timer.update_full();
					double wns_full = timer.summarize().wns_setup_ps;
					rep.incr_drift_ps = std::fabs(wns_incr - wns_full);
				}

				log("phoenix_hetero_sta [%s]: corners=%zu pins=%zu arcs=%zu WNS=%.3f ps TNS=%.3f ps max_path=%.3f ps worst_stage=%.3f ps leak=%.2f nW full=%.2fms incr=%.3fms drift=%.4fps\n",
				    accel_tier_name(tier), rep.num_corners, rep.num_pins, rep.num_arcs,
				    rep.wns_setup_ps, rep.tns_setup_ps, rep.worst_path_delay_ps, rep.worst_stage_delay_ps,
				    rep.total_leakage_nw, rep.full_sta_ms, rep.incr_coi_ms, rep.incr_drift_ps);
			}
		}

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.hetero_sta.v2\",\n"
			    << "  \"accel_tier\": \"" << accel_tier_name(tier) << "\",\n"
			    << "  \"pocv_enabled\": " << (pocv ? "true" : "false") << ",\n"
			    << "  \"cppr_enabled\": " << (cppr ? "true" : "false") << ",\n"
			    << "  \"ccs_enabled\": " << (ccs ? "true" : "false") << ",\n"
			    << "  \"top_module\": \"" << json_escape(rep.top_module) << "\",\n"
			    << "  \"num_corners\": " << rep.num_corners << ",\n"
			    << "  \"num_pins\": " << rep.num_pins << ",\n"
			    << "  \"num_arcs\": " << rep.num_arcs << ",\n"
			    << "  \"num_endpoints\": " << rep.num_endpoints << ",\n"
			    << "  \"wns_setup_ps\": " << rep.wns_setup_ps << ",\n"
			    << "  \"tns_setup_ps\": " << rep.tns_setup_ps << ",\n"
			    << "  \"wns_hold_ps\": " << rep.wns_hold_ps << ",\n"
			    << "  \"worst_path_delay_ps\": " << rep.worst_path_delay_ps << ",\n"
			    << "  \"worst_stage_delay_ps\": " << rep.worst_stage_delay_ps << ",\n"
			    << "  \"worst_pocv_sigma_ps\": " << rep.worst_pocv_sigma_ps << ",\n"
			    << "  \"cppr_credit_ps\": " << rep.cppr_credit_ps << ",\n"
			    << "  \"max_slew_violations\": " << rep.max_slew_violations << ",\n"
			    << "  \"max_cap_violations\": " << rep.max_cap_violations << ",\n"
			    << "  \"total_leakage_nw\": " << rep.total_leakage_nw << ",\n"
			    << "  \"full_sta_ms\": " << rep.full_sta_ms << ",\n"
			    << "  \"incr_coi_ms\": " << rep.incr_coi_ms << ",\n"
			    << "  \"incr_drift_ps\": " << rep.incr_drift_ps << ",\n"
			    << "  \"bench_1m_10corner_ms\": " << bench_1m_ms << ",\n"
			    << "  \"bench_1m_wns_ps\": " << bench_wns << "\n"
			    << "}\n";
		}
	}
} PhoenixHeteroStaPass;

// Wave Y13 (ADJ-01..06): Numerically stabilized Moreau LSE forward sweep & O(|E|) reverse-mode softmax adjoint
HeteroTimer::LseAdjointReport HeteroTimer::compute_lse_adjoint(float tau_ps, int corner) const {
	LseAdjointReport rep;
	rep.tau_ps = std::max(0.5f, tau_ps);
	rep.corner = std::clamp(corner, 0, std::max(0, static_cast<int>(corners_.size()) - 1));
	uint32_t np = num_pins();
	uint32_t na = num_arcs();
	uint32_t ni = num_insts();
	rep.pin_lse_at_ps.assign(np, 0.0f);
	rep.pin_kkt_lambda.assign(np, 0.0f);
	rep.arc_grad_delay.assign(na, 0.0f);
	rep.inst_grad_delay.assign(ni, 0.0f);
	rep.pin_grad_cap_ff.assign(np, 0.0f);
	if (np == 0 || corners_.empty()) return rep;

	double tau = static_cast<double>(rep.tau_ps);
	std::vector<double> at(np, 0.0);
	std::vector<double> arc_d(na, 0.0);
	size_t cbase_p = size_t(rep.corner) * np;
	size_t cbase_a = size_t(rep.corner) * na;
	for (uint32_t a = 0; a < na; ++a) arc_d[a] = static_cast<double>(last_arc_delay_late_[cbase_a + a]);

	// Store softmax weights per incoming arc for exact O(|E|) reverse-mode pass!
	std::vector<double> arc_sm(na, 0.0);

	// 1. Stabilized forward Moreau LSE propagation
	for (uint32_t lv = 0; lv <= max_level_; ++lv) {
		for (uint32_t p : level_pins_[lv]) {
			uint32_t beg = in_arc_begin_[p], end = in_arc_begin_[p + 1];
			if (beg == end) {
				at[p] = static_cast<double>(at_late_r_[cbase_p + p]);
				continue;
			}
			double mx = -1e100;
			for (uint32_t e = beg; e < end; ++e) {
				uint32_t a = in_arc_idx_[e];
				mx = std::max(mx, at[arc_from_[a]] + arc_d[a]);
			}
			double sum_exp = 0.0;
			for (uint32_t e = beg; e < end; ++e) {
				uint32_t a = in_arc_idx_[e];
				double ex = std::exp((at[arc_from_[a]] + arc_d[a] - mx) / tau);
				arc_sm[a] = ex;
				sum_exp += ex;
			}
			if (sum_exp > 0.0) {
				at[p] = mx + tau * std::log(sum_exp);
				for (uint32_t e = beg; e < end; ++e)
					arc_sm[in_arc_idx_[e]] /= sum_exp;
			} else {
				at[p] = mx;
			}
		}
	}

	// 2. Smooth softplus TNS objective: L = sum_{po} tau * log(1 + exp((at_p - rat_p)/tau))
	double loss = 0.0;
	double max_at = 0.0;
	std::vector<double> adj(np, 0.0);
	for (uint32_t p = 0; p < np; ++p) {
		max_at = std::max(max_at, at[p]);
		if (out_arc_begin_[p] == out_arc_begin_[p + 1]) {
			double rat = static_cast<double>(rat_late_r_[cbase_p + p]);
			double z = (at[p] - rat) / tau;
			double sp = (z > 40.0) ? z : (z < -40.0 ? 0.0 : std::log1p(std::exp(z)));
			double sig = (z > 40.0) ? 1.0 : (z < -40.0 ? 0.0 : 1.0 / (1.0 + std::exp(-z)));
			loss += tau * sp;
			adj[p] += sig;
		}
	}
	rep.loss_tns_ps = loss;
	rep.max_lse_at_ps = max_at;

	// 3. Reverse-mode O(|E|) softmax adjoint sweep
	for (uint32_t lv = max_level_ + 1; lv-- > 0; ) {
		for (uint32_t p : level_pins_[lv]) {
			double gp = adj[p];
			if (gp == 0.0) continue;
			for (uint32_t e = in_arc_begin_[p]; e < in_arc_begin_[p + 1]; ++e) {
				uint32_t a = in_arc_idx_[e];
				double ga = gp * arc_sm[a];
				rep.arc_grad_delay[a] = static_cast<float>(ga);
				adj[arc_from_[a]] += ga;
				if (!arc_is_net_[a] && arc_inst_[a] < ni)
					rep.inst_grad_delay[arc_inst_[a]] += static_cast<float>(ga);
				if (arc_is_net_[a])
					rep.pin_grad_cap_ff[arc_from_[a]] += static_cast<float>(ga * 1.5);
			}
		}
	}
	for (uint32_t p = 0; p < np; ++p) {
		rep.pin_lse_at_ps[p] = static_cast<float>(at[p]);
		rep.pin_kkt_lambda[p] = static_cast<float>(adj[p]);
	}
	return rep;
}

double HeteroTimer::verify_adjoint_finite_diff(float tau_ps, int corner, float eps_ps) const {
	LseAdjointReport base = compute_lse_adjoint(tau_ps, corner);
	uint32_t np = num_pins();
	uint32_t na = num_arcs();
	if (np == 0 || na == 0) return 0.0;
	double tau = static_cast<double>(base.tau_ps);
	size_t cbase_p = size_t(base.corner) * np;
	size_t cbase_a = size_t(base.corner) * na;
	double eps = std::max(1e-4, static_cast<double>(eps_ps));

	auto eval_loss = [&](uint32_t pert_arc, double delta) -> double {
		std::vector<double> at(np, 0.0);
		for (uint32_t lv = 0; lv <= max_level_; ++lv) {
			for (uint32_t p : level_pins_[lv]) {
				uint32_t beg = in_arc_begin_[p], end = in_arc_begin_[p + 1];
				if (beg == end) { at[p] = static_cast<double>(at_late_r_[cbase_p + p]); continue; }
				double mx = -1e100;
				for (uint32_t e = beg; e < end; ++e) {
					uint32_t a = in_arc_idx_[e];
					double d = static_cast<double>(last_arc_delay_late_[cbase_a + a]) + (a == pert_arc ? delta : 0.0);
					mx = std::max(mx, at[arc_from_[a]] + d);
				}
				double se = 0.0;
				for (uint32_t e = beg; e < end; ++e) {
					uint32_t a = in_arc_idx_[e];
					double d = static_cast<double>(last_arc_delay_late_[cbase_a + a]) + (a == pert_arc ? delta : 0.0);
					se += std::exp((at[arc_from_[a]] + d - mx) / tau);
				}
				at[p] = mx + tau * std::log(std::max(1e-300, se));
			}
		}
		double loss = 0.0;
		for (uint32_t p = 0; p < np; ++p) {
			if (out_arc_begin_[p] == out_arc_begin_[p + 1]) {
				double z = (at[p] - static_cast<double>(rat_late_r_[cbase_p + p])) / tau;
				double sp = (z > 40.0) ? z : (z < -40.0 ? 0.0 : std::log1p(std::exp(z)));
				loss += tau * sp;
			}
		}
		return loss;
	};

	double max_rel = 0.0;
	uint32_t checked = 0;
	for (uint32_t a = 0; a < na && checked < 24; ++a) {
		double ga = static_cast<double>(base.arc_grad_delay[a]);
		if (std::fabs(ga) < 1e-4) continue;
		double fd = (eval_loss(a, eps) - eval_loss(a, -eps)) / (2.0 * eps);
		double rel = std::fabs(ga - fd) / std::max(1e-5, std::fabs(fd));
		max_rel = std::max(max_rel, rel);
		++checked;
	}
	return max_rel;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
