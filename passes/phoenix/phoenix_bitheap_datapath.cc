/*
 *  yosys-dev -- Phoenix SOTA v4 Wave Y18 (M26 / BHP-01..06, PFX-01..06)
 *
 *  Pass: phoenix_bitheap_datapath [-liberty <lib>] [-use_cmpr42]
 *                                 [-slack_prefix] [-flag_cmp]
 *                                 [-report_json <out.json>]
 *
 *  Cross-operator fused bit-heap datapath & slack-adaptive prefix synthesizer:
 *    1. Hoists $mux over shared addends: sel ? (m + b) : (m + c) -> m + (sel ? b : c)
 *    2. Collects maximal trees of unsigned $add/$sub/$mul (const + var) and $shl-const
 *       into ONE unified arrival-weighted bit-heap cols[0..W-1] (ZERO intermediate CPAs!)
 *    3. Compresses columns with truth-table-verified Liberty CMPR42 (4:2), ADDF (3:2),
 *       and ADDH (2:2) cells (or RTLIL $fa/$ha), scheduled in ascending arrival order
 *    4. Lowers the final 2-row bit-heap sum & standalone $adds to Han-Carlson
 *       (or alternating-polarity slack-adaptive mixed) parallel-prefix adders
 *    5. Lowers unsigned >=8b $lt/$ge/$gt/$le directly via borrow/carry-only flag trees.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"
#include "passes/phoenix/phoenix_supergate_lib.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

struct BitHeapCellLib {
	bool loaded = false;
	std::string fa_name, fa_a, fa_b, fa_ci, fa_s, fa_co;
	std::string ha_name, ha_a, ha_b, ha_s, ha_co;
	std::string c42_name, c42_a, c42_b, c42_c, c42_d, c42_ici, c42_sum, c42_co, c42_ico;
	std::string aoi21_name, aoi21_a0, aoi21_a1, aoi21_b0, aoi21_y;
	std::string oai21_name, oai21_a0, oai21_a1, oai21_b0, oai21_y;
	std::string nand2_name, nand2_a, nand2_b, nand2_y;
	std::string nor2_name, nor2_a, nor2_b, nor2_y;
	std::string xor2_name, xor2_a, xor2_b, xor2_y;
	std::string xnor2_name, xnor2_a, xnor2_b, xnor2_y;
	std::string inv_name, inv_a, inv_y;
	std::string mx2_name, mx2_a, mx2_b, mx2_s, mx2_y;
	bool has_fa = false, has_ha = false, has_c42 = false;
	bool has_aoi21 = false, has_oai21 = false, has_nand2 = false, has_nor2 = false;
	bool has_xor2 = false, has_xnor2 = false, has_inv = false, has_mx2 = false;
	bool has_alt_prefix() const {
		return has_aoi21 && has_oai21 && has_nand2 && has_nor2 && has_xor2 && has_xnor2 && has_inv;
	}

	static bool is_special_cell(const std::string &name) {
		static const char *const kPfx[] = {
			"ANTENNA", "TIE", "FILL", "TAP", "DECAP", "ENDCAP",
			"DEL", "BHD", "AOBUF", "AOINV", "CLK", "CKGT",
			"ISOHI", "ISOLO", "ISOLAT", "LVL", "ELVL", "HEADERSW", "TBUF",
			"GAND", "GAOI", "GBUF", "GINV", "GMX", "GNAND", "GNOR", "GOAI", "GOR", "GXOR", "GXNOR"
		};
		for (const char *p : kPfx)
			if (name.rfind(p, 0) == 0) return true;
		return false;
	}

	void load(const std::string &lib_path) {
		if (lib_path.empty()) return;
		const SgLibrary &sg = SharedSupergateRegistry::instance().get_or_build(lib_path, 6, 1, "", AccelTier::Scalar);
		if (sg.cells.empty()) return;
		loaded = true;

		auto score_cell = [](const SgCell &sc) {
			double d = 0.0;
			for (const auto &ip : sc.inputs) d = std::max(d, ip.d0_ps + ip.r_drive_ps_per_ff * 3.0 + 2.5 * ip.cap_ff);
			return d;
		};

		double best_fa_sc = 1e18, best_ha_sc = 1e18, best_c42_sc = 1e18;
		for (uint32_t idx : sg.fa_cells) {
			const SgCell &sc = sg.cells[idx];
			if (sc.inputs.size() != 3 || sc.outputs.size() != 2 || sc.functions.size() < 2) continue;
			std::vector<std::string> ins = {sc.inputs[0].name, sc.inputs[1].name, sc.inputs[2].name};
			TruthTable512 t0, t1;
			if (!eval_liberty_func_tt512(sc.functions[0], ins, t0)) continue;
			if (!eval_liberty_func_tt512(sc.functions[1], ins, t1)) continue;
			uint8_t m0 = static_cast<uint8_t>(t0.w[0] & 0xFFu);
			uint8_t m1 = static_cast<uint8_t>(t1.w[0] & 0xFFu);
			if ((m0 == 0x96u && m1 == 0xE8u) || (m1 == 0x96u && m0 == 0xE8u)) {
				double s = score_cell(sc);
				if (s < best_fa_sc) {
					best_fa_sc = s;
					has_fa = true;
					fa_name = sc.name;
					fa_a = ins[0]; fa_b = ins[1]; fa_ci = ins[2];
					fa_s = (m0 == 0x96u) ? sc.outputs[0] : sc.outputs[1];
					fa_co = (m0 == 0x96u) ? sc.outputs[1] : sc.outputs[0];
				}
			}
		}
		for (uint32_t idx : sg.ha_cells) {
			const SgCell &sc = sg.cells[idx];
			if (sc.inputs.size() != 2 || sc.outputs.size() != 2 || sc.functions.size() < 2) continue;
			std::vector<std::string> ins = {sc.inputs[0].name, sc.inputs[1].name};
			TruthTable512 t0, t1;
			if (!eval_liberty_func_tt512(sc.functions[0], ins, t0)) continue;
			if (!eval_liberty_func_tt512(sc.functions[1], ins, t1)) continue;
			uint8_t m0 = static_cast<uint8_t>(t0.w[0] & 0xFu);
			uint8_t m1 = static_cast<uint8_t>(t1.w[0] & 0xFu);
			if ((m0 == 0x6u && m1 == 0x8u) || (m1 == 0x6u && m0 == 0x8u)) {
				double s = score_cell(sc);
				if (s < best_ha_sc) {
					best_ha_sc = s;
					has_ha = true;
					ha_name = sc.name;
					ha_a = ins[0]; ha_b = ins[1];
					ha_s = (m0 == 0x6u) ? sc.outputs[0] : sc.outputs[1];
					ha_co = (m0 == 0x6u) ? sc.outputs[1] : sc.outputs[0];
				}
			}
		}
		// Verify CMPR42 (5 inputs A,B,C,D,ICI -> ICO=maj3(A,B,C), SUM=xor5, CO=maj3(A^B^C,D,ICI))
		for (uint32_t idx : sg.cmpr42_cells) {
			const SgCell &sc = sg.cells[idx];
			if (sc.inputs.size() != 5 || sc.outputs.size() != 3 || sc.functions.size() < 3) continue;
			std::vector<std::string> ins;
			for (const auto &ip : sc.inputs) ins.push_back(ip.name);
			int ico_p = -1, sum_p = -1, co_p = -1;
			std::unordered_map<std::string, int> pmap;
			for (int i = 0; i < 5; ++i) pmap[ins[i]] = i;
			if (!pmap.count("A") || !pmap.count("B") || !pmap.count("C") || !pmap.count("D") || !pmap.count("ICI"))
				continue;
			int ia = pmap["A"], ib = pmap["B"], ic = pmap["C"], id = pmap["D"], iici = pmap["ICI"];
			std::vector<std::string> canon = {ins[ia], ins[ib], ins[ic], ins[id], ins[iici]};
			for (int oi = 0; oi < 3; ++oi) {
				TruthTable512 tt;
				if (!eval_liberty_func_tt512(sc.functions[oi], canon, tt)) continue;
				uint32_t m = static_cast<uint32_t>(tt.w[0] & 0xFFFFFFFFu);
				uint32_t exp_ico = 0, exp_sum = 0, exp_co = 0;
				for (int x = 0; x < 32; ++x) {
					int a = (x >> 0) & 1, b = (x >> 1) & 1, c = (x >> 2) & 1, d = (x >> 3) & 1, ici = (x >> 4) & 1;
					int s3 = a ^ b ^ c;
					if (a + b + c >= 2) exp_ico |= (1u << x);
					if ((a + b + c + d + ici) & 1) exp_sum |= (1u << x);
					if (s3 + d + ici >= 2) exp_co |= (1u << x);
				}
				if (m == exp_ico) ico_p = oi;
				else if (m == exp_sum) sum_p = oi;
				else if (m == exp_co) co_p = oi;
			}
			if (ico_p >= 0 && sum_p >= 0 && co_p >= 0) {
				double s = score_cell(sc);
				if (s < best_c42_sc) {
					best_c42_sc = s;
					has_c42 = true;
					c42_name = sc.name;
					c42_a = "A"; c42_b = "B"; c42_c = "C"; c42_d = "D"; c42_ici = "ICI";
					c42_ico = sc.outputs[ico_p];
					c42_sum = sc.outputs[sum_p];
					c42_co = sc.outputs[co_p];
				}
			}
		}

		// Verify single-output alternating-polarity CMOS prefix cells (PFX-02)
		double b_aoi21 = 1e18, b_oai21 = 1e18, b_nand2 = 1e18, b_nor2 = 1e18;
		double b_xor2 = 1e18, b_xnor2 = 1e18, b_inv = 1e18, b_mx2 = 1e18;
		for (const auto &sc : sg.cells) {
			if (!sc.is_comb || sc.is_dual_output || sc.outputs.size() != 1 || sc.functions.empty() || sc.tt6.empty())
				continue;
			if (is_special_cell(sc.name)) continue;
			double s = score_cell(sc);
			if (sc.num_inputs == 1 && (sc.tt6[0] & 0x3ULL) == 0x1ULL) {
				if (s < b_inv) {
					b_inv = s; has_inv = true;
					inv_name = sc.name; inv_a = sc.inputs[0].name; inv_y = sc.outputs[0];
				}
			} else if (sc.num_inputs == 2) {
				uint64_t m2 = sc.tt6[0] & 0xFULL;
				if (m2 == 0x7ULL && s < b_nand2) {
					b_nand2 = s; has_nand2 = true;
					nand2_name = sc.name; nand2_a = sc.inputs[0].name; nand2_b = sc.inputs[1].name; nand2_y = sc.outputs[0];
				} else if (m2 == 0x1ULL && s < b_nor2) {
					b_nor2 = s; has_nor2 = true;
					nor2_name = sc.name; nor2_a = sc.inputs[0].name; nor2_b = sc.inputs[1].name; nor2_y = sc.outputs[0];
				} else if (m2 == 0x6ULL && s < b_xor2) {
					b_xor2 = s; has_xor2 = true;
					xor2_name = sc.name; xor2_a = sc.inputs[0].name; xor2_b = sc.inputs[1].name; xor2_y = sc.outputs[0];
				} else if (m2 == 0x9ULL && s < b_xnor2) {
					b_xnor2 = s; has_xnor2 = true;
					xnor2_name = sc.name; xnor2_a = sc.inputs[0].name; xnor2_b = sc.inputs[1].name; xnor2_y = sc.outputs[0];
				}
			} else if (sc.num_inputs == 3) {
				int perm[3] = {0, 1, 2};
				do {
					std::vector<std::string> ord = {sc.inputs[perm[0]].name, sc.inputs[perm[1]].name, sc.inputs[perm[2]].name};
					TruthTable512 tt;
					if (!eval_liberty_func_tt512(sc.functions[0], ord, tt)) break;
					uint8_t m3 = static_cast<uint8_t>(tt.w[0] & 0xFFu);
					if (m3 == 0x07u && s < b_aoi21) {
						b_aoi21 = s; has_aoi21 = true;
						aoi21_name = sc.name; aoi21_a0 = ord[0]; aoi21_a1 = ord[1]; aoi21_b0 = ord[2]; aoi21_y = sc.outputs[0];
						break;
					} else if (m3 == 0x1Fu && s < b_oai21) {
						b_oai21 = s; has_oai21 = true;
						oai21_name = sc.name; oai21_a0 = ord[0]; oai21_a1 = ord[1]; oai21_b0 = ord[2]; oai21_y = sc.outputs[0];
						break;
					} else if (m3 == 0xCAu && s < b_mx2) {
						b_mx2 = s; has_mx2 = true;
						mx2_name = sc.name; mx2_a = ord[0]; mx2_b = ord[1]; mx2_s = ord[2]; mx2_y = sc.outputs[0];
						break;
					}
				} while (std::next_permutation(perm, perm + 3));
			}
		}
	}
};

struct HeapBit {
	RTLIL::SigBit bit;
	int arr = 0;
};

struct BitHeapStats {
	size_t mux_hoists = 0;
	size_t trees_fused = 0;
	size_t const_muls_expanded = 0;
	size_t var_muls_expanded = 0;
	size_t cmpr42_used = 0;
	size_t fa_used = 0;
	size_t ha_used = 0;
	size_t prefix_adders = 0;
	size_t prefix_black_cells = 0;
	size_t flag_cmps = 0;
};

static bool is_unsigned_arith(RTLIL::Cell *c) {
	if (c->get_bool_attribute(ID::keep)) return false;
	if (!c->hasPort(ID::A) || !c->hasPort(ID::B) || !c->hasPort(ID::Y)) return false;
	if ((c->hasParam(ID::A_SIGNED) && c->getParam(ID::A_SIGNED).as_bool()) ||
	    (c->hasParam(ID::B_SIGNED) && c->getParam(ID::B_SIGNED).as_bool())) return false;
	return c->type.in(ID($add), ID($sub), ID($mul));
}

static void emit_ha(RTLIL::Module *mod, const BitHeapCellLib &lib,
                    RTLIL::SigBit a, RTLIL::SigBit b,
                    RTLIL::SigBit sum, RTLIL::SigBit co, BitHeapStats &stats);

// Emit alternating-polarity / Han-Carlson parallel-prefix adder (PFX-01..03)
static void emit_prefix_adder(RTLIL::Module *mod, const BitHeapCellLib &lib,
                              const std::vector<RTLIL::SigBit> &A,
                              const std::vector<RTLIL::SigBit> &B, const RTLIL::SigSpec &Y,
                              bool slack_adaptive, BitHeapStats &stats) {
	int W = static_cast<int>(Y.size());
	if (W <= 0) return;
	if (W == 1) {
		mod->addXorGate(NEW_ID, A[0], B[0], Y[0]);
		return;
	}
	++stats.prefix_adders;
	std::vector<RTLIL::SigBit> p0(W), g0(W);
	for (int i = 0; i < W; ++i) {
		if (A[i] == RTLIL::S0 && B[i] == RTLIL::S0) {
			p0[i] = RTLIL::S0; g0[i] = RTLIL::S0;
		} else if (A[i] == RTLIL::S0) {
			p0[i] = B[i]; g0[i] = RTLIL::S0;
		} else if (B[i] == RTLIL::S0) {
			p0[i] = A[i]; g0[i] = RTLIL::S0;
		} else if (A[i] == RTLIL::S1 && B[i] == RTLIL::S1) {
			p0[i] = RTLIL::S0; g0[i] = RTLIL::S1;
		} else if (A[i] == RTLIL::S1) {
			RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
			mod->addNotGate(NEW_ID, B[i], pw);
			p0[i] = pw; g0[i] = B[i];
		} else if (B[i] == RTLIL::S1) {
			RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
			mod->addNotGate(NEW_ID, A[i], pw);
			p0[i] = pw; g0[i] = A[i];
		} else if (lib.has_ha) {
			RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
			RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
			emit_ha(mod, lib, A[i], B[i], pw, gw, stats);
			p0[i] = pw; g0[i] = gw;
		} else {
			RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
			RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
			mod->addXorGate(NEW_ID, A[i], B[i], pw);
			mod->addAndGate(NEW_ID, A[i], B[i], gw);
			p0[i] = pw; g0[i] = gw;
		}
	}

	if (lib.has_alt_prefix()) {
		dict<RTLIL::SigBit, RTLIL::SigBit> inv_cache;
		auto emit_lib_inv = [&](RTLIL::SigBit x) -> RTLIL::SigBit {
			if (x == RTLIL::S0) return RTLIL::S1;
			if (x == RTLIL::S1) return RTLIL::S0;
			auto it = inv_cache.find(x);
			if (it != inv_cache.end()) return it->second;
			RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *ic = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.inv_name)));
			ic->setPort(mod->twines().add(RTLIL::escape_id(lib.inv_a)), x);
			ic->setPort(mod->twines().add(RTLIL::escape_id(lib.inv_y)), nw);
			inv_cache[x] = nw;
			return nw;
		};
		auto get_pol = [&](RTLIL::SigBit b, uint8_t cur_neg, uint8_t want_neg) -> RTLIL::SigBit {
			return (cur_neg == want_neg) ? b : emit_lib_inv(b);
		};
		auto is_log0 = [](RTLIL::SigBit b, uint8_t neg) -> bool {
			return (!neg && b == RTLIL::S0) || (neg && b == RTLIL::S1);
		};
		auto is_log1 = [](RTLIL::SigBit b, uint8_t neg) -> bool {
			return (!neg && b == RTLIL::S1) || (neg && b == RTLIL::S0);
		};
		auto emit_2 = [&](const std::string &cn, const std::string &pa, const std::string &pb,
		                  const std::string &py, RTLIL::SigBit a, RTLIL::SigBit b) -> RTLIL::SigBit {
			RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(cn)));
			nc->setPort(mod->twines().add(RTLIL::escape_id(pa)), a);
			nc->setPort(mod->twines().add(RTLIL::escape_id(pb)), b);
			nc->setPort(mod->twines().add(RTLIL::escape_id(py)), nw);
			return nw;
		};
		auto emit_3 = [&](const std::string &cn, const std::string &pa0, const std::string &pa1,
		                  const std::string &pb0, const std::string &py,
		                  RTLIL::SigBit a0, RTLIL::SigBit a1, RTLIL::SigBit b0) -> RTLIL::SigBit {
			RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
			RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(cn)));
			nc->setPort(mod->twines().add(RTLIL::escape_id(pa0)), a0);
			nc->setPort(mod->twines().add(RTLIL::escape_id(pa1)), a1);
			nc->setPort(mod->twines().add(RTLIL::escape_id(pb0)), b0);
			nc->setPort(mod->twines().add(RTLIL::escape_id(py)), nw);
			return nw;
		};
		auto alt_black_cell = [&](RTLIL::SigBit gi, uint8_t gi_neg, RTLIL::SigBit pi, uint8_t pi_neg,
		                          RTLIL::SigBit gj, uint8_t gj_neg, RTLIL::SigBit pj, uint8_t pj_neg,
		                          bool need_p, uint8_t out_neg,
		                          RTLIL::SigBit &go, uint8_t &go_neg,
		                          RTLIL::SigBit &po, uint8_t &po_neg) {
			++stats.prefix_black_cells;
			if (is_log0(gj, gj_neg) || is_log0(pi, pi_neg)) {
				go = gi; go_neg = gi_neg;
			} else if (is_log1(gi, gi_neg)) {
				go = RTLIL::S1; go_neg = 0;
			} else if (is_log0(gi, gi_neg)) {
				if (out_neg) {
					go = emit_2(lib.nand2_name, lib.nand2_a, lib.nand2_b, lib.nand2_y,
					            get_pol(pi, pi_neg, 0), get_pol(gj, gj_neg, 0));
					go_neg = 1;
				} else {
					go = emit_2(lib.nor2_name, lib.nor2_a, lib.nor2_b, lib.nor2_y,
					            get_pol(pi, pi_neg, 1), get_pol(gj, gj_neg, 1));
					go_neg = 0;
				}
			} else if (is_log1(gj, gj_neg) && is_log1(pi, pi_neg)) {
				go = RTLIL::S1; go_neg = 0;
			} else if (out_neg) {
				go = emit_3(lib.aoi21_name, lib.aoi21_a0, lib.aoi21_a1, lib.aoi21_b0, lib.aoi21_y,
				            get_pol(pi, pi_neg, 0), get_pol(gj, gj_neg, 0), get_pol(gi, gi_neg, 0));
				go_neg = 1;
			} else {
				go = emit_3(lib.oai21_name, lib.oai21_a0, lib.oai21_a1, lib.oai21_b0, lib.oai21_y,
				            get_pol(pi, pi_neg, 1), get_pol(gj, gj_neg, 1), get_pol(gi, gi_neg, 1));
				go_neg = 0;
			}
			if (need_p) {
				if (is_log0(pi, pi_neg) || is_log0(pj, pj_neg)) {
					po = RTLIL::S0; po_neg = 0;
				} else if (is_log1(pi, pi_neg)) {
					po = pj; po_neg = pj_neg;
				} else if (is_log1(pj, pj_neg)) {
					po = pi; po_neg = pi_neg;
				} else if (out_neg) {
					po = emit_2(lib.nand2_name, lib.nand2_a, lib.nand2_b, lib.nand2_y,
					            get_pol(pi, pi_neg, 0), get_pol(pj, pj_neg, 0));
					po_neg = 1;
				} else {
					po = emit_2(lib.nor2_name, lib.nor2_a, lib.nor2_b, lib.nor2_y,
					            get_pol(pi, pi_neg, 1), get_pol(pj, pj_neg, 1));
					po_neg = 0;
				}
			} else {
				po = pi; po_neg = pi_neg;
			}
		};

		std::vector<RTLIL::SigBit> g = g0, p = p0;
		std::vector<uint8_t> g_neg(W, 0), p_neg(W, 0);
		if (slack_adaptive && W >= 4) {
			// Han-Carlson alternating-polarity prefix: pre(neg=1), KS odd(0,1,0,...), post even(neg=1)
			std::vector<RTLIL::SigBit> g1 = g, p1 = p;
			std::vector<uint8_t> g1_neg = g_neg, p1_neg = p_neg;
			for (int i = 1; i < W; i += 2) {
				bool need_p = (W > 2);
				alt_black_cell(g[i], g_neg[i], p[i], p_neg[i], g[i - 1], g_neg[i - 1], p[i - 1], p_neg[i - 1],
				               need_p, 1, g1[i], g1_neg[i], p1[i], p1_neg[i]);
			}
			g = std::move(g1); p = std::move(p1);
			g_neg = std::move(g1_neg); p_neg = std::move(p1_neg);
			uint8_t st_neg = 0;
			for (int step = 2; step < W; step <<= 1) {
				std::vector<RTLIL::SigBit> ng = g, np = p;
				std::vector<uint8_t> ng_neg = g_neg, np_neg = p_neg;
				for (int i = 1 + step; i < W; i += 2) {
					bool need_p = (step * 2 < W);
					alt_black_cell(g[i], g_neg[i], p[i], p_neg[i], g[i - step], g_neg[i - step], p[i - step], p_neg[i - step],
					               need_p, st_neg, ng[i], ng_neg[i], np[i], np_neg[i]);
				}
				g = std::move(ng); p = std::move(np);
				g_neg = std::move(ng_neg); p_neg = std::move(np_neg);
				st_neg ^= 1;
			}
			std::vector<RTLIL::SigBit> gf = g;
			std::vector<uint8_t> gf_neg = g_neg;
			for (int i = 2; i < W; i += 2) {
				RTLIL::SigBit dummy_p; uint8_t dummy_pneg = 0;
				alt_black_cell(g0[i], 0, p0[i], 0, g[i - 1], g_neg[i - 1], p0[i - 1], 0,
				               false, 1, gf[i], gf_neg[i], dummy_p, dummy_pneg);
			}
			g = std::move(gf); g_neg = std::move(gf_neg);
		} else {
			uint8_t st_neg = 1;
			for (int step = 1; step < W; step <<= 1) {
				std::vector<RTLIL::SigBit> ng = g, np = p;
				std::vector<uint8_t> ng_neg = g_neg, np_neg = p_neg;
				for (int i = step; i < W; ++i) {
					bool need_p = (step * 2 < W);
					alt_black_cell(g[i], g_neg[i], p[i], p_neg[i], g[i - step], g_neg[i - step], p[i - step], p_neg[i - step],
					               need_p, st_neg, ng[i], ng_neg[i], np[i], np_neg[i]);
				}
				g = std::move(ng); p = std::move(np);
				g_neg = std::move(ng_neg); p_neg = std::move(np_neg);
				st_neg ^= 1;
			}
		}

		mod->connect(Y[0], p0[0]);
		for (int i = 1; i < W; ++i) {
			if (is_log0(g[i - 1], g_neg[i - 1])) mod->connect(Y[i], p0[i]);
			else if (is_log1(g[i - 1], g_neg[i - 1])) mod->connect(Y[i], emit_lib_inv(p0[i]));
			else if (g_neg[i - 1] == 0) {
				RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.xor2_name)));
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xor2_a)), p0[i]);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xor2_b)), g[i - 1]);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xor2_y)), Y[i]);
			} else {
				RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.xnor2_name)));
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xnor2_a)), p0[i]);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xnor2_b)), g[i - 1]);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.xnor2_y)), Y[i]);
			}
		}
		return;
	}

	auto black_cell = [&](RTLIL::SigBit gi, RTLIL::SigBit pi, RTLIL::SigBit gj, RTLIL::SigBit pj,
	                      bool need_p, RTLIL::SigBit &go, RTLIL::SigBit &po) {
		++stats.prefix_black_cells;
		if (gj == RTLIL::S0 || pi == RTLIL::S0) {
			go = gi;
		} else {
			RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
			mod->addAndGate(NEW_ID, pi, gj, t);
			if (gi == RTLIL::S0) {
				go = t;
			} else {
				RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
				mod->addOrGate(NEW_ID, gi, t, gw);
				go = gw;
			}
		}
		if (need_p) {
			if (pi == RTLIL::S0 || pj == RTLIL::S0) po = RTLIL::S0;
			else {
				RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
				mod->addAndGate(NEW_ID, pi, pj, pw);
				po = pw;
			}
		} else {
			po = pi;
		}
	};

	std::vector<RTLIL::SigBit> g = g0, p = p0;
	if (slack_adaptive && W >= 4) {
		// Han-Carlson prefix: pre-stage combines odd i with i-1; KS runs on odd indices ONLY; post-stage fills even i!
		std::vector<RTLIL::SigBit> g1 = g, p1 = p;
		for (int i = 1; i < W; i += 2) {
			bool need_p = (W > 2);
			black_cell(g[i], p[i], g[i - 1], p[i - 1], need_p, g1[i], p1[i]);
		}
		g = std::move(g1);
		p = std::move(p1);
		for (int step = 2; step < W; step <<= 1) {
			std::vector<RTLIL::SigBit> ng = g, np = p;
			for (int i = 1 + step; i < W; i += 2) {
				bool need_p = (step * 2 < W);
				black_cell(g[i], p[i], g[i - step], p[i - step], need_p, ng[i], np[i]);
			}
			g = std::move(ng);
			p = std::move(np);
		}
		std::vector<RTLIL::SigBit> gf = g;
		for (int i = 2; i < W; i += 2) {
			RTLIL::SigBit dummy_p;
			black_cell(g0[i], p0[i], g[i - 1], p0[i - 1], false, gf[i], dummy_p);
		}
		g = std::move(gf);
	} else {
		// Exact Kogge-Stone (step * 2 < W group-propagate guard!)
		for (int step = 1; step < W; step <<= 1) {
			std::vector<RTLIL::SigBit> ng = g, np = p;
			for (int i = step; i < W; ++i) {
				bool need_p = (step * 2 < W);
				black_cell(g[i], p[i], g[i - step], p[i - step], need_p, ng[i], np[i]);
			}
			g = std::move(ng);
			p = std::move(np);
		}
	}

	mod->connect(Y[0], p0[0]);
	for (int i = 1; i < W; ++i) {
		if (g[i - 1] == RTLIL::S0) mod->connect(Y[i], p0[i]);
		else mod->addXorGate(NEW_ID, p0[i], g[i - 1], Y[i]);
	}
}

// Emit 1-bit FA / HA / CMPR42 cells (Liberty or RTLIL)
static void emit_fa(RTLIL::Module *mod, const BitHeapCellLib &lib,
                    RTLIL::SigBit a, RTLIL::SigBit b, RTLIL::SigBit c,
                    RTLIL::SigBit sum, RTLIL::SigBit co, BitHeapStats &stats) {
	++stats.fa_used;
	if (lib.has_fa) {
		RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.fa_name)));
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.fa_a)), a);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.fa_b)), b);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.fa_ci)), c);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.fa_s)), sum);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.fa_co)), co);
	} else {
		RTLIL::Cell *nc = mod->addCell(NEW_ID, ID($fa));
		nc->setParam(ID::WIDTH, 1);
		nc->setPort(ID::A, a);
		nc->setPort(ID::B, b);
		nc->setPort(ID::C, c);
		nc->setPort(ID::X, co);
		nc->setPort(ID::Y, sum);
	}
}

static void emit_ha(RTLIL::Module *mod, const BitHeapCellLib &lib,
                    RTLIL::SigBit a, RTLIL::SigBit b,
                    RTLIL::SigBit sum, RTLIL::SigBit co, BitHeapStats &stats) {
	++stats.ha_used;
	if (lib.has_ha) {
		RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.ha_name)));
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.ha_a)), a);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.ha_b)), b);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.ha_s)), sum);
		nc->setPort(mod->twines().add(RTLIL::escape_id(lib.ha_co)), co);
	} else {
		RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add("$ha"));
		nc->setParam(ID::WIDTH, 1);
		nc->setPort(ID::A, a);
		nc->setPort(ID::B, b);
		nc->setPort(ID::X, co);
		nc->setPort(ID::Y, sum);
	}
}

// Compress a unified bit-heap cols[0..W-1] down to 2 rows and emit prefix CPA
static void compress_and_emit_bitheap(RTLIL::Module *mod, const BitHeapCellLib &lib,
                                    std::vector<std::vector<HeapBit>> &cols,
                                    const RTLIL::SigSpec &Y, bool use_cmpr42,
                                    bool slack_prefix, BitHeapStats &stats) {
	int W = static_cast<int>(cols.size());
	// Fold constant 0s out and pair constant 1s
	for (int c = 0; c < W; ++c) {
		std::vector<HeapBit> keep;
		int ones = 0;
		for (auto &hb : cols[c]) {
			if (hb.bit == RTLIL::S0) continue;
			if (hb.bit == RTLIL::S1) { ++ones; continue; }
			keep.push_back(hb);
		}
		if (ones & 1) keep.push_back({RTLIL::S1, 0});
		if (c + 1 < W) {
			for (int k = 0; k < (ones >> 1); ++k) cols[c + 1].push_back({RTLIL::S1, 0});
		}
		cols[c] = std::move(keep);
	}

	auto max_height = [&]() {
		size_t mh = 0;
		for (int c = 0; c < W; ++c) mh = std::max(mh, cols[c].size());
		return mh;
	};

	int guard = 0;
	int stage = 0;
	while (max_height() > 2 && guard++ < 64) {
		std::vector<std::vector<HeapBit>> next_cols(W);
		std::vector<HeapBit> col_ici;
		for (int c = 0; c < W; ++c) {
			std::sort(cols[c].begin(), cols[c].end(), [](const HeapBit &a, const HeapBit &b) {
				return a.arr < b.arr;
			});
			std::vector<HeapBit> next_col_ici;
			size_t idx = 0;
			size_t ici_idx = 0;
			// True horizontally chained CMPR42 (4:2) on stage 0 or tall columns (>=6 bits);
			// shorter later stages use faster ADDF (3:2) to avoid CMPR42->CMPR42 cascade delay!
			bool allow_c42_col = (stage == 0) || ((cols[c].size() - idx) >= 6);
			while (use_cmpr42 && lib.has_c42 && allow_c42_col && (cols[c].size() - idx) >= 4) {
				HeapBit b0 = cols[c][idx++], b1 = cols[c][idx++], b2 = cols[c][idx++], b3 = cols[c][idx++];
				HeapBit ici_hb{RTLIL::S0, 0};
				if (ici_idx < col_ici.size()) ici_hb = col_ici[ici_idx++];
				int ma = std::max({b0.arr, b1.arr, b2.arr, b3.arr, ici_hb.arr}) + 1;
				RTLIL::Wire *sw = mod->addWire(NEW_ID, 1);
				RTLIL::Wire *cw = mod->addWire(NEW_ID, 1);
				RTLIL::Wire *icow = mod->addWire(NEW_ID, 1);
				RTLIL::Cell *nc = mod->addCell(NEW_ID, mod->twines().add(RTLIL::escape_id(lib.c42_name)));
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_a)), b0.bit);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_b)), b1.bit);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_c)), b2.bit);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_d)), b3.bit);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_ici)), ici_hb.bit);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_sum)), sw);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_co)), cw);
				nc->setPort(mod->twines().add(RTLIL::escape_id(lib.c42_ico)), icow);
				++stats.cmpr42_used;
				next_cols[c].push_back({sw, ma});
				if (c + 1 < W) {
					next_cols[c + 1].push_back({cw, ma});
					next_col_ici.push_back({icow, std::max({b0.arr, b1.arr, b2.arr}) + 1});
				}
			}
			// Append any unconsumed horizontal ICI carries back into next_cols[c] so zero bits are lost
			while (ici_idx < col_ici.size()) {
				next_cols[c].push_back(col_ici[ici_idx++]);
			}
			col_ici = std::move(next_col_ici);
			// Compress triples via 3:2 FA (arrival-ordered)
			while ((cols[c].size() - idx) >= 3) {
				HeapBit b0 = cols[c][idx++], b1 = cols[c][idx++], b2 = cols[c][idx++];
				int ma = std::max({b0.arr, b1.arr, b2.arr}) + 1;
				RTLIL::Wire *sw = mod->addWire(NEW_ID, 1);
				RTLIL::Wire *cw = mod->addWire(NEW_ID, 1);
				emit_fa(mod, lib, b0.bit, b1.bit, b2.bit, sw, cw, stats);
				next_cols[c].push_back({sw, ma});
				if (c + 1 < W) next_cols[c + 1].push_back({cw, ma});
			}
			// If 2 bits remain and carries already arrived in next_cols[c], reduce via HA to avoid stall
			if ((cols[c].size() - idx) == 2 && !next_cols[c].empty()) {
				HeapBit b0 = cols[c][idx++], b1 = cols[c][idx++];
				int ma = std::max(b0.arr, b1.arr) + 1;
				RTLIL::Wire *sw = mod->addWire(NEW_ID, 1);
				RTLIL::Wire *cw = mod->addWire(NEW_ID, 1);
				emit_ha(mod, lib, b0.bit, b1.bit, sw, cw, stats);
				next_cols[c].push_back({sw, ma});
				if (c + 1 < W) next_cols[c + 1].push_back({cw, ma});
			}
			while (idx < cols[c].size()) {
				next_cols[c].push_back(cols[c][idx++]);
			}
		}
		cols = std::move(next_cols);
		++stage;
	}

	// Final 2-row prefix addition (note: fold any remaining constant 1 cleanly)
	std::vector<RTLIL::SigBit> A(W, RTLIL::S0), B(W, RTLIL::S0);
	for (int c = 0; c < W; ++c) {
		if (cols[c].size() >= 1) A[c] = cols[c][0].bit;
		if (cols[c].size() >= 2) B[c] = cols[c][1].bit;
		// Safety fallback if guard exhausted (>2 bits): fold with HA chain into A[c], B[c]
		for (size_t k = 2; k < cols[c].size(); ++k) {
			RTLIL::Wire *sw = mod->addWire(NEW_ID, 1);
			RTLIL::Wire *cw = mod->addWire(NEW_ID, 1);
			emit_fa(mod, lib, A[c], B[c], cols[c][k].bit, sw, cw, stats);
			A[c] = sw;
			B[c] = RTLIL::S0;
			if (c + 1 < W) cols[c + 1].push_back({cw, 1});
		}
	}
	emit_prefix_adder(mod, lib, A, B, Y, slack_prefix, stats);
}

// Step 1: Hoist $mux over shared addend: sel ? (m + b) : (m + c) -> m + (sel ? b : c)
static size_t hoist_mux_over_add(RTLIL::Module *mod, const BitHeapCellLib &lib) {
	SigMap sigmap(mod);
	dict<RTLIL::SigSpec, RTLIL::Cell*> drv;
	dict<RTLIL::SigBit, int> use_cnt;
	for (auto *w : mod->wires())
		if (w->port_output)
			for (int i = 0; i < w->width; ++i) use_cnt[sigmap(RTLIL::SigBit(w, i))] += 1;
	for (auto *c : mod->cells()) {
		if (is_unsigned_arith(c) && c->type == ID($add))
			drv[sigmap(c->getPort(ID::Y))] = c;
		for (auto &conn : c->connections()) {
			if (!c->known() || c->input(conn.first))
				for (int i = 0; i < conn.second.size(); ++i) use_cnt[sigmap(conn.second[i])] += 1;
		}
	}

	size_t hoisted = 0;
	std::vector<RTLIL::Cell*> muxes;
	for (auto *c : mod->cells()) {
		if (c->type == ID($mux) && !c->get_bool_attribute(ID::keep) &&
		    c->hasPort(ID::A) && c->hasPort(ID::B) && c->hasPort(ID::S) && c->hasPort(ID::Y))
			muxes.push_back(c);
	}
	pool<RTLIL::Cell*> dead;
	for (auto *mx : muxes) {
		if (dead.count(mx)) continue;
		RTLIL::SigSpec SA = sigmap(mx->getPort(ID::A));
		RTLIL::SigSpec SB = sigmap(mx->getPort(ID::B));
		RTLIL::SigSpec SY = mx->getPort(ID::Y);
		int W = SY.size();
		if (W < 4 || SA.size() != W || SB.size() != W) continue;
		auto ita = drv.find(SA), itb = drv.find(SB);
		if (ita == drv.end() || itb == drv.end() || ita->second == itb->second) continue;
		RTLIL::Cell *ca = ita->second, *cb = itb->second;
		if (dead.count(ca) || dead.count(cb)) continue;
		if (ca->getPort(ID::A).size() != W || ca->getPort(ID::B).size() != W ||
		    cb->getPort(ID::A).size() != W || cb->getPort(ID::B).size() != W) continue;
		// Ensure single fanout on both inner adders (so hoisting strictly removes 1 adder!)
		bool ok_fo = true;
		for (int i = 0; i < W; ++i) {
			if (use_cnt[SA[i]] != 1 || use_cnt[SB[i]] != 1) { ok_fo = false; break; }
		}
		if (!ok_fo) continue;
		RTLIL::SigSpec aa = sigmap(ca->getPort(ID::A)), ab = sigmap(ca->getPort(ID::B));
		RTLIL::SigSpec ba = sigmap(cb->getPort(ID::A)), bb = sigmap(cb->getPort(ID::B));
		RTLIL::SigSpec shared, oa, ob;
		if (aa == ba)      { shared = aa; oa = ab; ob = bb; }
		else if (aa == bb) { shared = aa; oa = ab; ob = ba; }
		else if (ab == ba) { shared = ab; oa = aa; ob = bb; }
		else if (ab == bb) { shared = ab; oa = aa; ob = ba; }
		else continue;

		RTLIL::Wire *mw = mod->addWire(NEW_ID, W);
		RTLIL::SigSpec ms = mx->getPort(ID::S);
		if (lib.has_mx2 && ms.size() == 1) {
			RTLIL::IdString mtype = mod->twines().add(RTLIL::escape_id(lib.mx2_name));
			RTLIL::IdString pa = mod->twines().add(RTLIL::escape_id(lib.mx2_a));
			RTLIL::IdString pb = mod->twines().add(RTLIL::escape_id(lib.mx2_b));
			RTLIL::IdString ps = mod->twines().add(RTLIL::escape_id(lib.mx2_s));
			RTLIL::IdString py = mod->twines().add(RTLIL::escape_id(lib.mx2_y));
			for (int i = 0; i < W; ++i) {
				RTLIL::Cell *mc = mod->addCell(NEW_ID, mtype);
				mc->setPort(pa, oa[i]);
				mc->setPort(pb, ob[i]);
				mc->setPort(ps, ms[0]);
				mc->setPort(py, RTLIL::SigBit(mw, i));
			}
		} else {
			mod->addMux(NEW_ID, oa, ob, ms, mw);
		}
		mod->addAdd(NEW_ID, shared, mw, SY, false);
		dead.insert(mx); dead.insert(ca); dead.insert(cb);
		mod->remove(mx); mod->remove(ca); mod->remove(cb);
		++hoisted;
	}
	return hoisted;
}

// Lower unsigned >=8b $lt/$ge/$gt/$le via borrow/carry-only flag-direct prefix tree (PFX-04)
static size_t lower_flag_direct_cmps(RTLIL::Module *mod) {
	size_t lowered = 0;
	std::vector<RTLIL::Cell*> cmps;
	for (auto *c : mod->cells()) {
		if (c->type.in(ID($lt), ID($ge), ID($gt), ID($le)) && !c->get_bool_attribute(ID::keep) &&
		    !(c->hasParam(ID::A_SIGNED) && c->getParam(ID::A_SIGNED).as_bool()) &&
		    !(c->hasParam(ID::B_SIGNED) && c->getParam(ID::B_SIGNED).as_bool()) &&
		    c->hasPort(ID::A) && c->hasPort(ID::B) && c->hasPort(ID::Y)) {
			int w = std::max(c->getPort(ID::A).size(), c->getPort(ID::B).size());
			if (w >= 8 && w <= 64 && c->getPort(ID::Y).size() >= 1) cmps.push_back(c);
		}
	}
	for (auto *c : cmps) {
		RTLIL::SigSpec A = c->getPort(ID::A);
		RTLIL::SigSpec B = c->getPort(ID::B);
		RTLIL::SigSpec Y = c->getPort(ID::Y);
		int W = std::max(A.size(), B.size());
		A.extend_u0(W, false);
		B.extend_u0(W, false);
		bool invert = c->type.in(ID($lt), ID($gt));
		if (c->type.in(ID($gt), ID($le))) std::swap(A, B);

		// Compute carry-out of A + (~B) + 1 == 1 iff A >= B using log2(W) associative (g, p) tree!
		std::vector<RTLIL::SigBit> g(W), p(W);
		for (int i = 0; i < W; ++i) {
			RTLIL::Wire *nb = mod->addWire(NEW_ID, 1);
			mod->addNotGate(NEW_ID, B[i], nb);
			RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
			RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
			if (i == 0) {
				mod->addOrGate(NEW_ID, A[0], nb, gw);
				mod->addOrGate(NEW_ID, A[0], nb, pw);
			} else {
				mod->addAndGate(NEW_ID, A[i], nb, gw);
				mod->addOrGate(NEW_ID, A[i], nb, pw);
			}
			g[i] = gw; p[i] = pw;
		}
		while (g.size() > 1) {
			std::vector<RTLIL::SigBit> ng, np;
			for (size_t i = 0; i + 1 < g.size(); i += 2) {
				// Combine low=i, high=i+1
				RTLIL::Wire *t = mod->addWire(NEW_ID, 1);
				mod->addAndGate(NEW_ID, p[i + 1], g[i], t);
				RTLIL::Wire *gw = mod->addWire(NEW_ID, 1);
				mod->addOrGate(NEW_ID, g[i + 1], t, gw);
				ng.push_back(gw);
				if (g.size() > 2) {
					RTLIL::Wire *pw = mod->addWire(NEW_ID, 1);
					mod->addAndGate(NEW_ID, p[i + 1], p[i], pw);
					np.push_back(pw);
				} else {
					np.push_back(p[i + 1]);
				}
			}
			if (g.size() & 1) {
				ng.push_back(g.back());
				np.push_back(p.back());
			}
			g = std::move(ng);
			p = std::move(np);
		}
		if (invert) mod->addNotGate(NEW_ID, g[0], Y[0]);
		else        mod->connect(Y[0], g[0]);
		for (int i = 1; i < Y.size(); ++i) mod->connect(Y[i], RTLIL::S0);
		mod->remove(c);
		++lowered;
	}
	return lowered;
}

static BitHeapStats run_bitheap_module(RTLIL::Module *mod, const BitHeapCellLib &lib,
                                       bool use_cmpr42, bool slack_prefix, bool flag_cmp) {
	BitHeapStats stats;
	stats.mux_hoists = hoist_mux_over_add(mod, lib);

	SigMap sigmap(mod);
	dict<RTLIL::SigSpec, RTLIL::Cell*> arith_drv;
	dict<RTLIL::SigBit, int> use_cnt;
	for (auto *w : mod->wires())
		if (w->port_output)
			for (int i = 0; i < w->width; ++i) use_cnt[sigmap(RTLIL::SigBit(w, i))] += 1;
	for (auto *c : mod->cells()) {
		if (is_unsigned_arith(c))
			arith_drv[sigmap(c->getPort(ID::Y))] = c;
		for (auto &conn : c->connections()) {
			if (!c->known() || c->input(conn.first))
				for (int i = 0; i < conn.second.size(); ++i) use_cnt[sigmap(conn.second[i])] += 1;
		}
	}

	auto is_single_use_sig = [&](const RTLIL::SigSpec &s) -> bool {
		for (int i = 0; i < s.size(); ++i)
			if (use_cnt[sigmap(s[i])] != 1) return false;
		return true;
	};

	// Collect root unsigned arithmetic cells (not feeding solely another unsigned arith cell)
	pool<RTLIL::Cell*> internal_arith;
	for (auto *c : mod->cells()) {
		if (!is_unsigned_arith(c)) continue;
		for (RTLIL::IdString pid : {ID::A, ID::B}) {
			RTLIL::SigSpec inp = sigmap(c->getPort(pid));
			auto it = arith_drv.find(inp);
			if (it != arith_drv.end() && it->second != c && is_single_use_sig(inp) &&
			    it->second->getPort(ID::Y).size() == c->getPort(ID::Y).size()) {
				internal_arith.insert(it->second);
			}
		}
	}

	std::vector<RTLIL::Cell*> roots;
	for (auto *c : mod->cells()) {
		if (!is_unsigned_arith(c) || internal_arith.count(c)) continue;
		int W = c->getPort(ID::Y).size();
		if (W >= 4 && W <= 64) roots.push_back(c);
	}
	std::sort(roots.begin(), roots.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	pool<RTLIL::Cell*> consumed;
	for (auto *root : roots) {
		if (consumed.count(root)) continue;
		int W = root->getPort(ID::Y).size();
		std::vector<std::vector<HeapBit>> cols(W);
		std::vector<RTLIL::Cell*> tree_cells;

		std::function<void(const RTLIL::SigSpec&, int, int)> gather =
			[&](const RTLIL::SigSpec &raw_s, int shift, int depth) {
				RTLIL::SigSpec s = sigmap(raw_s);
				if (shift >= W) return;
				if (s.is_fully_const()) {
					RTLIL::Const k = s.as_const();
					for (int i = 0; i < k.size() && (i + shift) < W; ++i) {
						if (k[i] == RTLIL::S1) cols[i + shift].push_back({RTLIL::S1, depth});
					}
					return;
				}
				auto it = arith_drv.find(s);
				if (it != arith_drv.end() && !consumed.count(it->second) && depth < 6 &&
				    (depth == 0 || (is_single_use_sig(s) && it->second->getPort(ID::Y).size() == W))) {
					RTLIL::Cell *ac = it->second;
					RTLIL::SigSpec AA = ac->getPort(ID::A);
					RTLIL::SigSpec BB = ac->getPort(ID::B);
					if (ac->type == ID($add)) {
						consumed.insert(ac);
						tree_cells.push_back(ac);
						gather(AA, shift, depth + 1);
						gather(BB, shift, depth + 1);
						return;
					}
					if (ac->type == ID($sub)) {
						// A - B = A + ~B + 1 (mod 2^W)
						consumed.insert(ac);
						tree_cells.push_back(ac);
						gather(AA, shift, depth + 1);
						RTLIL::SigSpec b_ext = BB;
						b_ext.extend_u0(W - shift, false);
						for (int i = 0; i < W - shift; ++i) {
							RTLIL::Wire *nb = mod->addWire(NEW_ID, 1);
							mod->addNotGate(NEW_ID, b_ext[i], nb);
							cols[i + shift].push_back({nb, 1});
						}
						cols[shift].push_back({RTLIL::S1, 0});
						return;
					}
					if (ac->type == ID($mul)) {
						RTLIL::SigSpec sa = sigmap(AA), sb = sigmap(BB);
						if (sb.is_fully_const() || sa.is_fully_const()) {
							RTLIL::SigSpec var_op = sb.is_fully_const() ? AA : BB;
							RTLIL::Const cst_op = (sb.is_fully_const() ? sb : sa).as_const();
							int ones = 0;
							for (int i = 0; i < std::min(cst_op.size(), W); ++i) if (cst_op[i] == RTLIL::S1) ++ones;
							if (ones <= 8) {
								consumed.insert(ac);
								tree_cells.push_back(ac);
								++stats.const_muls_expanded;
								for (int i = 0; i < std::min(cst_op.size(), W - shift); ++i) {
									if (cst_op[i] == RTLIL::S1) gather(var_op, shift + i, depth + 1);
								}
								return;
							}
						} else if (sa.size() <= 16 && sb.size() <= 16 && W <= 32) {
							consumed.insert(ac);
							tree_cells.push_back(ac);
							++stats.var_muls_expanded;
							for (int i = 0; i < sa.size(); ++i) {
								for (int j = 0; j < sb.size(); ++j) {
									if (i + j + shift >= W) continue;
									if (sa[i] == RTLIL::S0 || sb[j] == RTLIL::S0) continue;
									RTLIL::Wire *pp = mod->addWire(NEW_ID, 1);
									mod->addAndGate(NEW_ID, sa[i], sb[j], pp);
									cols[i + j + shift].push_back({pp, 1});
								}
							}
							return;
						}
					}
				}
				// Leaf operand: assign real logic arrival (0=PI/const, 1=internal cell such as $mux)
				for (int i = 0; i < s.size() && (i + shift) < W; ++i) {
					if (s[i] != RTLIL::S0) {
						int bit_arr = (s[i].wire && !s[i].wire->port_input) ? 1 : 0;
						cols[i + shift].push_back({s[i], bit_arr});
					}
				}
			};

		// Only fuse if root has >= 2 fused arith cells OR is a >=8b $add/$mul
		size_t prev_used = consumed.size();
		gather(root->getPort(ID::Y), 0, 0);
		size_t newly_used = consumed.size() - prev_used;
		if (newly_used == 0) continue;
		if (newly_used == 1 && root->type == ID($add) && W < 8) {
			// Undo trivial small add — keep untouched
			consumed.erase(root);
			continue;
		}
		if (newly_used >= 2) ++stats.trees_fused;
		compress_and_emit_bitheap(mod, lib, cols, root->getPort(ID::Y), use_cmpr42, slack_prefix, stats);
		for (auto *tc : tree_cells) mod->remove(tc);
	}

	if (flag_cmp) stats.flag_cmps = lower_flag_direct_cmps(mod);
	return stats;
}

} // namespace

struct PhoenixBitheapDatapathPass : public Pass {
	PhoenixBitheapDatapathPass() : Pass("phoenix_bitheap_datapath", "Wave Y18 cross-operator fused bit-heap (CMPR42/ADDF/ADDH) & Han-Carlson prefix datapath synthesizer") {}

	void help() override {
		log("\n");
		log("    phoenix_bitheap_datapath [-liberty <lib>] [-use_cmpr42] [-slack_prefix]\n");
		log("                             [-flag_cmp] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string lib_path, report_json;
		bool use_cmpr42 = false, slack_prefix = false, flag_cmp = false;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-liberty" && argidx + 1 < args.size()) lib_path = args[++argidx];
			else if (args[argidx] == "-use_cmpr42") use_cmpr42 = true;
			else if (args[argidx] == "-slack_prefix") slack_prefix = true;
			else if (args[argidx] == "-flag_cmp") flag_cmp = true;
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		BitHeapCellLib lib;
		lib.load(lib_path);

		BitHeapStats tot;
		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;
			auto s = run_bitheap_module(mod, lib, use_cmpr42, slack_prefix, flag_cmp);
			tot.mux_hoists += s.mux_hoists;
			tot.trees_fused += s.trees_fused;
			tot.const_muls_expanded += s.const_muls_expanded;
			tot.var_muls_expanded += s.var_muls_expanded;
			tot.cmpr42_used += s.cmpr42_used;
			tot.fa_used += s.fa_used;
			tot.ha_used += s.ha_used;
			tot.prefix_adders += s.prefix_adders;
			tot.prefix_black_cells += s.prefix_black_cells;
			tot.flag_cmps += s.flag_cmps;
		}
		double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

		log("phoenix_bitheap_datapath: mux_hoists=%zu trees_fused=%zu const_mul=%zu var_mul=%zu cmpr42=%zu fa=%zu ha=%zu prefix=%zu (black=%zu) flag_cmp=%zu (%.2f ms)\n",
		    tot.mux_hoists, tot.trees_fused, tot.const_muls_expanded, tot.var_muls_expanded,
		    tot.cmpr42_used, tot.fa_used, tot.ha_used, tot.prefix_adders, tot.prefix_black_cells,
		    tot.flag_cmps, elapsed_ms);

		if (!report_json.empty()) {
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.bitheap_datapath.v4\",\n"
			    << "  \"zero_external_abc\": true,\n"
			    << "  \"cmpr42_lib_verified\": " << (lib.has_c42 ? "true" : "false") << ",\n"
			    << "  \"fa_lib_verified\": " << (lib.has_fa ? "true" : "false") << ",\n"
			    << "  \"ha_lib_verified\": " << (lib.has_ha ? "true" : "false") << ",\n"
			    << "  \"mux_hoists\": " << tot.mux_hoists << ",\n"
			    << "  \"trees_fused\": " << tot.trees_fused << ",\n"
			    << "  \"const_muls_expanded\": " << tot.const_muls_expanded << ",\n"
			    << "  \"var_muls_expanded\": " << tot.var_muls_expanded << ",\n"
			    << "  \"cmpr42_used\": " << tot.cmpr42_used << ",\n"
			    << "  \"fa_used\": " << tot.fa_used << ",\n"
			    << "  \"ha_used\": " << tot.ha_used << ",\n"
			    << "  \"prefix_adders\": " << tot.prefix_adders << ",\n"
			    << "  \"prefix_black_cells\": " << tot.prefix_black_cells << ",\n"
			    << "  \"flag_cmps\": " << tot.flag_cmps << ",\n"
			    << "  \"slack_prefix_enabled\": " << (slack_prefix ? "true" : "false") << ",\n"
			    << "  \"elapsed_ms\": " << elapsed_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixBitheapDatapathPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
