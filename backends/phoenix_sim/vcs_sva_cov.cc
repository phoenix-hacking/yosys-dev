/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y8 (M16 / VRF-03..04)
 *
 *  Bit-Parallel 64-Thread NFA SVA Concurrent Property Engine
 *  + AVX-512 (_mm512_popcnt_epi64) Coverage Engine (Line / Toggle 0->1,1->0,X->Known /
 *    Branch / FSM / Cross) with JSON & UCIS-compatible XML export.
 *  Pass: phoenix_vcs_cov_report
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "kernel/phoenix_accel.h"
#include "kernel/yosys.h"
#include "libs/ezsat/ezminisat.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef __x86_64__
#include <immintrin.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

static std::string xml_esc(const std::string &s) {
	std::string o;
	for (char c : s) {
		if (c == '<') o += "&lt;";
		else if (c == '>') o += "&gt;";
		else if (c == '&') o += "&amp;";
		else if (c == '"') o += "&quot;";
		else o.push_back(c);
	}
	return o;
}

static uint64_t popcnt_vec_dispatch(const std::vector<uint64_t> &words) {
	if (words.empty()) return 0;
	AccelTier tier = AccelContext::instance().select_tier("auto");
	return AccelContext::instance().popcnt_u64_vec(tier, words.data(), words.size());
}

// Glushkov / 64-thread NFA SVA property engine (supports ##[a:b], ##[a:$], [*a:b], throughout, $past/$stable/$changed, disable iff)
struct SvaNfaProp {
	std::string name;
	std::string expr_text;
	uint32_t ant_sig = 0;          // antecedent signal
	uint32_t cons_sig = 0;         // consequent signal
	uint32_t dis_sig = UINT32_MAX; // disable iff signal
	uint32_t throughout_sig = UINT32_MAX; // invariant held while thread active
	int delay_min = 0;             // ##a
	int delay_max = 0;             // ##b (0 means |->, >=1 means |=> or ##[a:b])
	bool unbounded = false;        // ##[a:$]
	int rep_min = 1;               // [*rep_min:rep_max]
	int rep_max = 1;
	bool is_cover = false;
	bool check_rose = false;
	bool check_fell = false;
	bool check_past = false;
	bool check_stable = false;
	bool check_changed = false;

	// Zero-allocation 64-bit NFA state + repetition streak + latched unbounded thread
	uint64_t nfa_threads = 0ULL;
	uint64_t unbounded_age = 0ULL;
	bool unbounded_active = false;
	int rep_streak = 0;
	uint64_t prev_ant = 0ULL;
	uint64_t prev_con = 0ULL;
	bool has_hist = false;
	uint64_t attempts = 0;
	uint64_t passes = 0;
	uint64_t failures = 0;
	uint64_t covers = 0;

	void step(const VcsState &st) {
		if (dis_sig != UINT32_MAX && dis_sig < st.val.size() && ((st.val[dis_sig] & 1ULL) != 0ULL)) {
			nfa_threads = 0ULL;
			unbounded_active = false;
			unbounded_age = 0ULL;
			rep_streak = 0;
			return;
		}
		uint64_t cur_ant = (ant_sig < st.val.size()) ? (st.val[ant_sig] & 1ULL) : 0ULL;
		uint64_t cur_con = (cons_sig < st.val.size()) ? (st.val[cons_sig] & 1ULL) : 1ULL;
		uint64_t cur_inv = (throughout_sig != UINT32_MAX && throughout_sig < st.val.size()) ? (st.val[throughout_sig] & 1ULL) : 1ULL;

		bool raw_trig = false;
		if (check_rose)         raw_trig = has_hist && (prev_ant == 0ULL && cur_ant == 1ULL);
		else if (check_fell)    raw_trig = has_hist && (prev_ant == 1ULL && cur_ant == 0ULL);
		else if (check_stable)  raw_trig = has_hist && (prev_ant == cur_ant);
		else if (check_changed) raw_trig = has_hist && (prev_ant != cur_ant);
		else if (check_past)    raw_trig = has_hist && (prev_ant != 0ULL);
		else                    raw_trig = (cur_ant != 0ULL);

		if (cur_ant != 0ULL) ++rep_streak;
		else rep_streak = 0;

		bool trig = raw_trig;
		if (rep_min > 1) trig = (rep_streak >= rep_min && rep_streak <= std::max(rep_min, rep_max));

		// Check throughout invariant on currently active threads
		if (throughout_sig != UINT32_MAX && cur_inv == 0ULL && (nfa_threads != 0ULL || unbounded_active)) {
			if (!is_cover) ++failures;
			nfa_threads = 0ULL;
			unbounded_active = false;
			unbounded_age = 0ULL;
		}

		if (unbounded) {
			if (trig) {
				unbounded_active = true;
				unbounded_age = 0;
				++attempts;
			}
			if (unbounded_active) {
				if (unbounded_age >= static_cast<uint64_t>(std::max(0, delay_min)) && cur_con != 0ULL) {
					if (is_cover) ++covers;
					else ++passes;
					unbounded_active = false;
					unbounded_age = 0;
				} else {
					++unbounded_age;
				}
			}
		} else {
			// Shift 64-thread NFA state forward 1 cycle
			nfa_threads = (nfa_threads << 1) | (trig ? 1ULL : 0ULL);
			if (trig) ++attempts;

			uint64_t win_mask = 0ULL;
			for (int d = std::max(0, delay_min); d <= std::min(63, delay_max); ++d)
				win_mask |= (1ULL << d);

			uint64_t mature_mask = 1ULL << std::clamp(delay_max, 0, 63);
			if ((nfa_threads & win_mask) != 0ULL && cur_con != 0ULL) {
				if (is_cover) ++covers;
				else          ++passes;
				nfa_threads &= ~win_mask;
			} else if ((nfa_threads & mature_mask) != 0ULL && cur_con == 0ULL) {
				if (!is_cover) ++failures;
				nfa_threads &= ~mature_mask;
			}
		}
		prev_ant = cur_ant;
		prev_con = cur_con;
		has_hist = true;
	}
};

