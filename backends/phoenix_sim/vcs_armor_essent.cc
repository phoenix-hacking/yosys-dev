/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y6 (M14 / VIR-01..06, JIT-01..06)
 *
 *  ESSENT hierarchical activity-mask scheduler + Yosys passes:
 *    - `phoenix_vcs_compile` (Gear-1 W^X JIT / Gear-2 256-shard Merkle native cache / ARMOR / ESSENT)
 *    - `phoenix_vcs_sim`     (unified driver for 2/4-state, +xprop, VCD/FST+.pidx, DPI-C, CoW checkpoints,
 *                             SLP AVX-512, RepCut multicore fibers & optional CXXRTL head-to-head timing)
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "backends/phoenix_sim/vcs_gpu_gem.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline double elapsed_ms_since(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

static std::string j_esc(const std::string &s) {
	std::string o;
	o.reserve(s.size() + 8);
	for (char c : s) {
		if (c == '\\') o += "\\\\";
		else if (c == '"') o += "\\\"";
		else if (c == '\n') o += "\\n";
		else if (c == '\r') o += "\\r";
		else if (c == '\t') o += "\\t";
		else o.push_back(c);
	}
	return o;
}

static XPropMode parse_xprop(const std::string &s) {
	if (s == "tmerge") return XPropMode::TMerge;
	if (s == "xmerge") return XPropMode::XMerge;
	return XPropMode::Off;
}

static const char *xprop_name(XPropMode m) {
	if (m == XPropMode::TMerge) return "tmerge";
	if (m == XPropMode::XMerge) return "xmerge";
	return "off";
}

// Parse simple stimulus file format:
//   Each line: "<signal_name> <value_hex_or_4state>" or "STEP <n>"
struct StimCmd {
	bool is_step = false;
	int steps = 1;
	std::string sig;
	std::string val_str;
};

static std::vector<StimCmd> load_stim_file(const std::string &path) {
	std::vector<StimCmd> cmds;
	std::ifstream ifs(path);
	if (!ifs) return cmds;
	std::string ln;
	while (std::getline(ifs, ln)) {
		auto hash = ln.find('#');
		if (hash != std::string::npos) ln = ln.substr(0, hash);
		std::istringstream iss(ln);
		std::string tok;
		if (!(iss >> tok)) continue;
		if (tok == "STEP" || tok == "step") {
			int n = 1;
			iss >> n;
			cmds.push_back({true, std::max(1, n), "", ""});
		} else {
			std::string v;
			if (iss >> v) cmds.push_back({false, 0, tok, v});
		}
	}
	return cmds;
}

static void parse_4state_literal(const std::string &lit, uint16_t width, uint64_t &val_out, uint64_t &xz_out) {
	val_out = 0;
	xz_out = 0;
	std::string s = lit;
	// Allow hex 0x..., or Verilog-like 4'b10xz / binary string
	auto tick = s.find('\'');
	if (tick != std::string::npos && tick + 2 <= s.size()) {
		char base = static_cast<char>(std::tolower(static_cast<unsigned char>(s[tick + 1])));
		std::string digits = s.substr(tick + 2);
		if (base == 'h') {
			val_out = std::strtoull(digits.c_str(), nullptr, 16) & vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, width)));
			return;
		}
		if (base == 'd') {
			val_out = std::strtoull(digits.c_str(), nullptr, 10) & vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, width)));
			return;
		}
		if (base == 'b') {
			for (char c : digits) {
				if (c == '_') continue;
				val_out <<= 1; xz_out <<= 1;
				char cl = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (cl == '1') { val_out |= 1ULL; }
				else if (cl == 'x') { xz_out |= 1ULL; }
				else if (cl == 'z') { val_out |= 1ULL; xz_out |= 1ULL; }
			}
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, width)));
			val_out &= m; xz_out &= m;
			return;
		}
	}
	if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
		val_out = std::strtoull(s.c_str() + 2, nullptr, 16);
	} else {
		bool is_bin_4s = !s.empty();
		for (char c : s) {
			char cl = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (cl != '0' && cl != '1' && cl != 'x' && cl != 'z' && cl != '_') { is_bin_4s = false; break; }
		}
		if (is_bin_4s && (s.find('x') != std::string::npos || s.find('X') != std::string::npos ||
		                  s.find('z') != std::string::npos || s.find('Z') != std::string::npos)) {
			for (char c : s) {
				if (c == '_') continue;
				val_out <<= 1; xz_out <<= 1;
				char cl = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (cl == '1') { val_out |= 1ULL; }
				else if (cl == 'x') { xz_out |= 1ULL; }
				else if (cl == 'z') { val_out |= 1ULL; xz_out |= 1ULL; }
			}
		} else {
			val_out = std::strtoull(s.c_str(), nullptr, 10);
		}
	}
	uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, width)));
	val_out &= m;
	xz_out &= m;
}

static RTLIL::Module *find_top_mod(RTLIL::Design *design, const std::string &top_arg) {
	if (!top_arg.empty()) {
		RTLIL::IdString tid = design->twines().find(RTLIL::escape_id(top_arg));
		if (!tid.empty()) return design->module(tid);
	}
	RTLIL::Module *m = design->top_module();
	if (m) return m;
	for (auto *mod : design->modules())
		if (!mod->get_blackbox_attribute()) return mod;
	return nullptr;
}

// Persistent session cache so phoenix_vcs_compile -> phoenix_vcs_sim reuses compiled IR cleanly
struct VcsCachedSession {
	VcsSimIR ir;
	VcsGear1Jit g1;
	VcsGear2ShardCompiler g2;
	std::string mode;
	std::string cache_dir;
};

static std::unordered_map<std::string, std::unique_ptr<VcsCachedSession>> &vcs_sessions() {
	static std::unordered_map<std::string, std::unique_ptr<VcsCachedSession>> s;
	return s;
}

static void write_vcd_header(std::ostream &os, const VcsSimIR &ir) {
	os << "$timescale 1ps $end\n$scope module " << ir.top_name << " $end\n";
	for (uint32_t i = 1; i < ir.sigs.size(); ++i) {
		const auto &sg = ir.sigs[i];
		if (!sg.is_pi && !sg.is_po && !sg.is_ff_q) continue;
		std::string sym = "s" + std::to_string(i);
		os << "$var wire " << sg.width << " " << sym << " " << sg.name << " $end\n";
	}
	os << "$upscope $end\n$enddefinitions $end\n";
}

static void write_vcd_sample(std::ostream &os, const VcsSimIR &ir, const VcsState &st, uint64_t t_ps) {
	os << "#" << t_ps << "\n";
	for (uint32_t i = 1; i < ir.sigs.size(); ++i) {
		const auto &sg = ir.sigs[i];
		if (!sg.is_pi && !sg.is_po && !sg.is_ff_q) continue;
		std::string sym = "s" + std::to_string(i);
		if (sg.width == 1) {
			uint64_t v = st.val[i] & 1ULL;
			uint64_t x = st.xz[i] & 1ULL;
			char ch = x ? (v ? 'z' : 'x') : (v ? '1' : '0');
			os << ch << sym << "\n";
		} else {
			os << "b" << VcsSimIR::format_4state(st.val[i], st.xz[i], sg.width) << " " << sym << "\n";
		}
	}
}

// ESSENT activity-mask-guarded evaluation over VcsSimIR
static void eval_comb_essent(const VcsSimIR &ir, VcsState &st, EssentActivityTracker &tr) {
	if (ir.num_groups <= 1 || st.group_dirty.empty()) {
		tr.groups_checked += 1;
		tr.ops_evaluated += ir.ops.size();
		ir.eval_comb(st);
		return;
	}
	for (const auto &op : ir.ops) {
		uint32_t gid = op.group_id;
		uint64_t widx = gid >> 6;
		uint64_t bit = 1ULL << (gid & 63u);
		if (widx < st.group_dirty.size() && (st.group_dirty[widx] & bit) == 0ULL) {
			++tr.groups_skipped;
			continue;
		}
		++tr.groups_checked;
		++tr.ops_evaluated;
		uint64_t ov = st.val[op.dst], ox = st.xz[op.dst];
		ir.eval_op_dual_rail(op, st.val, st.xz);
		if (st.val[op.dst] != ov || st.xz[op.dst] != ox) {
			if (widx < st.group_dirty.size()) st.group_dirty[widx] |= bit;
		}
	}
}