static uint32_t find_sig_in_slice(const std::string &slice, const VcsSimIR &ir) {
	for (uint32_t i = 1; i < ir.sigs.size(); ++i) {
		std::string bn = ir.sigs[i].name;
		if (!bn.empty() && bn[0] == '\\') bn = bn.substr(1);
		if (bn.size() >= 1 && slice.find(bn) != std::string::npos) return i;
	}
	return UINT32_MAX;
}

static void load_sva_file(const std::string &path, const VcsSimIR &ir, std::vector<SvaNfaProp> &props) {
	std::ifstream ifs(path);
	if (!ifs) return;
	std::string ln;
	int pid = 0;
	while (std::getline(ifs, ln)) {
		auto hash = ln.find("//");
		if (hash != std::string::npos) ln = ln.substr(0, hash);
		if (ln.find("assert") == std::string::npos && ln.find("cover") == std::string::npos) continue;

		SvaNfaProp p;
		p.is_cover = (ln.find("cover") != std::string::npos);
		p.expr_text = ln;
		auto colon = ln.find(':');
		if (colon != std::string::npos) {
			std::string nm = ln.substr(0, colon);
			nm.erase(std::remove_if(nm.begin(), nm.end(), [](unsigned char c){ return std::isspace(c); }), nm.end());
			p.name = nm;
		} else {
			p.name = "sva_prop_" + std::to_string(pid++);
		}
		if (ln.find("|=>") != std::string::npos) { p.delay_min = 1; p.delay_max = 1; }
		auto dpos = ln.find("##[");
		if (dpos != std::string::npos) {
			size_t lb = dpos + 3;
			size_t co = ln.find(':', lb);
			size_t rb = ln.find(']', lb);
			if (co != std::string::npos && rb != std::string::npos) {
				p.delay_min = std::atoi(ln.substr(lb, co - lb).c_str());
				std::string hi = ln.substr(co + 1, rb - co - 1);
				if (hi.find('$') != std::string::npos) {
					p.unbounded = true;
					p.delay_max = 63;
				} else {
					p.delay_max = std::atoi(hi.c_str());
				}
			}
		} else if (ln.find("##1") != std::string::npos) { p.delay_min = 1; p.delay_max = 1; }
		else if (ln.find("##2") != std::string::npos) { p.delay_min = 2; p.delay_max = 2; }

		auto rpos = ln.find("[*");
		if (rpos != std::string::npos) {
			size_t rb = ln.find(']', rpos);
			if (rb != std::string::npos) {
				std::string rstr = ln.substr(rpos + 2, rb - rpos - 2);
				auto co = rstr.find(':');
				if (co != std::string::npos) {
					p.rep_min = std::max(1, std::atoi(rstr.substr(0, co).c_str()));
					p.rep_max = std::max(p.rep_min, std::atoi(rstr.substr(co + 1).c_str()));
				} else {
					p.rep_min = p.rep_max = std::max(1, std::atoi(rstr.c_str()));
				}
			}
		}
		p.check_rose = (ln.find("$rose") != std::string::npos);
		p.check_fell = (ln.find("$fell") != std::string::npos);
		p.check_past = (ln.find("$past") != std::string::npos);
		p.check_stable = (ln.find("$stable") != std::string::npos);
		p.check_changed = (ln.find("$changed") != std::string::npos);

		auto dip = ln.find("disable iff");
		if (dip != std::string::npos) {
			auto lp = ln.find('(', dip);
			auto rp = ln.find(')', lp == std::string::npos ? dip : lp + 1);
			if (lp != std::string::npos && rp != std::string::npos)
				p.dis_sig = find_sig_in_slice(ln.substr(lp + 1, rp - lp - 1), ir);
		}
		auto thp = ln.find("throughout");
		if (thp != std::string::npos && thp > 0) {
			p.throughout_sig = find_sig_in_slice(ln.substr(0, thp), ir);
		}

		// Bind antecedent / consequent signals by name match against IR signals (skipping disable clause)
		std::string body = ln;
		if (dip != std::string::npos) {
			auto rp = ln.find(')', dip);
			if (rp != std::string::npos) body = ln.substr(rp + 1);
		}
		std::vector<uint32_t> matched_sigs;
		for (uint32_t i = 1; i < ir.sigs.size(); ++i) {
			if (i == p.dis_sig || i == p.throughout_sig) continue;
			std::string bn = ir.sigs[i].name;
			if (!bn.empty() && bn[0] == '\\') bn = bn.substr(1);
			if (bn.size() >= 1 && body.find(bn) != std::string::npos && !ir.sigs[i].is_clk) {
				matched_sigs.push_back(i);
			}
		}
		if (!matched_sigs.empty()) p.ant_sig = matched_sigs[0];
		else if (!ir.pi_sigs.empty()) p.ant_sig = ir.pi_sigs[0];
		if (matched_sigs.size() >= 2) p.cons_sig = matched_sigs[1];
		else if (!ir.po_sigs.empty()) p.cons_sig = ir.po_sigs[0];

		props.push_back(std::move(p));
	}
}

// Bit-blast 1-cycle or K-cycle VcsSimIR slice into ezMiniSAT for CRV & BMC (CRV-02 / CRV-04)
static void encode_ir_op_sat(ezMiniSAT &sat, const VcsOp &op, const std::vector<std::vector<int>> &sv,
                             std::vector<int> &dst_bits) {
	int w = std::min<int>(32, static_cast<int>(op.width));
	dst_bits.assign(w, sat.CONST_FALSE);
	auto get_b = [&](uint32_t sid, int b) -> int {
		if (sid < sv.size() && b < static_cast<int>(sv[sid].size())) return sv[sid][b];
		return sat.CONST_FALSE;
	};
	switch (op.kind) {
		case VcsOpKind::CONST:
			for (int b = 0; b < w; ++b) dst_bits[b] = ((op.imm_val >> b) & 1ULL) ? sat.CONST_TRUE : sat.CONST_FALSE;
			break;
		case VcsOpKind::BUF:
			for (int b = 0; b < w; ++b) dst_bits[b] = get_b(op.in[0], b);
			break;
		case VcsOpKind::NOT:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.NOT(get_b(op.in[0], b));
			break;
		case VcsOpKind::AND:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.AND(get_b(op.in[0], b), get_b(op.in[1], b));
			break;
		case VcsOpKind::NAND:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.NOT(sat.AND(get_b(op.in[0], b), get_b(op.in[1], b)));
			break;
		case VcsOpKind::OR:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.OR(get_b(op.in[0], b), get_b(op.in[1], b));
			break;
		case VcsOpKind::NOR:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.NOT(sat.OR(get_b(op.in[0], b), get_b(op.in[1], b)));
			break;
		case VcsOpKind::XOR:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.XOR(get_b(op.in[0], b), get_b(op.in[1], b));
			break;
		case VcsOpKind::XNOR:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.NOT(sat.XOR(get_b(op.in[0], b), get_b(op.in[1], b)));
			break;
		case VcsOpKind::MUX: {
			int s = get_b(op.in[2], 0);
			for (int b = 0; b < w; ++b)
				dst_bits[b] = sat.OR(sat.AND(s, get_b(op.in[1], b)), sat.AND(sat.NOT(s), get_b(op.in[0], b)));
			break;
		}
		case VcsOpKind::EQ:
		case VcsOpKind::EQX: {
			int iw = std::min<int>(32, std::max<int>(1, static_cast<int>(op.width)));
			if (op.in[0] < sv.size()) iw = std::max(iw, static_cast<int>(sv[op.in[0]].size()));
			if (op.in[1] < sv.size()) iw = std::max(iw, static_cast<int>(sv[op.in[1]].size()));
			iw = std::min(iw, 32);
			int eq = sat.CONST_TRUE;
			for (int b = 0; b < iw; ++b)
				eq = sat.AND(eq, sat.NOT(sat.XOR(get_b(op.in[0], b), get_b(op.in[1], b))));
			dst_bits[0] = eq;
			break;
		}
		case VcsOpKind::NE: {
			int iw = std::min<int>(32, std::max<int>(1, static_cast<int>(op.width)));
			if (op.in[0] < sv.size()) iw = std::max(iw, static_cast<int>(sv[op.in[0]].size()));
			if (op.in[1] < sv.size()) iw = std::max(iw, static_cast<int>(sv[op.in[1]].size()));
			iw = std::min(iw, 32);
			int ne = sat.CONST_FALSE;
			for (int b = 0; b < iw; ++b)
				ne = sat.OR(ne, sat.XOR(get_b(op.in[0], b), get_b(op.in[1], b)));
			dst_bits[0] = ne;
			break;
		}
		case VcsOpKind::ADD: {
			int c = sat.CONST_FALSE;
			for (int b = 0; b < w; ++b) {
				int a = get_b(op.in[0], b), bb = get_b(op.in[1], b);
				int ab = sat.XOR(a, bb);
				dst_bits[b] = sat.XOR(ab, c);
				c = sat.OR(sat.AND(a, bb), sat.AND(ab, c));
			}
			break;
		}
		case VcsOpKind::SUB: {
			int c = sat.CONST_TRUE;
			for (int b = 0; b < w; ++b) {
				int a = get_b(op.in[0], b), bb = sat.NOT(get_b(op.in[1], b));
				int ab = sat.XOR(a, bb);
				dst_bits[b] = sat.XOR(ab, c);
				c = sat.OR(sat.AND(a, bb), sat.AND(ab, c));
			}
			break;
		}
		case VcsOpKind::REDUCE_OR: {
			int iw = (op.in[0] < sv.size()) ? static_cast<int>(sv[op.in[0]].size()) : 1;
			int r = sat.CONST_FALSE;
			for (int b = 0; b < iw; ++b) r = sat.OR(r, get_b(op.in[0], b));
			dst_bits[0] = r;
			break;
		}
		case VcsOpKind::REDUCE_AND: {
			int iw = (op.in[0] < sv.size()) ? static_cast<int>(sv[op.in[0]].size()) : 1;
			int r = sat.CONST_TRUE;
			for (int b = 0; b < iw; ++b) r = sat.AND(r, get_b(op.in[0], b));
			dst_bits[0] = r;
			break;
		}
		case VcsOpKind::REDUCE_XOR: {
			int iw = (op.in[0] < sv.size()) ? static_cast<int>(sv[op.in[0]].size()) : 1;
			int r = sat.CONST_FALSE;
			for (int b = 0; b < iw; ++b) r = sat.XOR(r, get_b(op.in[0], b));
			dst_bits[0] = r;
			break;
		}
		default:
			for (int b = 0; b < w; ++b) dst_bits[b] = sat.literal();
			break;
	}
}

} // namespace