// Pure reference single-core interpreter (baseline comparison)
static double eval_reference_scalar_cycles(const VcsSimIR &ir, VcsState &st, uint64_t cycles, uint64_t toggle_mask) {
	auto t0 = std::chrono::steady_clock::now();
	for (uint64_t c = 0; c < cycles; ++c) {
		if (toggle_mask != 0) {
			for (size_t i = 0; i < ir.pi_sigs.size(); ++i) {
				uint32_t ps = ir.pi_sigs[i];
				if (ir.sigs[ps].is_clk || ir.sigs[ps].is_rst) continue;
				st.val[ps] = ((c * 0x9E3779B97F4A7C15ULL + i * 17ULL) ^ toggle_mask) &
				             vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[ps].width)));
				st.xz[ps] = 0;
			}
		}
		ir.eval_comb(st);
		ir.step_clock_edge(st, true);
		++st.cycle;
	}
	ir.eval_comb(st);
	return elapsed_ms_since(t0);
}

} // namespace

// ===========================================================================
// Pass: phoenix_vcs_compile
// ===========================================================================
struct PhoenixVcsCompilePass : public Pass {
	PhoenixVcsCompilePass() : Pass("phoenix_vcs_compile", "Compile design into Phoenix::VcsEngine IR (Gear-1 W^X JIT / Gear-2 256-shard Merkle cache / ARMOR / ESSENT)") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_compile [-top <mod>] [-mode jit|native-cached|slp|repcut|gpu]\n");
		log("                        [-xprop off|tmerge|xmerge] [-cache_dir <dir>] [-shards <N>]\n");
		log("                        [-parallel_lower] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, mode = "jit", xprop_s = "off", cache_dir = ".phx_vcs_cache", report_json;
		int max_shards = 256;
		bool parallel_lower = false;
		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-mode" && argidx + 1 < args.size()) mode = args[++argidx];
			else if (args[argidx] == "-xprop" && argidx + 1 < args.size()) xprop_s = args[++argidx];
			else if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) cache_dir = args[++argidx];
			else if (args[argidx] == "-shards" && argidx + 1 < args.size()) max_shards = std::atoi(args[++argidx].c_str());
			else if (args[argidx] == "-parallel_lower") parallel_lower = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = find_top_mod(design, top_arg);
		if (!top) log_cmd_error("phoenix_vcs_compile: no top module found.\n");

		auto t0 = std::chrono::steady_clock::now();
		auto sess = std::make_unique<VcsCachedSession>();
		sess->mode = mode;
		sess->cache_dir = cache_dir;
		double par_lower_ms = 0.0;
		bool lower_ok = parallel_lower
			? sess->ir.lower_parallel_sharded(top, parse_xprop(xprop_s), 4, &par_lower_ms)
			: sess->ir.lower_from_module(top, parse_xprop(xprop_s));
		if (!lower_ok)
			log_error("phoenix_vcs_compile: failed to lower module '%s'.\n", top->name.str().c_str());

		double lower_ms = elapsed_ms_since(t0);
		if (!parallel_lower) par_lower_ms = lower_ms;
		bool g1_ok = sess->g1.compile(sess->ir, true);
		bool g2_ok = true;
		if (mode == "native-cached") {
			g2_ok = sess->g2.compile_sharded(sess->ir, cache_dir, max_shards);
		}
		double total_compile_ms = elapsed_ms_since(t0);
		const auto &ar = sess->g1.armor_stats();