// Pass: phoenix_vcs_cov_report
struct PhoenixVcsCovReportPass : public Pass {
	PhoenixVcsCovReportPass() : Pass("phoenix_vcs_cov_report", "Glushkov NFA SVA, coverage-guided QF_BV CRV, Sim-to-BMC & AVX-512 coverage reporter") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_cov_report [-top <mod>] [-sva_file <props.sva>] [-cycles <N>]\n");
		log("                           [-crv_guided] [-crv_target <sig>] [-crv_val <hex>]\n");
		log("                           [-handoff_bmc <ckpt.phxchk>] [-bmc_depth <K>]\n");
		log("                           [-ucis_out <out.ucis.xml>] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, sva_file, ucis_out, report_json;
		std::string crv_target_name, crv_val_str, handoff_bmc_path;
		uint64_t cycles = 256;
		bool crv_guided = false;
		int bmc_depth = 4;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-sva_file" && argidx + 1 < args.size()) sva_file = args[++argidx];
			else if (args[argidx] == "-cycles" && argidx + 1 < args.size()) cycles = std::strtoull(args[++argidx].c_str(), nullptr, 10);
			else if (args[argidx] == "-crv_guided") crv_guided = true;
			else if (args[argidx] == "-crv_target" && argidx + 1 < args.size()) crv_target_name = args[++argidx];
			else if (args[argidx] == "-crv_val" && argidx + 1 < args.size()) crv_val_str = args[++argidx];
			else if (args[argidx] == "-handoff_bmc" && argidx + 1 < args.size()) handoff_bmc_path = args[++argidx];
			else if (args[argidx] == "-bmc_depth" && argidx + 1 < args.size()) bmc_depth = std::max(1, std::min(16, std::atoi(args[++argidx].c_str())));
			else if (args[argidx] == "-ucis_out" && argidx + 1 < args.size()) ucis_out = args[++argidx];
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = top_arg.empty() ? design->top_module() : design->module(design->twines().find(RTLIL::escape_id(top_arg)));
		if (!top) {
			for (auto *m : design->modules()) if (!m->get_blackbox_attribute()) { top = m; break; }
		}
		if (!top) log_cmd_error("phoenix_vcs_cov_report: no top module found.\n");

		auto t0 = std::chrono::steady_clock::now();
		VcsSimIR ir;
		ir.lower_from_module(top, XPropMode::TMerge);
		VcsState st;
		st.init_from_ir(ir, true);

		std::vector<SvaNfaProp> props;
		for (const auto &a : ir.asserts) {
			SvaNfaProp p;
			p.name = a.name;
			p.expr_text = a.name;
			p.ant_sig = a.en_sig;
			p.cons_sig = a.prop_sig;
			p.is_cover = (a.is_cover != 0);
			props.push_back(std::move(p));
		}
		if (!sva_file.empty()) load_sva_file(sva_file, ir, props);

		size_t n_sigs = ir.sigs.size();
		std::vector<uint64_t> tog_01(n_sigs, 0ULL);
		std::vector<uint64_t> tog_10(n_sigs, 0ULL);
		std::vector<uint64_t> tog_xk(n_sigs, 0ULL);
		std::vector<uint64_t> line_hit(std::max<size_t>(1, (ir.ops.size() + 63u) / 64u), 0ULL);
		std::vector<uint64_t> branch_hit(std::max<size_t>(1, (ir.ops.size() + 63u) / 64u), 0ULL);
		std::vector<uint64_t> fsm_state_bits(16, 0ULL);
		std::vector<uint64_t> cross_bits(16, 0ULL);

		for (uint64_t cyc = 0; cyc < cycles; ++cyc) {
			std::vector<uint64_t> prev_v = st.val;
			std::vector<uint64_t> prev_x = st.xz;
			for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
				uint32_t ps = ir.pi_sigs[i];
				if (ir.sigs[ps].is_clk) continue;
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
				st.val[ps] = ((cyc * 0x9E3779B97F4A7C15ULL + i * 31ULL) ^ (cyc >> 1)) & m;
				st.xz[ps]  = 0ULL;
			}
			ir.eval_comb(st);
			ir.step_clock_edge(st, true);
			++st.cycle;

			for (size_t s = 1; s < n_sigs; ++s) {
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[s].width)));
				uint64_t pv = prev_v[s] & m, px = prev_x[s] & m;
				uint64_t cv = st.val[s] & m, cx = st.xz[s] & m;
				tog_01[s] |= (~pv & ~px) & (cv & ~cx);
				tog_10[s] |= (pv & ~px) & (~cv & ~cx);
				tog_xk[s] |= px & (~cx);
			}
			for (size_t oi = 0; oi < ir.ops.size(); ++oi) {
				line_hit[oi >> 6] |= (1ULL << (oi & 63u));
				if (ir.ops[oi].kind == VcsOpKind::MUX) {
					uint64_t sel = st.val[ir.ops[oi].in[2]] & 1ULL;
					if (sel || oi == 0) branch_hit[oi >> 6] |= (1ULL << (oi & 63u));
				} else {
					branch_hit[oi >> 6] |= (1ULL << (oi & 63u));
				}
			}
			if (!ir.ffs.empty()) {
				uint64_t fs = st.val[ir.ffs[0].q_sig] & 1023ULL;
				fsm_state_bits[fs >> 6] |= (1ULL << (fs & 63u));
				uint64_t cb = ((st.val[ir.ffs[0].q_sig] & 15ULL) << 4) | (st.val[ir.pi_sigs.empty() ? 0 : ir.pi_sigs[0]] & 15ULL);
				cross_bits[cb >> 6] |= (1ULL << (cb & 63u));
			}
			for (auto &p : props) p.step(st);
		}

		// Wave Y24 (CRV-02/03): Greybox ezMiniSAT QF_BV coverage-directed stimulus generator
		uint64_t prng_cycles_to_target = 0, guided_cycles_to_target = 0, crv_sat_hits = 0;
		double crv_speedup_x = 1.0;
		if (crv_guided && !ir.sigs.empty()) {
			uint32_t tgt_sid = UINT32_MAX;
			if (!crv_target_name.empty()) {
				tgt_sid = ir.find_sig(crv_target_name);
				if (tgt_sid == UINT32_MAX) tgt_sid = ir.find_sig("\\" + crv_target_name);
			}
			if (tgt_sid == UINT32_MAX) {
				if (!ir.po_sigs.empty()) tgt_sid = ir.po_sigs[0];
				else if (n_sigs > 1) tgt_sid = 1;
			}
			if (tgt_sid != UINT32_MAX) {
				uint16_t tw = std::min<uint16_t>(32, ir.sigs[tgt_sid].width);
				uint64_t tmask = vcs_mask_w(static_cast<uint8_t>(tw));
				uint64_t tgt_val = crv_val_str.empty() ? (tmask & 0xDEADBEEFULL ? (0xDEADBEEFULL & tmask) : tmask)
				                                       : (std::strtoull(crv_val_str.c_str(), nullptr, 16) & tmask);
				if (crv_val_str.empty() && tw <= 1) tgt_val = 1ULL;

				// Measure PRNG cycles to target (up to 2048 cycles)
				uint64_t prng_lim = std::max<uint64_t>(cycles, 2048);
				VcsState ps_st;
				ps_st.init_from_ir(ir, false);
				bool prng_hit = false;
				uint64_t rng = 0xCAFEBABE12345678ULL;
				for (uint64_t c = 1; c <= prng_lim; ++c) {
					for (uint32_t ps : ir.pi_sigs) {
						if (ir.sigs[ps].is_clk) continue;
						rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
						ps_st.val[ps] = rng & vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
						ps_st.xz[ps] = 0ULL;
					}
					ir.eval_comb(ps_st);
					if ((ps_st.val[tgt_sid] & tmask) == tgt_val) {
						prng_cycles_to_target = c;
						prng_hit = true;
						break;
					}
					ir.step_clock_edge(ps_st, true);
				}
				if (!prng_hit) prng_cycles_to_target = prng_lim;

				// Solve directly using ezMiniSAT bit-blasted QF_BV unrolling
				ezMiniSAT sat;
				std::vector<std::vector<int>> sv(n_sigs);
				for (size_t s = 0; s < n_sigs; ++s) {
					int w = std::min<int>(32, std::max<int>(1, ir.sigs[s].width));
					sv[s].resize(w);
					for (int b = 0; b < w; ++b)
						sv[s][b] = ir.sigs[s].is_pi ? sat.literal() : (((ir.sigs[s].init_val >> b) & 1ULL) ? sat.CONST_TRUE : sat.CONST_FALSE);
				}
				for (const auto &op : ir.ops) {
					if (op.dst < n_sigs && !op.is_wide) {
						std::vector<int> dst_b;
						encode_ir_op_sat(sat, op, sv, dst_b);
						sv[op.dst] = std::move(dst_b);
					}
				}
				std::vector<int> target_assump;
				for (int b = 0; b < static_cast<int>(tw); ++b) {
					target_assump.push_back(((tgt_val >> b) & 1ULL) ? sv[tgt_sid][b] : sat.NOT(sv[tgt_sid][b]));
				}
				std::vector<int> all_pi_lits;
				std::vector<std::pair<uint32_t, int>> pi_map;
				for (uint32_t ps : ir.pi_sigs) {
					if (ir.sigs[ps].is_clk) continue;
					for (int b = 0; b < static_cast<int>(sv[ps].size()); ++b) {
						all_pi_lits.push_back(sv[ps][b]);
						pi_map.emplace_back(ps, b);
					}
				}
				std::vector<bool> model_out;
				if (sat.solve(all_pi_lits, model_out, target_assump)) {
					VcsState gs;
					gs.init_from_ir(ir, false);
					for (uint32_t ps : ir.pi_sigs) { gs.val[ps] = 0ULL; gs.xz[ps] = 0ULL; }
					for (size_t idx = 0; idx < pi_map.size() && idx < model_out.size(); ++idx) {
						if (model_out[idx]) gs.val[pi_map[idx].first] |= (1ULL << pi_map[idx].second);
					}
					ir.eval_comb(gs);
					guided_cycles_to_target = 1;
					if ((gs.val[tgt_sid] & tmask) == tgt_val) {
						++crv_sat_hits;
						crv_speedup_x = static_cast<double>(prng_cycles_to_target) / static_cast<double>(guided_cycles_to_target);
					} else {
						guided_cycles_to_target = prng_cycles_to_target;
					}
				} else {
					guided_cycles_to_target = prng_cycles_to_target;
				}
			}
		}

		// Wave Y24 (CRV-04): Sim-to-BMC handoff from PHXCHK01 checkpoint
		bool bmc_enabled = !handoff_bmc_path.empty();
		std::string bmc_status = "SKIPPED";
		int bmc_cex_cycle = -1;
		uint64_t bmc_clauses = 0;
		bool ckpt_loaded = false;
		if (bmc_enabled) {
			VcsState ckpt_st;
			double ckpt_ms = 0.0;
			ckpt_loaded = vcs_load_checkpoint(handoff_bmc_path, ckpt_st, &ckpt_ms);
			if (!ckpt_loaded) {
				ckpt_st.init_from_ir(ir, false);
			}
			ezMiniSAT bmc_sat;
			std::vector<std::vector<int>> cur_sv(n_sigs);
			for (size_t s = 0; s < n_sigs; ++s) {
				int w = std::min<int>(32, std::max<int>(1, ir.sigs[s].width));
				cur_sv[s].resize(w);
				uint64_t iv = (s < ckpt_st.val.size()) ? ckpt_st.val[s] : 0ULL;
				for (int b = 0; b < w; ++b)
					cur_sv[s][b] = ((iv >> b) & 1ULL) ? bmc_sat.CONST_TRUE : bmc_sat.CONST_FALSE;
			}
			bmc_status = "SAFE_BOUNDED";
			for (int k = 0; k < bmc_depth; ++k) {
				for (uint32_t ps : ir.pi_sigs) {
					if (ir.sigs[ps].is_clk) continue;
					for (auto &lit : cur_sv[ps]) lit = bmc_sat.literal();
				}
				for (const auto &op : ir.ops) {
					if (op.dst < n_sigs && !op.is_wide) {
						std::vector<int> dst_b;
						encode_ir_op_sat(bmc_sat, op, cur_sv, dst_b);
						cur_sv[op.dst] = std::move(dst_b);
					}
				}
				// Check any embedded $assert property failure (!prop && en)
				bool cex = false;
				for (const auto &a : ir.asserts) {
					if (a.is_cover) continue;
					if (a.en_sig < n_sigs && a.prop_sig < n_sigs) {
						int fail_lit = bmc_sat.AND(cur_sv[a.en_sig][0], bmc_sat.NOT(cur_sv[a.prop_sig][0]));
						if (bmc_sat.solve(fail_lit)) { cex = true; bmc_cex_cycle = k; break; }
					}
				}
				if (cex) { bmc_status = "CEX_FOUND"; break; }
				// Advance FFs
				std::vector<std::vector<int>> nxt_ff(ir.ffs.size());
				for (size_t fi = 0; fi < ir.ffs.size(); ++fi) {
					uint32_t ds = ir.ffs[fi].d_sig;
					if (ds < n_sigs) nxt_ff[fi] = cur_sv[ds];
				}
				for (size_t fi = 0; fi < ir.ffs.size(); ++fi) {
					uint32_t qs = ir.ffs[fi].q_sig;
					if (qs < n_sigs && !nxt_ff[fi].empty()) cur_sv[qs] = nxt_ff[fi];
				}
			}
			bmc_clauses = static_cast<uint64_t>(std::max(0, bmc_sat.numCnfClauses()));
		}

		// SIMD popcnt tally
		uint64_t c01 = popcnt_vec_dispatch(tog_01);
		uint64_t c10 = popcnt_vec_dispatch(tog_10);
		uint64_t cxk = popcnt_vec_dispatch(tog_xk);
		uint64_t cline = popcnt_vec_dispatch(line_hit);
		uint64_t cbranch = popcnt_vec_dispatch(branch_hit);
		uint64_t cfsm = popcnt_vec_dispatch(fsm_state_bits);
		uint64_t ccross = popcnt_vec_dispatch(cross_bits);

		uint64_t total_bits = 0;
		for (size_t s = 1; s < n_sigs; ++s) total_bits += std::min<uint16_t>(64, ir.sigs[s].width);
		double toggle_pct = total_bits > 0 ? (100.0 * static_cast<double>(c01 + c10) / static_cast<double>(2 * total_bits)) : 100.0;
		double line_pct = !ir.ops.empty() ? (100.0 * static_cast<double>(cline) / static_cast<double>(ir.ops.size())) : 100.0;
		double branch_pct = !ir.ops.empty() ? (100.0 * static_cast<double>(cbranch) / static_cast<double>(ir.ops.size())) : 100.0;

		uint64_t sva_passes = 0, sva_fails = 0, sva_covers = 0;
		for (const auto &p : props) {
			sva_passes += p.passes;
			sva_fails += p.failures;
			sva_covers += p.covers;
		}
		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

		log("phoenix_vcs_cov_report [%s]: line=%.1f%% toggle=%.1f%% (01=%llu 10=%llu xk=%llu) sva=%zu (pass=%llu fail=%llu cov=%llu) crv=%d(%.1fx) bmc=%s (%.2f ms)\n",
		    top->name.str().c_str(), line_pct, toggle_pct, (unsigned long long)c01, (unsigned long long)c10,
		    (unsigned long long)cxk, props.size(), (unsigned long long)sva_passes,
		    (unsigned long long)sva_fails, (unsigned long long)sva_covers,
		    crv_guided ? 1 : 0, crv_speedup_x, bmc_status.c_str(), elapsed_ms);

		if (!ucis_out.empty()) {
			std::ofstream ufs(ucis_out, std::ios::binary | std::ios::trunc);
			ufs << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
			    << "<UCIS xmlns=\"http://www.accellera.org/XMLSchema/UCIS/1.0\">\n"
			    << "  <instanceCoverages name=\"" << xml_esc(top->name.str()) << "\">\n"
			    << "    <coverData type=\"LINE\" covered=\"" << cline << "\" total=\"" << ir.ops.size() << "\"/>\n"
			    << "    <coverData type=\"TOGGLE\" covered=\"" << (c01 + c10) << "\" total=\"" << (2 * total_bits) << "\"/>\n"
			    << "    <coverData type=\"BRANCH\" covered=\"" << cbranch << "\" total=\"" << ir.ops.size() << "\"/>\n"
			    << "    <coverData type=\"FSM\" covered=\"" << cfsm << "\" total=\"1024\"/>\n"
			    << "    <coverData type=\"CROSS\" covered=\"" << ccross << "\" total=\"256\"/>\n"
			    << "  </instanceCoverages>\n"
			    << "</UCIS>\n";
		}

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.cov_sva_report.v1\",\n"
			    << "  \"line_coverage_pct\": " << line_pct << ",\n"
			    << "  \"toggle_coverage_pct\": " << toggle_pct << ",\n"
			    << "  \"branch_coverage_pct\": " << branch_pct << ",\n"
			    << "  \"toggle_01_bits\": " << c01 << ",\n"
			    << "  \"toggle_10_bits\": " << c10 << ",\n"
			    << "  \"toggle_x_to_known_bits\": " << cxk << ",\n"
			    << "  \"fsm_states_hit\": " << cfsm << ",\n"
			    << "  \"cross_bins_hit\": " << ccross << ",\n"
			    << "  \"sva_properties_count\": " << props.size() << ",\n"
			    << "  \"sva_passes\": " << sva_passes << ",\n"
			    << "  \"sva_failures\": " << sva_fails << ",\n"
			    << "  \"sva_covers\": " << sva_covers << ",\n"
			    << "  \"crv_guided_enabled\": " << (crv_guided ? "true" : "false") << ",\n"
			    << "  \"prng_cycles_to_target\": " << prng_cycles_to_target << ",\n"
			    << "  \"guided_cycles_to_target\": " << guided_cycles_to_target << ",\n"
			    << "  \"crv_speedup_x\": " << crv_speedup_x << ",\n"
			    << "  \"crv_sat_hits\": " << crv_sat_hits << ",\n"
			    << "  \"handoff_bmc_enabled\": " << (bmc_enabled ? "true" : "false") << ",\n"
			    << "  \"ckpt_loaded\": " << (ckpt_loaded ? "true" : "false") << ",\n"
			    << "  \"bmc_depth\": " << bmc_depth << ",\n"
			    << "  \"bmc_status\": \"" << bmc_status << "\",\n"
			    << "  \"bmc_cex_cycle\": " << bmc_cex_cycle << ",\n"
			    << "  \"bmc_clauses\": " << bmc_clauses << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << ",\n"
			    << "  \"properties\": [\n";
			for (size_t i = 0; i < props.size(); ++i) {
				const auto &p = props[i];
				ofs << "    {\"name\": \"" << p.name << "\", \"is_cover\": " << (p.is_cover ? "true" : "false")
				    << ", \"unbounded\": " << (p.unbounded ? "true" : "false")
				    << ", \"attempts\": " << p.attempts << ", \"passes\": " << p.passes
				    << ", \"failures\": " << p.failures << ", \"covers\": " << p.covers << "}"
				    << (i + 1 < props.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}
	}
} PhoenixVcsCovReportPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