		log("phoenix_vcs_compile [%s/%s]: sigs=%zu ops=%zu (2s=%u 4s=%u wide=%u) mems=%zu latches=%zu ffs=%zu wx_jit=%d shards=%u (hit=%u rebuilt=%u) compile=%.2f ms\n",
		    top->name.str().c_str(), mode.c_str(), sess->ir.sigs.size(), sess->ir.ops.size(),
		    sess->ir.two_state_ops, sess->ir.four_state_ops, sess->ir.wide_ops,
		    sess->ir.mems.size(), sess->ir.latches.size(), sess->ir.ffs.size(),
		    sess->g1.using_wx_jit() ? 1 : 0, sess->g2.shards_total(),
		    sess->g2.shards_cached(), sess->g2.shards_rebuilt(), total_compile_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.compile_report.v1\",\n"
			    << "  \"top\": \"" << j_esc(top->name.str()) << "\",\n"
			    << "  \"mode\": \"" << j_esc(mode) << "\",\n"
			    << "  \"xprop\": \"" << xprop_s << "\",\n"
			    << "  \"ok\": " << ((g1_ok && g2_ok) ? "true" : "false") << ",\n"
			    << "  \"signals\": " << sess->ir.sigs.size() << ",\n"
			    << "  \"ops\": " << sess->ir.ops.size() << ",\n"
			    << "  \"ffs\": " << sess->ir.ffs.size() << ",\n"
			    << "  \"latches\": " << sess->ir.latches.size() << ",\n"
			    << "  \"mems\": " << sess->ir.mems.size() << ",\n"
			    << "  \"wide_ops\": " << sess->ir.wide_ops << ",\n"
			    << "  \"parallel_lower\": " << (parallel_lower ? "true" : "false") << ",\n"
			    << "  \"parallel_lower_ms\": " << par_lower_ms << ",\n"
			    << "  \"two_state_ops\": " << sess->ir.two_state_ops << ",\n"
			    << "  \"four_state_ops\": " << sess->ir.four_state_ops << ",\n"
			    << "  \"feedback_arcs_broken\": " << sess->ir.feedback_arcs_broken << ",\n"
			    << "  \"merkle_digest_hex\": \"" << std::hex << sess->ir.merkle_digest << std::dec << "\",\n"
			    << "  \"wx_jit_active\": " << (sess->g1.using_wx_jit() ? "true" : "false") << ",\n"
			    << "  \"wx4s_jit_active\": " << (sess->g1.using_wx4s_jit() ? "true" : "false") << ",\n"
			    << "  \"wx_errno\": " << sess->g1.wx_errno() << ",\n"
			    << "  \"jit_code_bytes\": " << sess->g1.jit_code_bytes() << ",\n"
			    << "  \"reg_alloc_hits\": " << sess->g1.reg_alloc_hits() << ",\n"
			    << "  \"jit_4state_ops\": " << sess->g1.jit_4state_ops() << ",\n"
			    << "  \"essent_native_jumps\": " << sess->g1.essent_native_jumps() << ",\n"
			    << "  \"armor_ops_before\": " << ar.ops_before << ",\n"
			    << "  \"armor_ops_after\": " << ar.ops_after << ",\n"
			    << "  \"armor_macro_ops_fused\": " << ar.macro_ops_fused << ",\n"
			    << "  \"armor_unique_templates\": " << ar.unique_templates << ",\n"
			    << "  \"armor_l1i_reduction_ratio\": " << ar.l1i_reduction_ratio << ",\n"
			    << "  \"gear1_compile_ms\": " << sess->g1.compile_ms() << ",\n"
			    << "  \"gear2_shards_total\": " << sess->g2.shards_total() << ",\n"
			    << "  \"gear2_shards_cached\": " << sess->g2.shards_cached() << ",\n"
			    << "  \"gear2_shards_rebuilt\": " << sess->g2.shards_rebuilt() << ",\n"
			    << "  \"gear2_compile_ms\": " << sess->g2.compile_ms() << ",\n"
			    << "  \"lower_ms\": " << lower_ms << ",\n"
			    << "  \"total_compile_ms\": " << total_compile_ms << "\n"
			    << "}\n";
		}
		vcs_sessions()[top->name.str()] = std::move(sess);
	}
} PhoenixVcsCompilePass;

// ===========================================================================
// Pass: phoenix_vcs_sim
// ===========================================================================
struct PhoenixVcsSimPass : public Pass {
	PhoenixVcsSimPass() : Pass("phoenix_vcs_sim", "Run Phoenix::VcsEngine compiled simulation (2/4-state, +xprop, JIT, SLP, RepCut, FST, DPI-C, CoW checkpoints)") {}

	void help() override {
		log("\n");
		log("    phoenix_vcs_sim [-top <mod>] [-mode jit|native-cached|slp|repcut|gpu|scalar]\n");
		log("                    [-xprop off|tmerge|xmerge] [-cycles <N>] [-threads <T>]\n");
		log("                    [-stim <file>] [-vcd <out.vcd>] [-fst <out.fst>] [-pidx <out.pidx>]\n");
		log("                    [-dpi_so <lib.so>] [-dpi_steps <N>] [-start_x]\n");
		log("                    [-checkpoint_save <file>] [-checkpoint_load <file>]\n");
		log("                    [-clocks \"clk_a:1000,clk_b:1370\"]\n");
		log("                    [-cache_dir <dir>] [-bench_essent] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_arg, mode = "jit", xprop_s = "off", stim_p, vcd_p, fst_p, pidx_p;
		std::string dpi_so, ckpt_save, ckpt_load, clocks_s, cache_dir = ".phx_vcs_cache", report_json;
		uint64_t cycles = 100;
		int threads = 1;
		int dpi_steps = 4;
		bool start_x = false;
		bool bench_essent = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) top_arg = args[++argidx];
			else if (args[argidx] == "-mode" && argidx + 1 < args.size()) mode = args[++argidx];
			else if (args[argidx] == "-xprop" && argidx + 1 < args.size()) xprop_s = args[++argidx];
			else if (args[argidx] == "-cycles" && argidx + 1 < args.size()) cycles = std::strtoull(args[++argidx].c_str(), nullptr, 10);
			else if (args[argidx] == "-threads" && argidx + 1 < args.size()) threads = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-stim" && argidx + 1 < args.size()) stim_p = args[++argidx];
			else if (args[argidx] == "-vcd" && argidx + 1 < args.size()) vcd_p = args[++argidx];
			else if (args[argidx] == "-fst" && argidx + 1 < args.size()) fst_p = args[++argidx];
			else if (args[argidx] == "-pidx" && argidx + 1 < args.size()) pidx_p = args[++argidx];
			else if (args[argidx] == "-dpi_so" && argidx + 1 < args.size()) dpi_so = args[++argidx];
			else if (args[argidx] == "-dpi_steps" && argidx + 1 < args.size()) dpi_steps = std::max(1, std::atoi(args[++argidx].c_str()));
			else if (args[argidx] == "-checkpoint_save" && argidx + 1 < args.size()) ckpt_save = args[++argidx];
			else if (args[argidx] == "-checkpoint_load" && argidx + 1 < args.size()) ckpt_load = args[++argidx];
			else if (args[argidx] == "-clocks" && argidx + 1 < args.size()) clocks_s = args[++argidx];
			else if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) cache_dir = args[++argidx];
			else if (args[argidx] == "-start_x") start_x = true;
			else if (args[argidx] == "-bench_essent") bench_essent = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		RTLIL::Module *top = find_top_mod(design, top_arg);
		if (!top) log_cmd_error("phoenix_vcs_sim: no top module found.\n");

		VcsSimIR local_ir;
		VcsGear1Jit local_g1;
		VcsGear2ShardCompiler local_g2;
		const VcsSimIR *ir = &local_ir;
		VcsGear1Jit *g1 = &local_g1;
		VcsGear2ShardCompiler *g2 = &local_g2;

		auto t_comp0 = std::chrono::steady_clock::now();
		if (!local_ir.lower_from_module(top, parse_xprop(xprop_s)))
			log_error("phoenix_vcs_sim: failed to lower '%s'.\n", top->name.str().c_str());
		local_g1.compile(local_ir, true);
		if (mode == "native-cached") local_g2.compile_sharded(local_ir, cache_dir, 256);
		double compile_ms = elapsed_ms_since(t_comp0);

		VcsState st;
		st.init_from_ir(*ir, start_x);
		vcs_bind_active_context(ir, &st);

		// Checkpoint load before run
		double ckpt_load_ms = 0.0;
		bool ckpt_load_ok = false;
		if (!ckpt_load.empty()) {
			ckpt_load_ok = vcs_load_checkpoint(ckpt_load, st, &ckpt_load_ms);
		}

		std::ofstream vcd_ofs;
		if (!vcd_p.empty()) {
			vcd_ofs.open(vcd_p, std::ios::binary | std::ios::trunc);
			if (vcd_ofs) write_vcd_header(vcd_ofs, *ir);
		}

		double sim_ms = 0.0;
		double ref_scalar_ms = 0.0;
		uint64_t cycles_run = 0;
		uint64_t checksum = 0;
		int mid_barriers = 0;
		double rep_overhead_pct = 0.0;
		EssentActivityTracker essent_tr;

		if (!clocks_s.empty()) {
			// Parse "clk_a:1000,clk_b:1370" into IEEE 1800 multi-clock wheel (MEM-05)
			std::vector<VcsClockSpec> clk_specs;
			std::istringstream css(clocks_s);
			std::string item;
			while (std::getline(css, item, ',')) {
				auto col = item.find(':');
				if (col == std::string::npos) continue;
				VcsClockSpec sp;
				sp.name = item.substr(0, col);
				sp.period_ps = std::max<uint64_t>(2, std::strtoull(item.substr(col + 1).c_str(), nullptr, 10));
				sp.next_edge_ps = sp.period_ps / 2;
				sp.next_rising = true;
				sp.sig_id = ir->find_sig(sp.name);
				if (sp.sig_id == UINT32_MAX) sp.sig_id = ir->find_sig("\\" + sp.name);
				clk_specs.push_back(std::move(sp));
			}
			uint64_t base_period = clk_specs.empty() ? 1000ULL : clk_specs[0].period_ps;
			auto t0 = std::chrono::steady_clock::now();
			ir->step_multi_clock_sim(st, clk_specs, cycles * base_period);
			sim_ms = elapsed_ms_since(t0);
			cycles_run = cycles;
		} else if (!stim_p.empty()) {
			auto cmds = load_stim_file(stim_p);
			auto t0 = std::chrono::steady_clock::now();
			for (const auto &cmd : cmds) {
				if (cmd.is_step) {
					for (int k = 0; k < cmd.steps; ++k) {
						ir->eval_comb(st);
						if (vcd_ofs) write_vcd_sample(vcd_ofs, *ir, st, st.cycle * 1000ULL + 500ULL);
						ir->step_clock_edge(st, true);
						++st.cycle;
						++cycles_run;
						ir->eval_comb(st);
						if (vcd_ofs) write_vcd_sample(vcd_ofs, *ir, st, st.cycle * 1000ULL);
					}
				} else {
					uint32_t sid = ir->find_sig(cmd.sig);
					if (sid == UINT32_MAX) sid = ir->find_sig("\\" + cmd.sig);
					if (sid != UINT32_MAX) {
						uint64_t v = 0, x = 0;
						parse_4state_literal(cmd.val_str, ir->sigs[sid].width, v, x);
						st.val[sid] = v;
						st.xz[sid] = x;
						ir->eval_comb(st);
					}
				}
			}
			sim_ms = elapsed_ms_since(t0);
		} else if (mode == "repcut") {
			auto pr = run_repcut_partition_sim(*ir, threads, 15.0, cycles);
			sim_ms = pr.elapsed_ms;
			cycles_run = pr.cycles_run;
			checksum = pr.output_checksum;
			mid_barriers = pr.mid_cycle_barriers;
			rep_overhead_pct = pr.replication_overhead_pct;
		} else if (mode == "slp") {
			auto sr = run_slp_avx512_sim(*ir, cycles, true);
			sim_ms = sr.elapsed_ms;
			cycles_run = sr.cycles_run;
			checksum = sr.checksum;
		} else if (mode == "armor_intra") {
			auto ai = run_armor_intra_design_sim(*ir, cycles, 8, true);
			sim_ms = ai.elapsed_ms;
			cycles_run = ai.cycles_run;
			checksum = ai.checksum;
			log("phoenix_vcs_sim armor_intra: backend=%s tiles=%u templates=%u dedup_saved=%u mismatches=%u\n",
			    ai.backend.c_str(), ai.tiles_packed, ai.unique_templates, ai.dedup_ops_saved, ai.cpu_mismatches);
		} else if (mode == "gpu") {
			auto gr = run_gem_boomerang_emul(*ir, 512, static_cast<uint32_t>(cycles), FaultMode::None, AccelContext::instance().select_tier("auto"));
			sim_ms = gr.elapsed_ms;
			cycles_run = gr.cycles;
			checksum = gr.lane0_checksum;
		} else if (mode == "native-cached") {
			auto t0 = std::chrono::steady_clock::now();
			for (uint64_t c = 0; c < cycles; ++c) {
				g2->eval_comb(*ir, st);
				ir->step_clock_edge(st, true);
				++st.cycle;
			}
			g2->eval_comb(*ir, st);
			sim_ms = elapsed_ms_since(t0);
			cycles_run = cycles;
		} else if (bench_essent) {
			auto t0 = std::chrono::steady_clock::now();
			if (!st.group_dirty.empty()) std::fill(st.group_dirty.begin(), st.group_dirty.end(), 1ULL);
			for (uint64_t c = 0; c < cycles; ++c) {
				eval_comb_essent(*ir, st, essent_tr);
				ir->step_clock_edge(st, true);
				++st.cycle;
			}
			sim_ms = elapsed_ms_since(t0);
			cycles_run = cycles;
		} else if (mode == "scalar") {
			sim_ms = eval_reference_scalar_cycles(*ir, st, cycles, 0xA5A5A5A5ULL);
			cycles_run = cycles;
		} else {
			sim_ms = g1->run_cycles(*ir, st, cycles, 0xA5A5A5A5ULL);
			cycles_run = cycles;
		}

		if (checksum == 0) {
			uint64_t h = 14695981039346656037ULL;
			for (uint32_t po : ir->po_sigs) {
				h ^= st.val[po]; h *= 1099511628211ULL;
				h ^= st.xz[po];  h *= 1099511628211ULL;
			}
			checksum = h;
		}

		bool dpi_ok = true;
		int dpi_calls = 0;
		std::string dpi_err;
		if (!dpi_so.empty()) {
			dpi_ok = vcs_run_dpi_library(dpi_so, *ir, st, dpi_steps, dpi_err, &dpi_calls);
			if (!dpi_ok) log_error("phoenix_vcs_sim: DPI-C error: %s\n", dpi_err.c_str());
		}

		double ckpt_save_ms = 0.0;
		bool ckpt_save_ok = false;
		if (!ckpt_save.empty()) {
			ckpt_save_ok = vcs_save_checkpoint(ckpt_save, st, &ckpt_save_ms);
		}

		uint32_t cow_dirty = 0;
		for (const auto &m : st.mems) cow_dirty += m.count_dirty_pages();

		VcsFstStats fst_st;
		if (!fst_p.empty()) {
			std::string eff_pidx = pidx_p.empty() ? (fst_p + ".pidx") : pidx_p;
			fst_st = vcs_stream_fst_with_pidx(*ir, st, fst_p, eff_pidx, std::max<uint64_t>(cycles, 64));
		}

		if (stim_p.empty() && clocks_s.empty() && cycles >= 1 && cycles <= 100000) {
			VcsState ref_st;
			ref_st.init_from_ir(*ir, start_x);
			ref_scalar_ms = eval_reference_scalar_cycles(*ir, ref_st, cycles, 0xA5A5A5A5ULL);
		}
		double cps = (sim_ms > 1e-6) ? (static_cast<double>(cycles_run) / (sim_ms * 1e-3)) : 0.0;

		log("phoenix_vcs_sim [%s/%s]: cycles=%llu sim=%.3f ms (%.2e cyc/s) wx_jit=%d cow_dirty=%u checksum=0x%016llx\n",
		    top->name.str().c_str(), mode.c_str(), (unsigned long long)cycles_run, sim_ms, cps,
		    g1->using_wx_jit() ? 1 : 0, cow_dirty, (unsigned long long)checksum);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.vcs.sim_report.v1\",\n"
			    << "  \"top\": \"" << j_esc(top->name.str()) << "\",\n"
			    << "  \"mode\": \"" << j_esc(mode) << "\",\n"
			    << "  \"xprop\": \"" << xprop_name(ir->xprop_mode) << "\",\n"
			    << "  \"threads\": " << threads << ",\n"
			    << "  \"cycles_run\": " << cycles_run << ",\n"
			    << "  \"time_ps\": " << st.time_ps << ",\n"
			    << "  \"cow_dirty_pages\": " << cow_dirty << ",\n"
			    << "  \"compile_ms\": " << compile_ms << ",\n"
			    << "  \"sim_ms\": " << sim_ms << ",\n"
			    << "  \"ref_scalar_ms\": " << ref_scalar_ms << ",\n"
			    << "  \"cycles_per_sec\": " << cps << ",\n"
			    << "  \"wx_jit_active\": " << (g1->using_wx_jit() ? "true" : "false") << ",\n"
			    << "  \"wx4s_jit_active\": " << (g1->using_wx4s_jit() ? "true" : "false") << ",\n"
			    << "  \"reg_alloc_hits\": " << g1->reg_alloc_hits() << ",\n"
			    << "  \"jit_4state_ops\": " << g1->jit_4state_ops() << ",\n"
			    << "  \"essent_native_jumps\": " << g1->essent_native_jumps() << ",\n"
			    << "  \"mid_cycle_barriers\": " << mid_barriers << ",\n"
			    << "  \"replication_overhead_pct\": " << rep_overhead_pct << ",\n"
			    << "  \"essent_skip_rate\": " << essent_tr.skip_rate() << ",\n"
			    << "  \"output_checksum_hex\": \"" << std::hex << std::setfill('0') << std::setw(16) << checksum << std::dec << "\",\n"
			    << "  \"dpi_ok\": " << (dpi_ok ? "true" : "false") << ",\n"
			    << "  \"dpi_calls\": " << dpi_calls << ",\n"
			    << "  \"checkpoint_save_ok\": " << (ckpt_save_ok ? "true" : "false") << ",\n"
			    << "  \"checkpoint_save_ms\": " << ckpt_save_ms << ",\n"
			    << "  \"checkpoint_load_ok\": " << (ckpt_load_ok ? "true" : "false") << ",\n"
			    << "  \"checkpoint_load_ms\": " << ckpt_load_ms << ",\n"
			    << "  \"fst_ok\": " << (fst_st.ok ? "true" : "false") << ",\n"
			    << "  \"fst_events\": " << fst_st.events_emitted << ",\n"
			    << "  \"fst_bytes\": " << fst_st.bytes_fst << ",\n"
			    << "  \"pidx_bytes\": " << fst_st.bytes_pidx << ",\n"
			    << "  \"fst_zstd_used\": " << (fst_st.zstd_used ? "true" : "false") << ",\n"
			    << "  \"fst_dump_ms\": " << fst_st.dump_ms << ",\n"
			    << "  \"pidx_query_ms\": " << fst_st.pidx_query_ms << ",\n"
			    << "  \"pidx_hits\": " << fst_st.pidx_hits << ",\n"
			    << "  \"outputs\": {\n";
			for (size_t i = 0; i < ir->po_sigs.size(); ++i) {
				uint32_t po = ir->po_sigs[i];
				const auto &sg = ir->sigs[po];
				std::string nm = (!sg.name.empty() && sg.name[0] == '\\') ? sg.name.substr(1) : sg.name;
				ofs << "    \"" << j_esc(nm) << "\": \""
				    << VcsSimIR::format_4state_wide(*ir, st, po) << "\""
				    << (i + 1 < ir->po_sigs.size() ? "," : "") << "\n";
			}
			ofs << "  }\n}\n";
		}
	}
} PhoenixVcsSimPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
