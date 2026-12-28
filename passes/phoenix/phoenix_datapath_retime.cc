/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Commercial-Class Datapath Lowering (`phoenix_datapath`) &
 *  Certified Leiserson-Saxe Retiming + Glitch-Free ICG Extraction (`phoenix_retime`).
 *
 *  References:
 *    - Kogge & Stone, IEEE Trans. Computers 1973; Brent & Kung, IEEE TC 1982;
 *      Han & Carlson, IEEE Symp. Computer Arithmetic 1987 (parallel-prefix adders)
 *    - Booth, Q. J. Mech. Appl. Math. 1951; Wallace, IEEE Trans. EC 1964; Dadda 1965
 *    - Leiserson & Saxe, Algorithmica 1991 (synchronous circuitry retiming)
 *    - Shenoy & Rudell, ICCAD 1994 (efficient implementation of retiming)
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/yosys.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// ---------------------------------------------------------------------------
// Helpers: bit-level gate builders returning RTLIL::SigBit
// ---------------------------------------------------------------------------

RTLIL::SigBit mk_and(RTLIL::Module *m, RTLIL::SigBit a, RTLIL::SigBit b) {
	if (a == RTLIL::S0 || b == RTLIL::S0) return RTLIL::S0;
	if (a == RTLIL::S1) return b;
	if (b == RTLIL::S1) return a;
	if (a == b) return a;
	RTLIL::Wire *y = m->addWire(NEW_ID, 1);
	m->addAndGate(NEW_ID, a, b, y);
	return RTLIL::SigBit(y);
}

RTLIL::SigBit mk_or(RTLIL::Module *m, RTLIL::SigBit a, RTLIL::SigBit b) {
	if (a == RTLIL::S1 || b == RTLIL::S1) return RTLIL::S1;
	if (a == RTLIL::S0) return b;
	if (b == RTLIL::S0) return a;
	if (a == b) return a;
	RTLIL::Wire *y = m->addWire(NEW_ID, 1);
	m->addOrGate(NEW_ID, a, b, y);
	return RTLIL::SigBit(y);
}

RTLIL::SigBit mk_xor(RTLIL::Module *m, RTLIL::SigBit a, RTLIL::SigBit b) {
	if (a == RTLIL::S0) return b;
	if (b == RTLIL::S0) return a;
	if (a == b) return RTLIL::S0;
	RTLIL::Wire *y = m->addWire(NEW_ID, 1);
	m->addXorGate(NEW_ID, a, b, y);
	return RTLIL::SigBit(y);
}

RTLIL::SigBit mk_not(RTLIL::Module *m, RTLIL::SigBit a) {
	if (a == RTLIL::S0) return RTLIL::S1;
	if (a == RTLIL::S1) return RTLIL::S0;
	RTLIL::Wire *y = m->addWire(NEW_ID, 1);
	m->addNotGate(NEW_ID, a, y);
	return RTLIL::SigBit(y);
}

// 3:2 Full Adder (Carry-Save Adder)
std::pair<RTLIL::SigBit, RTLIL::SigBit> mk_fa(RTLIL::Module *m, RTLIL::SigBit a, RTLIL::SigBit b, RTLIL::SigBit c) {
	RTLIL::SigBit axb = mk_xor(m, a, b);
	RTLIL::SigBit sum = mk_xor(m, axb, c);
	RTLIL::SigBit cout = mk_or(m, mk_and(m, a, b), mk_and(m, axb, c));
	return {sum, cout};
}

// 2:2 Half Adder
std::pair<RTLIL::SigBit, RTLIL::SigBit> mk_ha(RTLIL::Module *m, RTLIL::SigBit a, RTLIL::SigBit b) {
	return {mk_xor(m, a, b), mk_and(m, a, b)};
}

// Extend SigSpec to exact width W with signed or unsigned extension
std::vector<RTLIL::SigBit> extend_bits(const RTLIL::SigSpec &sig, int W, bool is_signed) {
	std::vector<RTLIL::SigBit> out(W, RTLIL::S0);
	int src_w = GetSize(sig);
	for (int i = 0; i < W; ++i) {
		if (i < src_w) {
			out[i] = sig[i];
		} else if (is_signed && src_w > 0) {
			out[i] = sig[src_w - 1];
		} else {
			out[i] = RTLIL::S0;
		}
	}
	return out;
}

// Prefix operator: (G_hi, P_hi) o (G_lo, P_lo) = (G_hi | (P_hi & G_lo), P_hi & P_lo)
std::pair<RTLIL::SigBit, RTLIL::SigBit> prefix_black(RTLIL::Module *m,
                                                     std::pair<RTLIL::SigBit, RTLIL::SigBit> hi,
                                                     std::pair<RTLIL::SigBit, RTLIL::SigBit> lo) {
	RTLIL::SigBit g = mk_or(m, hi.first, mk_and(m, hi.second, lo.first));
	RTLIL::SigBit p = mk_and(m, hi.second, lo.second);
	return {g, p};
}

// Exact W-bit parallel-prefix adder: a + b + cin -> sum[0..W-1]
std::vector<RTLIL::SigBit> build_prefix_adder(RTLIL::Module *m,
                                              const std::vector<RTLIL::SigBit> &a,
                                              const std::vector<RTLIL::SigBit> &b,
                                              RTLIL::SigBit cin,
                                              const std::string &arch,
                                              int &prefix_depth_out) {
	int W = static_cast<int>(a.size());
	std::vector<RTLIL::SigBit> p0(W), g0(W);
	for (int i = 0; i < W; ++i) {
		p0[i] = mk_xor(m, a[i], b[i]);
		g0[i] = mk_and(m, a[i], b[i]);
	}

	// Fold cin into bit 0 carry generate
	std::vector<RTLIL::SigBit> G = g0;
	std::vector<RTLIL::SigBit> P = p0;
	if (cin != RTLIL::S0 && W > 0) {
		G[0] = mk_or(m, g0[0], mk_and(m, p0[0], cin));
	}

	int levels = 0;
	if (arch == "brent_kung") {
		// Up-sweep tree (reduction)
		int step = 1;
		while (step < W) {
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			for (int i = 2 * step - 1; i < W; i += 2 * step) {
				auto gp = prefix_black(m, {G[i], P[i]}, {G[i - step], P[i - step]});
				nG[i] = gp.first;
				nP[i] = gp.second;
			}
			G.swap(nG);
			P.swap(nP);
			step *= 2;
			++levels;
		}
		// Down-sweep tree (inverse propagation)
		step /= 2;
		while (step >= 1) {
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			bool did = false;
			for (int i = 3 * step - 1; i < W; i += 2 * step) {
				auto gp = prefix_black(m, {G[i], P[i]}, {G[i - step], P[i - step]});
				nG[i] = gp.first;
				nP[i] = gp.second;
				did = true;
			}
			if (did) {
				G.swap(nG);
				P.swap(nP);
				++levels;
			}
			step /= 2;
		}
	} else if (arch == "han_carlson") {
		// Step 0: combine odd bits with preceding even bit
		{
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			for (int i = 1; i < W; i += 2) {
				auto gp = prefix_black(m, {G[i], P[i]}, {G[i - 1], P[i - 1]});
				nG[i] = gp.first;
				nP[i] = gp.second;
			}
			G.swap(nG);
			P.swap(nP);
			if (W > 1) ++levels;
		}
		// Kogge-Stone across odd indices only (stride 2, 4, 8, ...)
		for (int step = 2; step < W; step *= 2) {
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			for (int i = 1; i < W; i += 2) {
				if (i >= step) {
					auto gp = prefix_black(m, {G[i], P[i]}, {G[i - step], P[i - step]});
					nG[i] = gp.first;
					nP[i] = gp.second;
				}
			}
			G.swap(nG);
			P.swap(nP);
			++levels;
		}
		// Final step: update even bits >= 2 from preceding odd bit
		{
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			bool did = false;
			for (int i = 2; i < W; i += 2) {
				auto gp = prefix_black(m, {G[i], P[i]}, {G[i - 1], P[i - 1]});
				nG[i] = gp.first;
				nP[i] = gp.second;
				did = true;
			}
			if (did) {
				G.swap(nG);
				P.swap(nP);
				++levels;
			}
		}
	} else {
		// Kogge-Stone: minimal logic depth ceil(log2(W))
		for (int step = 1; step < W; step *= 2) {
			std::vector<RTLIL::SigBit> nG = G, nP = P;
			for (int i = step; i < W; ++i) {
				auto gp = prefix_black(m, {G[i], P[i]}, {G[i - step], P[i - step]});
				nG[i] = gp.first;
				nP[i] = gp.second;
			}
			G.swap(nG);
			P.swap(nP);
			++levels;
		}
	}

	prefix_depth_out = std::max(prefix_depth_out, levels);
	std::vector<RTLIL::SigBit> sum(W);
	for (int i = 0; i < W; ++i) {
		RTLIL::SigBit carry_in = (i == 0) ? cin : G[i - 1];
		sum[i] = mk_xor(m, p0[i], carry_in);
	}
	return sum;
}

// Wallace/Dadda 3:2 + 2:2 CSA reduction over W columns until max column height <= 2
void wallace_reduce(RTLIL::Module *m,
                    std::vector<std::vector<RTLIL::SigBit>> &cols,
                    int &csa_stages_out) {
	int W = static_cast<int>(cols.size());
	int stages = 0;
	while (true) {
		size_t max_h = 0;
		for (const auto &c : cols) max_h = std::max(max_h, c.size());
		if (max_h <= 2) break;

		std::vector<std::vector<RTLIL::SigBit>> next(W);
		for (int col = 0; col < W; ++col) {
			size_t idx = 0;
			size_t h = cols[col].size();
			while (h - idx >= 3) {
				auto sc = mk_fa(m, cols[col][idx], cols[col][idx + 1], cols[col][idx + 2]);
				next[col].push_back(sc.first);
				if (col + 1 < W) next[col + 1].push_back(sc.second);
				idx += 3;
			}
			if (h - idx == 2 && col + 1 < W && cols[col].size() > 2) {
				auto sc = mk_ha(m, cols[col][idx], cols[col][idx + 1]);
				next[col].push_back(sc.first);
				next[col + 1].push_back(sc.second);
				idx += 2;
			}
			while (idx < h) {
				next[col].push_back(cols[col][idx++]);
			}
		}
		cols.swap(next);
		++stages;
		if (stages > 64) break;
	}
	csa_stages_out = std::max(csa_stages_out, stages);
}

// Build exact modulo-2^W sum of (a * b) [+ optional addend c] using Radix-4 Modified Booth
// partial products + Wallace 3:2/2:2 CSA reduction + selected parallel-prefix adder.
std::vector<RTLIL::SigBit> build_booth_wallace_mac(RTLIL::Module *m,
                                                   const std::vector<RTLIL::SigBit> &a,
                                                   const std::vector<RTLIL::SigBit> &b,
                                                   const std::vector<RTLIL::SigBit> *c_opt,
                                                   const std::string &adder_arch,
                                                   int &csa_stages_out,
                                                   int &prefix_depth_out) {
	int W = static_cast<int>(a.size());
	std::vector<std::vector<RTLIL::SigBit>> cols(W);

	// Precompute 2*a shifted left by 1 (modulo 2^W)
	std::vector<RTLIL::SigBit> two_a(W, RTLIL::S0);
	for (int i = 1; i < W; ++i) two_a[i] = a[i - 1];

	// Radix-4 Modified Booth groups: k = 0, 2, 4, ... < W
	for (int k = 0; k < W; k += 2) {
		RTLIL::SigBit bm1 = (k == 0) ? RTLIL::S0 : b[k - 1];
		RTLIL::SigBit b0 = b[k];
		RTLIL::SigBit b1 = (k + 1 < W) ? b[k + 1] : b[W - 1]; // sign-safe because W-bit product mod 2^W

		// Exact radix-4 digit encoding:
		// neg = b1
		// one = b0 ^ bm1
		// two = (b1 & ~b0 & ~bm1) | (~b1 & b0 & bm1)
		RTLIL::SigBit neg = b1;
		RTLIL::SigBit one = mk_xor(m, b0, bm1);
		RTLIL::SigBit two = mk_or(m,
			mk_and(m, b1, mk_and(m, mk_not(m, b0), mk_not(m, bm1))),
			mk_and(m, mk_not(m, b1), mk_and(m, b0, bm1)));

		// Partial product bit j placed at column (k + j) < W
		// If neg == 1, invert magnitude bits and add +1 at column k (exact 2's complement mod 2^W!)
		for (int j = 0; j + k < W; ++j) {
			RTLIL::SigBit mag = mk_or(m, mk_and(m, one, a[j]), mk_and(m, two, two_a[j]));
			RTLIL::SigBit pp = mk_xor(m, mag, neg);
			cols[k + j].push_back(pp);
		}
		// Add correction +1 at column k when neg == 1 (only needed if one|two is 1? No! For b1=1,b0=1,bm1=1,
		// mag=0, ~mag = all 1s = -1 mod 2^W, adding +1 restores 0! Always exact!)
		cols[k].push_back(neg);
	}

	if (c_opt != nullptr) {
		for (int i = 0; i < W; ++i) {
			cols[i].push_back((*c_opt)[i]);
		}
	}

	wallace_reduce(m, cols, csa_stages_out);

	std::vector<RTLIL::SigBit> r0(W, RTLIL::S0), r1(W, RTLIL::S0);
	for (int i = 0; i < W; ++i) {
		if (cols[i].size() >= 1) r0[i] = cols[i][0];
		if (cols[i].size() >= 2) r1[i] = cols[i][1];
	}
	return build_prefix_adder(m, r0, r1, RTLIL::S0, adder_arch, prefix_depth_out);
}

struct PhoenixDatapathPass : public Pass {
	PhoenixDatapathPass() : Pass("phoenix_datapath", "parallel-prefix adders, Booth-Wallace CSA multipliers, and fused MAC lowering") {}

	void help() override {
		log("\n");
		log("    phoenix_datapath [options]\n");
		log("\n");
		log("Lower arithmetic $add/$mul/MAC cones into exact structural parallel-prefix\n");
		log("adders (Kogge-Stone, Brent-Kung, Han-Carlson), Radix-4 Booth-Wallace CSA\n");
		log("multipliers, and fused multiply-accumulate trees.\n");
		log("\n");
		log("    -adder <kogge_stone|brent_kung|han_carlson>\n");
		log("        Parallel-prefix adder architecture (default: kogge_stone).\n");
		log("    -booth_wallace\n");
		log("        Lower $mul cells via Radix-4 Booth + Wallace 3:2/2:2 CSA tree.\n");
		log("    -mac_fuse\n");
		log("        Fuse single-fanout $add($mul(A,B), C) into a single Wallace CSA tree.\n");
		log("    -min_width <N>\n");
		log("        Minimum output width to lower (default: 4).\n");
		log("    -report_json <file>\n");
		log("        Write structured JSON telemetry report.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_DATAPATH pass (prefix adders / Booth-Wallace / fused MAC).\n");

		std::string adder_arch = "kogge_stone";
		bool booth_wallace = false;
		bool mac_fuse = false;
		int min_width = 4;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-adder" && argidx + 1 < args.size()) {
				adder_arch = args[++argidx];
				continue;
			}
			if (args[argidx] == "-booth_wallace") {
				booth_wallace = true;
				continue;
			}
			if (args[argidx] == "-mac_fuse") {
				mac_fuse = true;
				continue;
			}
			if (args[argidx] == "-min_width" && argidx + 1 < args.size()) {
				min_width = std::max(2, std::atoi(args[++argidx].c_str()));
				continue;
			}
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
				continue;
			}
			break;
		}
		extra_args(args, argidx, design);

		if (adder_arch != "kogge_stone" && adder_arch != "brent_kung" && adder_arch != "han_carlson")
			log_cmd_error("Unknown -adder architecture '%s' (expected kogge_stone, brent_kung, or han_carlson).\n", adder_arch.c_str());

		int adders_lowered = 0;
		int mults_lowered = 0;
		int macs_fused = 0;
		int max_csa_stages = 0;
		int max_prefix_depth = 0;
		double est_delay_before = 0.0;
		double est_delay_after = 0.0;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;

			SigMap sigmap(mod);

			// Collect SigBit usage counts for safe single-fanout MAC fusion
			dict<RTLIL::SigBit, int> bit_uses;
			pool<RTLIL::SigBit> output_bits;
			for (auto *w : mod->wires()) {
				if (w->port_output) {
					for (auto b : sigmap(RTLIL::SigSpec(w))) output_bits.insert(b);
				}
			}
			for (auto *c : mod->cells()) {
				for (const auto &conn : c->connections()) {
					if (c->input(conn.first)) {
						for (auto b : sigmap(conn.second)) bit_uses[b]++;
					}
				}
			}

			// Map driver SigSpec (mapped via sigmap) -> $mul cell
			dict<RTLIL::SigBit, RTLIL::Cell*> mul_driver_bit;
			std::vector<RTLIL::Cell*> mul_cells, add_cells;
			for (auto *c : mod->selected_cells()) {
				if (c->type == ID($mul)) {
					mul_cells.push_back(c);
					for (auto b : sigmap(c->getPort(ID::Y))) mul_driver_bit[b] = c;
				} else if (c->type == ID($add)) {
					add_cells.push_back(c);
				}
			}

			pool<RTLIL::Cell*> removed_cells;

			// 1. Fused MAC: $add($mul(A,B), C) or $add(C, $mul(A,B))
			if (mac_fuse) {
				for (auto *add_c : add_cells) {
					if (removed_cells.count(add_c)) continue;
					int W = GetSize(add_c->getPort(ID::Y));
					if (W < min_width) continue;

					bool a_signed = add_c->getParam(ID::A_SIGNED).as_bool();
					bool b_signed = add_c->getParam(ID::B_SIGNED).as_bool();

					for (int side = 0; side < 2; ++side) {
						RTLIL::IdString m_port = (side == 0) ? ID::A : ID::B;
						RTLIL::IdString c_port = (side == 0) ? ID::B : ID::A;
						bool m_ext_signed = (side == 0) ? a_signed : b_signed;
						bool c_ext_signed = (side == 0) ? b_signed : a_signed;

						RTLIL::SigSpec msig = sigmap(add_c->getPort(m_port));
						if (GetSize(msig) == 0) continue;
						auto it = mul_driver_bit.find(msig[0]);
						if (it == mul_driver_bit.end()) continue;
						RTLIL::Cell *mul_c = it->second;
						if (removed_cells.count(mul_c)) continue;

						RTLIL::SigSpec my = sigmap(mul_c->getPort(ID::Y));
						if (my != msig) continue;
						// Ensure $mul output is strictly single-fanout and not a module output port
						bool single_fanout = true;
						for (auto b : my) {
							if (output_bits.count(b) || bit_uses.at(b, 0) != 1) {
								single_fanout = false;
								break;
							}
						}
						if (!single_fanout) continue;
						if (GetSize(my) < W && (mul_c->getParam(ID::A_SIGNED).as_bool() || m_ext_signed)) {
							// Safe if we extend mul operands when widths match W or unsigned exact
							if (GetSize(my) < W) continue;
						}

						bool ma_signed = mul_c->getParam(ID::A_SIGNED).as_bool();
						bool mb_signed = mul_c->getParam(ID::B_SIGNED).as_bool();
						auto av = extend_bits(sigmap(mul_c->getPort(ID::A)), W, ma_signed);
						auto bv = extend_bits(sigmap(mul_c->getPort(ID::B)), W, mb_signed);
						auto cv = extend_bits(sigmap(add_c->getPort(c_port)), W, c_ext_signed);

						int csa_s = 0, p_d = 0;
						auto sum = build_booth_wallace_mac(mod, av, bv, &cv, adder_arch, csa_s, p_d);
						max_csa_stages = std::max(max_csa_stages, csa_s);
						max_prefix_depth = std::max(max_prefix_depth, p_d);

						RTLIL::SigSpec ysig = add_c->getPort(ID::Y);
						for (int i = 0; i < W; ++i) mod->connect(ysig[i], sum[i]);

						// Rough analytical delay model (ps, normalized FO4-equiv)
						est_delay_before += (W * 12.0 + W * 9.0);
						est_delay_after += (csa_s * 14.0 + p_d * 10.0 + 18.0);

						removed_cells.insert(add_c);
						removed_cells.insert(mul_c);
						++macs_fused;
						break;
					}
				}
			}

			// 2. Remaining standalone $mul cells via Booth-Wallace
			if (booth_wallace) {
				for (auto *mul_c : mul_cells) {
					if (removed_cells.count(mul_c)) continue;
					int W = GetSize(mul_c->getPort(ID::Y));
					if (W < min_width) continue;

					bool a_signed = mul_c->getParam(ID::A_SIGNED).as_bool();
					bool b_signed = mul_c->getParam(ID::B_SIGNED).as_bool();
					auto av = extend_bits(sigmap(mul_c->getPort(ID::A)), W, a_signed);
					auto bv = extend_bits(sigmap(mul_c->getPort(ID::B)), W, b_signed);

					int csa_s = 0, p_d = 0;
					auto prod = build_booth_wallace_mac(mod, av, bv, nullptr, adder_arch, csa_s, p_d);
					max_csa_stages = std::max(max_csa_stages, csa_s);
					max_prefix_depth = std::max(max_prefix_depth, p_d);

					RTLIL::SigSpec ysig = mul_c->getPort(ID::Y);
					for (int i = 0; i < W; ++i) mod->connect(ysig[i], prod[i]);

					est_delay_before += W * 12.0;
					est_delay_after += (csa_s * 14.0 + p_d * 10.0 + 12.0);
					removed_cells.insert(mul_c);
					++mults_lowered;
				}
			}

			// 3. Remaining $add cells via parallel-prefix adder
			for (auto *add_c : add_cells) {
				if (removed_cells.count(add_c)) continue;
				int W = GetSize(add_c->getPort(ID::Y));
				if (W < min_width) continue;

				bool a_signed = add_c->getParam(ID::A_SIGNED).as_bool();
				bool b_signed = add_c->getParam(ID::B_SIGNED).as_bool();
				auto av = extend_bits(sigmap(add_c->getPort(ID::A)), W, a_signed);
				auto bv = extend_bits(sigmap(add_c->getPort(ID::B)), W, b_signed);

				int p_d = 0;
				auto sum = build_prefix_adder(mod, av, bv, RTLIL::S0, adder_arch, p_d);
				max_prefix_depth = std::max(max_prefix_depth, p_d);

				RTLIL::SigSpec ysig = add_c->getPort(ID::Y);
				for (int i = 0; i < W; ++i) mod->connect(ysig[i], sum[i]);

				est_delay_before += W * 9.0;
				est_delay_after += (p_d * 10.0 + 12.0);
				removed_cells.insert(add_c);
				++adders_lowered;
			}

			for (auto *c : removed_cells) {
				mod->remove(c);
			}
			if (!removed_cells.empty()) {
				auto &mon = get_or_install_monitor(design);
				mon.bump_module(mod);
			}
		}

		log("phoenix_datapath [%s]: adders=%d mults=%d macs_fused=%d max_csa=%d max_prefix_depth=%d\n",
		    adder_arch.c_str(), adders_lowered, mults_lowered, macs_fused, max_csa_stages, max_prefix_depth);

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.datapath.v1\",\n"
			    << "  \"adder_arch\": \"" << json_escape(adder_arch) << "\",\n"
			    << "  \"booth_wallace\": " << (booth_wallace ? "true" : "false") << ",\n"
			    << "  \"mac_fuse\": " << (mac_fuse ? "true" : "false") << ",\n"
			    << "  \"adders_lowered\": " << adders_lowered << ",\n"
			    << "  \"multipliers_lowered\": " << mults_lowered << ",\n"
			    << "  \"macs_fused\": " << macs_fused << ",\n"
			    << "  \"csa_stages_max\": " << max_csa_stages << ",\n"
			    << "  \"prefix_depth_max\": " << max_prefix_depth << ",\n"
			    << "  \"estimated_delay_ps_before\": " << est_delay_before << ",\n"
			    << "  \"estimated_delay_ps_after\": " << est_delay_after << "\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_datapath: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixDatapathPass;

// ---------------------------------------------------------------------------
// Leiserson-Saxe Bellman-Ford Retiming + Glitch-Free ICG Extraction
// ---------------------------------------------------------------------------

double comb_cell_delay_ps(const RTLIL::Cell *c) {
	if (c->type == ID($_NOT_)) return 4.0;
	if (c->type == ID($_AND_) || c->type == ID($_NAND_) || c->type == ID($_OR_) || c->type == ID($_NOR_)) return 8.0;
	if (c->type == ID($_XOR_) || c->type == ID($_XNOR_)) return 14.0;
	if (c->type == ID($_MUX_)) return 12.0;
	if (c->type == ID($not)) return 5.0;
	if (c->type == ID($and) || c->type == ID($or)) return 10.0;
	if (c->type == ID($xor) || c->type == ID($xnor)) return 16.0;
	if (c->type == ID($mux)) return 12.0;
	if (c->type == ID($add) || c->type == ID($sub)) return 24.0;
	return 0.0;
}

bool is_retimable_comb_gate(const RTLIL::Cell *c) {
	return c->type == ID($_NOT_) || c->type == ID($_AND_) || c->type == ID($_NAND_) ||
	       c->type == ID($_OR_) || c->type == ID($_NOR_) || c->type == ID($_XOR_) ||
	       c->type == ID($_XNOR_) || c->type == ID($_MUX_);
}

RTLIL::State eval_comb_gate_init(const RTLIL::Cell *c, const std::vector<RTLIL::State> &in_vals) {
	auto s0 = in_vals.size() > 0 ? in_vals[0] : RTLIL::State::Sx;
	auto s1 = in_vals.size() > 1 ? in_vals[1] : RTLIL::State::Sx;
	auto s2 = in_vals.size() > 2 ? in_vals[2] : RTLIL::State::Sx;
	auto to_b = [](RTLIL::State s) -> int {
		if (s == RTLIL::State::S0) return 0;
		if (s == RTLIL::State::S1) return 1;
		return -1;
	};
	int a = to_b(s0), b = to_b(s1), s = to_b(s2);
	if (c->type == ID($_NOT_)) return (a == 0) ? RTLIL::State::S1 : (a == 1 ? RTLIL::State::S0 : RTLIL::State::Sx);
	if (c->type == ID($_AND_)) return (a == 0 || b == 0) ? RTLIL::State::S0 : ((a == 1 && b == 1) ? RTLIL::State::S1 : RTLIL::State::Sx);
	if (c->type == ID($_NAND_)) return (a == 0 || b == 0) ? RTLIL::State::S1 : ((a == 1 && b == 1) ? RTLIL::State::S0 : RTLIL::State::Sx);
	if (c->type == ID($_OR_)) return (a == 1 || b == 1) ? RTLIL::State::S1 : ((a == 0 && b == 0) ? RTLIL::State::S0 : RTLIL::State::Sx);
	if (c->type == ID($_NOR_)) return (a == 1 || b == 1) ? RTLIL::State::S0 : ((a == 0 && b == 0) ? RTLIL::State::S1 : RTLIL::State::Sx);
	if (c->type == ID($_XOR_)) return (a < 0 || b < 0) ? RTLIL::State::Sx : ((a ^ b) ? RTLIL::State::S1 : RTLIL::State::S0);
	if (c->type == ID($_XNOR_)) return (a < 0 || b < 0) ? RTLIL::State::Sx : ((a ^ b) ? RTLIL::State::S0 : RTLIL::State::S1);
	if (c->type == ID($_MUX_)) {
		if (s == 0) return s0;
		if (s == 1) return s1;
		if (s0 == s1) return s0;
		return RTLIL::State::Sx;
	}
	return RTLIL::State::Sx;
}

std::vector<RTLIL::IdString> comb_gate_inputs(const RTLIL::Cell *c) {
	if (c->type == ID($_NOT_)) return {ID::A};
	if (c->type == ID($_MUX_)) return {ID::A, ID::B, ID::S};
	return {ID::A, ID::B};
}

// Extract zero-init bit attribute on wire bit if set
RTLIL::State get_bit_init(RTLIL::SigBit bit) {
	if (bit.wire == nullptr) return bit.data;
	auto it = bit.wire->attributes.find(ID::init);
	if (it != bit.wire->attributes.end()) {
		if (bit.offset < GetSize(it->second)) return it->second[bit.offset];
	}
	return RTLIL::State::S0;
}

void set_bit_init(RTLIL::Wire *w, int offset, RTLIL::State val) {
	RTLIL::Const init(RTLIL::State::S0, w->width);
	auto it = w->attributes.find(ID::init);
	if (it != w->attributes.end()) {
		for (int i = 0; i < std::min(w->width, GetSize(it->second)); ++i) init.set(i, it->second[i]);
	}
	if (offset >= 0 && offset < w->width) init.set(offset, val);
	w->attributes[ID::init] = init;
}

std::string strip_yosys_id(const std::string &id) {
	if (!id.empty() && id[0] == '\\') return id.substr(1);
	return id;
}

struct RtEdge {
	int u;
	int v;
	int w;                  // register count on edge u -> v
	RTLIL::IdString v_port; // input port on v (for comb gate)
	int init_val;           // 0 or 1 for single-register edge
	RTLIL::SigBit raw_src;  // raw PI/const bit when u == HOST (for exact fanout sharing)
};

double measure_critical_period(int N, const std::vector<double> &delay, const std::vector<RtEdge> &edges, const std::vector<int> &r) {
	// Longest path over edges with retimed weight w_r = w + r[v] - r[u] == 0 (never traverse PO->PI through HOST=0)
	std::vector<std::vector<int>> adj(N);
	std::vector<int> indeg(N, 0);
	std::vector<int> po_preds;
	for (const auto &e : edges) {
		int wr = e.w + r[e.v] - r[e.u];
		if (wr == 0) {
			if (e.v == 0) {
				po_preds.push_back(e.u);
			} else if (e.u != 0) {
				adj[e.u].push_back(e.v);
				indeg[e.v]++;
			}
		}
	}
	std::queue<int> q;
	std::vector<double> dist(N, 0.0);
	for (int i = 1; i < N; ++i) {
		if (indeg[i] == 0) {
			q.push(i);
			dist[i] = delay[i];
		}
	}
	double max_d = 0.0;
	int seen = 0;
	while (!q.empty()) {
		int u = q.front(); q.pop();
		++seen;
		max_d = std::max(max_d, dist[u]);
		for (int v : adj[u]) {
			dist[v] = std::max(dist[v], dist[u] + delay[v]);
			if (--indeg[v] == 0) q.push(v);
		}
	}
	if (seen < N - 1) return 1e18; // combinational cycle of weight 0
	for (int pu : po_preds) max_d = std::max(max_d, dist[pu]);
	return max_d;
}

int count_shared_ffs(const std::vector<RtEdge> &edges, const std::vector<int> &r, int N) {
	std::vector<int> max_v_wr(N, 0);
	std::map<RTLIL::SigBit, int> pi_max_wr;
	for (const auto &e : edges) {
		int wr = e.w + r[e.v] - r[e.u];
		if (wr <= 0) continue;
		if (e.u == 0) {
			int &cur = pi_max_wr[e.raw_src];
			cur = std::max(cur, wr);
		} else {
			max_v_wr[e.u] = std::max(max_v_wr[e.u], wr);
		}
	}
	int total = 0;
	for (int u = 1; u < N; ++u) total += max_v_wr[u];
	for (const auto &kv : pi_max_wr) total += kv.second;
	return total;
}

bool build_ls_constraints(int N, int host_idx, const std::vector<double> &delay,
                          const std::vector<RtEdge> &edges, const std::vector<bool> &allow_backward,
                          double target_T,
                          std::vector<std::pair<int, int>> &constraints,
                          std::vector<int> &cons_w) {
	const int INF_W = 1000000;
	std::vector<std::vector<std::pair<int, int>>> adj(N);
	for (const auto &e : edges) adj[e.u].push_back({e.v, e.w});

	constraints.clear();
	cons_w.clear();

	// Structural non-negativity: r[u] - r[v] <= w(u,v)
	for (const auto &e : edges) {
		constraints.push_back({e.u, e.v});
		cons_w.push_back(e.w);
	}
	// Exact-init constraint: if vertex v cannot accept backward register pullback, enforce r[v] <= 0
	for (int v = 0; v < N; ++v) {
		if (v != host_idx && !allow_backward[v]) {
			constraints.push_back({v, host_idx});
			cons_w.push_back(0);
		}
	}

	// Compute all-pairs (W, D) terminating at host_idx (PO)
	std::vector<int> min_w(N);
	std::vector<double> max_d(N);
	for (int src = 0; src < N; ++src) {
		if (delay[src] == 0.0 && src != host_idx) continue;
		std::fill(min_w.begin(), min_w.end(), INF_W);
		std::fill(max_d.begin(), max_d.end(), -1.0);
		using State = std::tuple<int, double, int>;
		std::priority_queue<State, std::vector<State>, std::greater<State>> pq;
		min_w[src] = 0;
		max_d[src] = delay[src];
		pq.push({0, -delay[src], src});
		while (!pq.empty()) {
			auto [w, neg_d, u] = pq.top(); pq.pop();
			double d = -neg_d;
			if (w > min_w[u] || (w == min_w[u] && d < max_d[u] - 1e-9)) continue;
			for (auto [v, ew] : adj[u]) {
				if (v == src && src == host_idx) {
					int nw = w + ew;
					double nd = d + delay[v];
					if (nw < min_w[v] || (nw == min_w[v] && nd > max_d[v] + 1e-9)) {
						min_w[v] = nw;
						max_d[v] = nd;
					}
					continue;
				}
				int nw = w + ew;
				double nd = d + delay[v];
				if (nw < min_w[v] || (nw == min_w[v] && nd > max_d[v] + 1e-9)) {
					min_w[v] = nw;
					max_d[v] = nd;
					if (v != host_idx) pq.push({nw, -nd, v});
				}
			}
		}
		for (int dst = 0; dst < N; ++dst) {
			if (dst == src && src == host_idx && min_w[dst] == 0 && max_d[dst] > target_T + 1e-9) {
				return false;
			}
			if (min_w[dst] < INF_W && max_d[dst] > target_T + 1e-9) {
				constraints.push_back({src, dst});
				cons_w.push_back(min_w[dst] - 1);
			}
		}
	}
	return true;
}

bool solve_leiserson_saxe_feas(int N, int host_idx, const std::vector<double> &delay,
                               const std::vector<RtEdge> &edges, const std::vector<bool> &allow_backward,
                               double target_T, std::vector<int> &r_out) {
	std::vector<std::pair<int, int>> constraints;
	std::vector<int> cons_w;
	if (!build_ls_constraints(N, host_idx, delay, edges, allow_backward, target_T, constraints, cons_w))
		return false;

	// Solve system of difference constraints r[u] - r[v] <= c using Bellman-Ford
	// Rewrite as edge v -> u of weight c so dist[u] <= dist[v] + c.
	std::vector<int> dist(N, 0);
	bool changed = false;
	for (int iter = 0; iter < N + 2; ++iter) {
		changed = false;
		for (size_t i = 0; i < constraints.size(); ++i) {
			int u = constraints[i].first;
			int v = constraints[i].second;
			int c = cons_w[i];
			if (dist[v] + c < dist[u]) {
				dist[u] = dist[v] + c;
				changed = true;
			}
		}
		if (!changed) break;
	}
	if (changed) return false; // negative cycle => infeasible target_T

	int shift = dist[host_idx];
	r_out.resize(N);
	for (int i = 0; i < N; ++i) r_out[i] = dist[i] - shift;
	return true;
}

// Dual min-cost flow (Successive Shortest Augmenting Path with Johnson potentials)
// solving exact fanout-shared Leiserson-Saxe minimum-register-area retiming:
//   min  sum_g (s_g - r_{u_g})
//   s.t. r[u] - r[v] <= c  (non-negativity, init legality, target clock period T)
//        r[v] - s_g  <= -w(e) for every edge e leaving source group g
//        r[u_g] - s_g <= 0
bool solve_leiserson_saxe_min_area(int N, int host_idx, const std::vector<double> &delay,
                                   const std::vector<RtEdge> &edges, const std::vector<bool> &allow_backward,
                                   double target_T, std::vector<int> &r_out) {
	std::vector<int> r_feas;
	if (!solve_leiserson_saxe_feas(N, host_idx, delay, edges, allow_backward, target_T, r_feas))
		return false;

	std::vector<std::pair<int, int>> constraints;
	std::vector<int> cons_w;
	if (!build_ls_constraints(N, host_idx, delay, edges, allow_backward, target_T, constraints, cons_w))
		return false;

	// Build fanout-sharing groups: one node s_u per comb vertex with fanout, and one s_pi per distinct PI bit
	int total_w = 0;
	std::vector<std::vector<int>> v_out(N);
	std::map<RTLIL::SigBit, std::vector<int>> pi_out;
	for (int i = 0; i < static_cast<int>(edges.size()); ++i) {
		total_w += std::max(0, edges[i].w);
		if (edges[i].u == host_idx) pi_out[edges[i].raw_src].push_back(i);
		else v_out[edges[i].u].push_back(i);
	}
	int bound_w = std::max(16, total_w + 4);

	struct FlowEdge {
		int to;
		int rev;
		int cap;   // -1 means infinite (primal difference constraint edge)
		int64_t cost;
	};
	int M = N;
	std::vector<int> group_u;
	std::vector<int> group_s;
	for (int u = 1; u < N; ++u) {
		if (!v_out[u].empty()) {
			group_u.push_back(u);
			group_s.push_back(M++);
		}
	}
	std::vector<RTLIL::SigBit> pi_keys;
	for (const auto &kv : pi_out) {
		if (!kv.second.empty()) {
			group_u.push_back(host_idx);
			group_s.push_back(M++);
			pi_keys.push_back(kv.first);
		}
	}

	std::vector<std::vector<FlowEdge>> g(M);
	auto add_edge = [&](int u, int v, int64_t c) {
		FlowEdge fwd{v, static_cast<int>(g[v].size()), -1, c};
		FlowEdge bwd{u, static_cast<int>(g[u].size()), 0, -c};
		g[u].push_back(fwd);
		g[v].push_back(bwd);
	};

	for (size_t i = 0; i < constraints.size(); ++i) {
		add_edge(constraints[i].first, constraints[i].second, cons_w[i]);
	}
	// Finite bounds for dead/unconstrained vertices to guarantee dual feasibility
	for (int v = 0; v < N; ++v) {
		if (v == host_idx) continue;
		add_edge(host_idx, v, bound_w);
		add_edge(v, host_idx, bound_w);
	}

	// Initial feasible primal x = (r_feas, s_feas) -> Johnson potentials pot = -x
	std::vector<int64_t> x_init(M, 0);
	for (int i = 0; i < N; ++i) x_init[i] = r_feas[i];

	size_t pi_idx = 0;
	for (size_t gi = 0; gi < group_s.size(); ++gi) {
		int u = group_u[gi];
		int s = group_s[gi];
		int64_t smax = x_init[u];
		// r[u] - s <= 0
		add_edge(u, s, 0);
		if (u != host_idx) {
			for (int ei : v_out[u]) {
				const auto &e = edges[ei];
				// r[v] - s <= -w(e)
				add_edge(e.v, s, -e.w);
				smax = std::max(smax, x_init[e.v] + e.w);
			}
		} else {
			const auto &eidxs = pi_out[pi_keys[pi_idx++]];
			for (int ei : eidxs) {
				const auto &e = edges[ei];
				add_edge(e.v, s, -e.w);
				smax = std::max(smax, x_init[e.v] + e.w);
			}
		}
		x_init[s] = smax;
	}

	std::vector<int64_t> pot(M, 0);
	for (int i = 0; i < M; ++i) pot[i] = -x_init[i];

	// Node balances: supply = +1 at u_g, demand = -1 at s_g
	std::vector<int> bal(M, 0);
	for (size_t gi = 0; gi < group_s.size(); ++gi) {
		bal[group_u[gi]] += 1;
		bal[group_s[gi]] -= 1;
	}

	const int64_t INF_C = (int64_t)1e15;
	std::vector<int64_t> dist(M);
	std::vector<int> pv_node(M), pv_edge(M);
	const int MAX_AUG = std::max(512, M * 8);
	int aug_steps = 0;
	bool ok = true;

	while (aug_steps++ < MAX_AUG) {
		// Multi-source Dijkstra from all supply nodes (bal[i] > 0) to nearest sink (bal[j] < 0)
		std::fill(dist.begin(), dist.end(), INF_C);
		std::fill(pv_node.begin(), pv_node.end(), -1);
		std::fill(pv_edge.begin(), pv_edge.end(), -1);
		using PQ = std::pair<int64_t, int>;
		std::priority_queue<PQ, std::vector<PQ>, std::greater<PQ>> pq;
		bool any_supply = false;
		for (int i = 0; i < M; ++i) {
			if (bal[i] > 0) {
				any_supply = true;
				dist[i] = 0;
				pq.push({0, i});
			}
		}
		if (!any_supply) break;

		int sink = -1;
		int64_t sink_d = 0;
		while (!pq.empty()) {
			auto [d, u] = pq.top(); pq.pop();
			if (d != dist[u]) continue;
			if (bal[u] < 0) {
				sink = u;
				sink_d = d;
				break;
			}
			for (int ei = 0; ei < static_cast<int>(g[u].size()); ++ei) {
				const auto &fe = g[u][ei];
				if (fe.cap == 0) continue;
				int64_t rc = fe.cost + pot[u] - pot[fe.to];
				if (rc < 0) rc = 0; // guard floating/rounding noise (exact integers stay >= 0)
				if (d + rc < dist[fe.to]) {
					dist[fe.to] = d + rc;
					pv_node[fe.to] = u;
					pv_edge[fe.to] = ei;
					pq.push({dist[fe.to], fe.to});
				}
			}
		}
		if (sink < 0) { ok = false; break; }

		for (int i = 0; i < M; ++i) {
			pot[i] += (dist[i] < sink_d ? dist[i] : sink_d);
		}

		// Find bottleneck flow along augmenting path
		int cur = sink;
		int delta = -bal[sink];
		int src = sink;
		while (pv_node[cur] != -1) {
			int u = pv_node[cur];
			const auto &fe = g[u][pv_edge[cur]];
			if (fe.cap > 0) delta = std::min(delta, fe.cap);
			cur = u;
			src = u;
		}
		delta = std::min(delta, bal[src]);
		if (delta <= 0) { ok = false; break; }

		cur = sink;
		while (pv_node[cur] != -1) {
			int u = pv_node[cur];
			auto &fe = g[u][pv_edge[cur]];
			if (fe.cap > 0) fe.cap -= delta;
			g[cur][fe.rev].cap += delta;
			cur = u;
		}
		bal[src] -= delta;
		bal[sink] += delta;
	}

	if (!ok) {
		r_out = r_feas;
		return true;
	}

	std::vector<int> r_opt(N, 0);
	int64_t shift = -pot[host_idx];
	for (int i = 0; i < N; ++i) r_opt[i] = static_cast<int>((-pot[i]) - shift);

	// Verify exact constraint satisfaction & pick strictly better fanout-shared register count
	bool valid = true;
	for (size_t i = 0; i < constraints.size(); ++i) {
		if (r_opt[constraints[i].first] - r_opt[constraints[i].second] > cons_w[i]) {
			valid = false;
			break;
		}
	}
	if (valid && measure_critical_period(N, delay, edges, r_opt) <= target_T + 1e-6) {
		int ff_opt = count_shared_ffs(edges, r_opt, N);
		int ff_feas = count_shared_ffs(edges, r_feas, N);
		r_out = (ff_opt <= ff_feas) ? r_opt : r_feas;
	} else {
		r_out = r_feas;
	}
	return true;
}

struct PhoenixRetimePass : public Pass {
	PhoenixRetimePass() : Pass("phoenix_retime", "Leiserson-Saxe Bellman-Ford / min-area retiming and glitch-free ICG extraction") {}

	void help() override {
		log("\n");
		log("    phoenix_retime [options]\n");
		log("\n");
		log("Perform certified Leiserson-Saxe Bellman-Ford / dual min-cost-flow min-area\n");
		log("retiming on single-clock posedge flip-flops (including $_DFFE_PP_ / $dffe /\n");
		log("$sdffe enable-aware retiming via feedback-MUX unfolding/refolding) and\n");
		log("optional glitch-free negative-latch + AND ICG extraction.\n");
		log("\n");
		log("    -target_period_ps <T>\n");
		log("        Target clock period in ps (0 = binary-search minimum feasible period).\n");
		log("    -min_area\n");
		log("        Minimize fanout-shared register count subject to target clock period\n");
		log("        via exact dual min-cost flow (Successive Shortest Augmenting Path).\n");
		log("    -witness_json <file>\n");
		log("        Emit sequential latch_shift_witness invariants for SEC.\n");
		log("    -icg\n");
		log("        Extract glitch-free negative-latch + AND ICG cells for feedback-mux FFs.\n");
		log("    -icg_sim_safe\n");
		log("        Annotate extracted ICG logic with (* phoenix_icg_cell *) attributes.\n");
		log("    -report_json <file>\n");
		log("        Write structured JSON telemetry report.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_RETIME pass (Leiserson-Saxe + min-area + enable + ICG).\n");

		double target_period_ps = 0.0;
		bool min_area = false;
		bool do_icg = false;
		bool icg_sim_safe = false;
		std::string report_json;
		std::string witness_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-target_period_ps" && argidx + 1 < args.size()) {
				target_period_ps = std::atof(args[++argidx].c_str());
				continue;
			}
			if (args[argidx] == "-min_area") {
				min_area = true;
				continue;
			}
			if (args[argidx] == "-witness_json" && argidx + 1 < args.size()) {
				witness_json = args[++argidx];
				continue;
			}
			if (args[argidx] == "-icg") {
				do_icg = true;
				continue;
			}
			if (args[argidx] == "-icg_sim_safe") {
				icg_sim_safe = true;
				do_icg = true;
				continue;
			}
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) {
				report_json = args[++argidx];
				continue;
			}
			break;
		}
		extra_args(args, argidx, design);

		double period_before = 0.0;
		double period_after = 0.0;
		int ffs_before = 0;
		int ffs_after = 0;
		int ffs_moved = 0;
		int icgs_inserted = 0;
		bool feasible = true;
		std::string mode_report = do_icg ? (min_area ? "retime+min_area+icg" : "retime+icg")
		                                 : (min_area ? "retime+min_area" : "retime");

		struct WitnessEntry {
			std::string module;
			int vertex;
			std::string cell;
			int r_shift;
			int init_val;
		};
		struct WitnessEdge {
			std::string module;
			int u;
			int v;
			int w_before;
			int w_after;
		};
		std::vector<WitnessEntry> witness_entries;
		std::vector<WitnessEdge> witness_edges;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;

			// Step A: Optional ICG extraction on feedback-mux $dff / $_DFF_P_ / $dffe / $_DFFE_PP_
			if (do_icg) {
				SigMap sigmap(mod);
				dict<RTLIL::SigBit, RTLIL::Cell*> mux_by_y;
				std::vector<RTLIL::Cell*> cand_ffs;
				for (auto *c : mod->cells()) {
					if (c->type == ID($mux) || c->type == ID($_MUX_)) {
						for (auto b : sigmap(c->getPort(ID::Y))) mux_by_y[b] = c;
					} else if (c->type == ID($dff) || c->type == ID($_DFF_P_) || c->type == ID($dffe) || c->type == ID($_DFFE_PP_)) {
						cand_ffs.push_back(c);
					}
				}

				struct IcgKey {
					RTLIL::SigBit clk;
					RTLIL::SigBit en;
					bool en_neg;
					bool operator<(const IcgKey &o) const {
						if (clk != o.clk) return clk < o.clk;
						if (en != o.en) return en < o.en;
						return en_neg < o.en_neg;
					}
				};
				std::map<IcgKey, RTLIL::Wire*> gclk_cache;
				auto get_gclk = [&](RTLIL::SigBit clk, RTLIL::SigBit en, bool en_neg) -> RTLIL::SigBit {
					IcgKey k{clk, en, en_neg};
					auto it = gclk_cache.find(k);
					if (it != gclk_cache.end()) return RTLIL::SigBit(it->second);
					RTLIL::SigBit en_act = en_neg ? mk_not(mod, en) : en;
					RTLIL::Wire *en_lat = mod->addWire(NEW_ID, 1);
					RTLIL::Cell *lat = mod->addCell(NEW_ID, ID($_DLATCH_N_));
					lat->setPort(ID::E, clk);
					lat->setPort(ID::D, en_act);
					lat->setPort(ID::Q, en_lat);
					RTLIL::Wire *gclk = mod->addWire(NEW_ID, 1);
					RTLIL::Cell *andg = mod->addCell(NEW_ID, ID($_AND_));
					andg->setPort(ID::A, clk);
					andg->setPort(ID::B, en_lat);
					andg->setPort(ID::Y, gclk);
					if (icg_sim_safe) {
						auto icg_attr = mod->twines().add("\\phoenix_icg_cell");
						import_attribute(lat, icg_attr, RTLIL::Const(1));
						import_attribute(andg, icg_attr, RTLIL::Const(1));
					}
					gclk_cache[k] = gclk;
					++icgs_inserted;
					return RTLIL::SigBit(gclk);
				};

				for (auto *ff : cand_ffs) {
					if (ff->type == ID($dffe) || ff->type == ID($_DFFE_PP_)) {
						bool clk_pol = (ff->type == ID($_DFFE_PP_)) ? true : ff->getParam(ID::CLK_POLARITY).as_bool();
						bool en_pol = (ff->type == ID($_DFFE_PP_)) ? true : ff->getParam(ID::EN_POLARITY).as_bool();
						if (!clk_pol) continue;
						RTLIL::SigBit clk = sigmap(ff->getPort(ID::C))[0];
						RTLIL::SigBit en = sigmap(ff->getPort(ID::E))[0];
						RTLIL::SigBit gclk = get_gclk(clk, en, !en_pol);
						if (ff->type == ID($_DFFE_PP_)) {
							RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFF_P_));
							nf->setPort(ID::C, gclk);
							nf->setPort(ID::D, ff->getPort(ID::D));
							nf->setPort(ID::Q, ff->getPort(ID::Q));
						} else {
							RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($dff));
							nf->setParam(ID::WIDTH, ff->getParam(ID::WIDTH));
							nf->setParam(ID::CLK_POLARITY, RTLIL::Const(1, 1));
							nf->setPort(ID::CLK, gclk);
							nf->setPort(ID::D, ff->getPort(ID::D));
							nf->setPort(ID::Q, ff->getPort(ID::Q));
						}
						mod->remove(ff);
						continue;
					}

					bool is_gate_ff = (ff->type == ID($_DFF_P_));
					if (!is_gate_ff && !ff->getParam(ID::CLK_POLARITY).as_bool()) continue;
					RTLIL::SigSpec dsig = sigmap(ff->getPort(ID::D));
					RTLIL::SigSpec qsig = sigmap(ff->getPort(ID::Q));
					if (GetSize(dsig) == 0 || GetSize(dsig) != GetSize(qsig)) continue;
					auto mit = mux_by_y.find(dsig[0]);
					if (mit == mux_by_y.end()) continue;
					RTLIL::Cell *mx = mit->second;
					if (sigmap(mx->getPort(ID::Y)) != dsig) continue;
					RTLIL::SigSpec ma = sigmap(mx->getPort(ID::A));
					RTLIL::SigSpec mb = sigmap(mx->getPort(ID::B));
					RTLIL::SigSpec ms = sigmap(mx->getPort(ID::S));
					if (GetSize(ms) != 1) continue;
					bool en_neg = false;
					RTLIL::SigSpec new_d;
					if (ma == qsig) {
						new_d = mb;
						en_neg = false;
					} else if (mb == qsig) {
						new_d = ma;
						en_neg = true;
					} else {
						continue;
					}
					RTLIL::SigBit clk = sigmap(ff->getPort(is_gate_ff ? ID::C : ID::CLK))[0];
					RTLIL::SigBit gclk = get_gclk(clk, ms[0], en_neg);
					ff->setPort(is_gate_ff ? ID::C : ID::CLK, gclk);
					ff->setPort(ID::D, new_d);
				}
			}

			// Step B: Leiserson-Saxe retiming (supports plain $_DFF_P_/$dff AND enable-aware $_DFFE_PP_/$dffe/$sdffe)
			SigMap sigmap(mod);
			std::vector<RTLIL::Cell*> orig_ffs;
			pool<RTLIL::SigBit> clks;
			pool<std::pair<RTLIL::SigBit, bool>> ens;
			int plain_ff_cnt = 0;
			int en_ff_cnt = 0;
			int sdffe_cnt = 0;
			bool has_unsupported_seq = false;

			for (auto *c : mod->cells()) {
				if (c->type == ID($_DFF_P_)) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::C))[0]);
					++plain_ff_cnt;
				} else if (c->type == ID($dff) && c->getParam(ID::CLK_POLARITY).as_bool()) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::CLK))[0]);
					++plain_ff_cnt;
				} else if (c->type == ID($_DFFE_PP_)) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::C))[0]);
					ens.insert({sigmap(c->getPort(ID::E))[0], true});
					++en_ff_cnt;
				} else if (c->type == ID($dffe) && c->getParam(ID::CLK_POLARITY).as_bool()) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::CLK))[0]);
					ens.insert({sigmap(c->getPort(ID::EN))[0], c->getParam(ID::EN_POLARITY).as_bool()});
					++en_ff_cnt;
				} else if (c->type == ID($sdffe) && c->getParam(ID::CLK_POLARITY).as_bool()) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::CLK))[0]);
					ens.insert({sigmap(c->getPort(ID::EN))[0], c->getParam(ID::EN_POLARITY).as_bool()});
					++sdffe_cnt;
				} else if (is_ff_cell(c)) {
					has_unsupported_seq = true;
				}
			}

			if (orig_ffs.empty() || clks.size() != 1 || has_unsupported_seq) {
				ffs_before += static_cast<int>(orig_ffs.size());
				ffs_after += static_cast<int>(orig_ffs.size());
				continue;
			}
			RTLIL::SigBit main_clk = *clks.begin();

			// Uniform global enable domain: all FFs share exactly one (clk, en, en_pol) with no $sdffe
			bool uniform_enable = (plain_ff_cnt == 0 && sdffe_cnt == 0 && en_ff_cnt > 0 && ens.size() == 1);
			RTLIL::SigBit shared_en = RTLIL::S1;
			bool shared_en_pol = true;
			bool unfolded_mixed_en = false;

			if (uniform_enable) {
				shared_en = ens.begin()->first;
				shared_en_pol = ens.begin()->second;
			} else if (en_ff_cnt > 0 || sdffe_cnt > 0) {
				// Explicit feedback-MUX unfolding for mixed-enable / $sdffe modules
				std::vector<RTLIL::Cell*> to_unfold;
				for (auto *c : orig_ffs) {
					if (c->type == ID($_DFFE_PP_) || c->type == ID($dffe) || c->type == ID($sdffe))
						to_unfold.push_back(c);
				}
				orig_ffs.clear();
				for (auto *c : mod->cells()) {
					if (c->type == ID($_DFF_P_) || c->type == ID($dff)) orig_ffs.push_back(c);
				}
				for (auto *ff : to_unfold) {
					bool is_gate = (ff->type == ID($_DFFE_PP_));
					bool is_sdffe = (ff->type == ID($sdffe));
					RTLIL::SigSpec ds = sigmap(ff->getPort(ID::D));
					RTLIL::SigSpec qs = sigmap(ff->getPort(ID::Q));
					RTLIL::SigBit clk_b = sigmap(ff->getPort(is_gate ? ID::C : ID::CLK))[0];
					RTLIL::SigBit en_b = sigmap(ff->getPort(is_gate ? ID::E : ID::EN))[0];
					bool en_pol = is_gate ? true : ff->getParam(ID::EN_POLARITY).as_bool();
					RTLIL::SigBit en_act = en_pol ? en_b : mk_not(mod, en_b);
					RTLIL::SigBit srst_act = RTLIL::S0;
					RTLIL::Const srst_val;
					if (is_sdffe) {
						RTLIL::SigBit sr_b = sigmap(ff->getPort(ID::SRST))[0];
						bool sr_pol = ff->getParam(ID::SRST_POLARITY).as_bool();
						srst_act = sr_pol ? sr_b : mk_not(mod, sr_b);
						srst_val = ff->getParam(ID::SRST_VALUE);
					}
					for (int i = 0; i < GetSize(qs); ++i) {
						RTLIL::Wire *fb_y = mod->addWire(NEW_ID, 1);
						RTLIL::Cell *fb_mx = mod->addCell(NEW_ID, ID($_MUX_));
						fb_mx->setPort(ID::A, qs[i]);
						fb_mx->setPort(ID::B, ds[i]);
						fb_mx->setPort(ID::S, en_act);
						fb_mx->setPort(ID::Y, fb_y);
						RTLIL::SigBit next_d = RTLIL::SigBit(fb_y);
						if (is_sdffe) {
							RTLIL::State sv = (i < GetSize(srst_val)) ? srst_val[i] : RTLIL::State::S0;
							RTLIL::Wire *sr_y = mod->addWire(NEW_ID, 1);
							RTLIL::Cell *sr_mx = mod->addCell(NEW_ID, ID($_MUX_));
							sr_mx->setPort(ID::A, next_d);
							sr_mx->setPort(ID::B, sv == RTLIL::State::S1 ? RTLIL::S1 : RTLIL::S0);
							sr_mx->setPort(ID::S, srst_act);
							sr_mx->setPort(ID::Y, sr_y);
							next_d = RTLIL::SigBit(sr_y);
						}
						RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFF_P_));
						nf->setPort(ID::C, clk_b);
						nf->setPort(ID::D, next_d);
						nf->setPort(ID::Q, qs[i]);
						orig_ffs.push_back(nf);
					}
					mod->remove(ff);
				}
				unfolded_mixed_en = true;
				sigmap.set(mod);
			}

			// Helper: refold any $_DFF_P_ driven by an explicit self-feedback $_MUX_ back into $_DFFE_PP_
			auto refold_en_ffs = [&]() {
				if (!unfolded_mixed_en) return;
				SigMap sm(mod);
				dict<RTLIL::SigBit, RTLIL::Cell*> mux_drv;
				dict<RTLIL::SigBit, int> bit_uses;
				std::vector<RTLIL::Cell*> dffs;
				for (auto *c : mod->cells()) {
					if (c->type == ID($_MUX_)) {
						mux_drv[sm(c->getPort(ID::Y))[0]] = c;
					} else if (c->type == ID($_DFF_P_)) {
						dffs.push_back(c);
					}
					for (const auto &conn : c->connections()) {
						if (c->input(conn.first)) {
							for (auto b : sm(conn.second)) bit_uses[b]++;
						}
					}
				}
				pool<RTLIL::Cell*> rm_cells;
				for (auto *ff : dffs) {
					RTLIL::SigBit db = sm(ff->getPort(ID::D))[0];
					RTLIL::SigBit qb = sm(ff->getPort(ID::Q))[0];
					auto it = mux_drv.find(db);
					if (it == mux_drv.end() || rm_cells.count(it->second)) continue;
					RTLIL::Cell *mx = it->second;
					if (bit_uses.at(db, 0) != 1) continue;
					RTLIL::SigBit ma = sm(mx->getPort(ID::A))[0];
					RTLIL::SigBit mb = sm(mx->getPort(ID::B))[0];
					RTLIL::SigBit ms = sm(mx->getPort(ID::S))[0];
					RTLIL::SigBit new_d;
					RTLIL::SigBit en_sig = ms;
					if (ma == qb) {
						new_d = mb;
					} else if (mb == qb) {
						new_d = ma;
						en_sig = mk_not(mod, ms);
					} else {
						continue;
					}
					RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFFE_PP_));
					nf->setPort(ID::C, ff->getPort(ID::C));
					nf->setPort(ID::E, en_sig);
					nf->setPort(ID::D, new_d);
					nf->setPort(ID::Q, ff->getPort(ID::Q));
					rm_cells.insert(ff);
					rm_cells.insert(mx);
				}
				for (auto *rc : rm_cells) mod->remove(rc);
			};

			// Only retime when combinational cells are gate-level ($_AND_, $_OR_, etc.)
			std::vector<RTLIL::Cell*> comb_cells;
			bool has_non_gate_comb = false;
			for (auto *c : mod->cells()) {
				if (c->type == ID($_DFF_P_) || c->type == ID($dff) ||
				    c->type == ID($_DFFE_PP_) || c->type == ID($dffe)) continue;
				if (is_retimable_comb_gate(c)) comb_cells.push_back(c);
				else has_non_gate_comb = true;
			}
			if (comb_cells.empty() || has_non_gate_comb) {
				ffs_before += static_cast<int>(orig_ffs.size());
				ffs_after += static_cast<int>(orig_ffs.size());
				refold_en_ffs();
				continue;
			}

			// Split multi-bit $dff/$dffe into 1-bit entries conceptually
			struct FfEntry {
				RTLIL::SigBit d;
				RTLIL::SigBit q;
				RTLIL::State init;
			};
			std::vector<FfEntry> ff_bits;
			dict<RTLIL::SigBit, FfEntry> ff_by_q;
			for (auto *c : orig_ffs) {
				RTLIL::SigSpec ds = sigmap(c->getPort(ID::D));
				RTLIL::SigSpec qs = sigmap(c->getPort(ID::Q));
				for (int i = 0; i < GetSize(qs); ++i) {
					RTLIL::State iv = get_bit_init(qs[i]);
					FfEntry e{ds[i], qs[i], iv};
					ff_bits.push_back(e);
					ff_by_q[qs[i]] = e;
				}
			}
			ffs_before += static_cast<int>(ff_bits.size());

			// Build vertex list: vertex 0 = HOST (all PIs & POs), vertices 1..K = comb_cells
			int N = 1 + static_cast<int>(comb_cells.size());
			const int HOST = 0;
			std::vector<double> delay(N, 0.0);
			dict<RTLIL::SigBit, int> comb_driver_v;
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				delay[v] = comb_cell_delay_ps(comb_cells[i]);
				comb_driver_v[sigmap(comb_cells[i]->getPort(ID::Y))[0]] = v;
			}

			auto trace_bit = [&](RTLIL::SigBit b) -> std::tuple<int, int, int, RTLIL::SigBit> {
				b = sigmap(b);
				int w = 0;
				int last_init = 0;
				pool<RTLIL::SigBit> visited;
				while (ff_by_q.count(b)) {
					if (visited.count(b)) break;
					visited.insert(b);
					const auto &fe = ff_by_q.at(b);
					w += 1;
					last_init = (fe.init == RTLIL::State::S1) ? 1 : 0;
					b = sigmap(fe.d);
				}
				if (comb_driver_v.count(b)) {
					return {comb_driver_v.at(b), w, last_init, b};
				}
				return {HOST, w, last_init, b};
			};

			// Construct graph edges
			std::vector<RtEdge> edges;
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				for (auto pin : comb_gate_inputs(comb_cells[i])) {
					RTLIL::SigBit in_b = sigmap(comb_cells[i]->getPort(pin))[0];
					auto [u, w, init_v, raw_b] = trace_bit(in_b);
					edges.push_back({u, v, w, pin, init_v, raw_b});
				}
			}
			std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> po_bits;
			for (auto *w : mod->wires()) {
				if (w->port_output) {
					RTLIL::SigSpec ws(w);
					for (int i = 0; i < GetSize(ws); ++i) {
						if (sigmap(ws[i]) == main_clk) continue;
						auto [u, wt, init_v, raw_b] = trace_bit(ws[i]);
						if (u != HOST || wt > 0) {
							edges.push_back({u, HOST, wt, RTLIL::IdString(), init_v, raw_b});
							po_bits.push_back({ws[i], sigmap(ws[i])});
						}
					}
				}
			}

			std::vector<int> r_zero(N, 0);
			double p_before = measure_critical_period(N, delay, edges, r_zero);
			period_before = std::max(period_before, p_before);

			std::vector<bool> allow_backward(N, false);
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				std::vector<RTLIL::State> zeros(comb_gate_inputs(comb_cells[i]).size(), RTLIL::State::S0);
				if (eval_comb_gate_init(comb_cells[i], zeros) == RTLIL::State::S0) {
					allow_backward[v] = true;
				}
			}
			bool all_zero_init = true;
			for (const auto &fe : ff_bits) {
				if (fe.init == RTLIL::State::S1) { all_zero_init = false; break; }
			}
			if (!all_zero_init) std::fill(allow_backward.begin(), allow_backward.end(), false);

			std::vector<int> r_best = r_zero;
			double p_best = p_before;
			double solve_T = target_period_ps;

			if (target_period_ps > 0.0) {
				std::vector<int> r_try;
				bool ok = min_area
				    ? solve_leiserson_saxe_min_area(N, HOST, delay, edges, allow_backward, target_period_ps, r_try)
				    : solve_leiserson_saxe_feas(N, HOST, delay, edges, allow_backward, target_period_ps, r_try);
				if (ok) {
					double pt = measure_critical_period(N, delay, edges, r_try);
					if (pt <= target_period_ps + 1e-6) {
						r_best = r_try;
						p_best = pt;
					} else {
						feasible = false;
					}
				} else {
					feasible = false;
				}
			} else {
				// Binary search minimum feasible period
				double lo = 1.0, hi = p_before;
				for (int it = 0; it < 18 && hi - lo > 0.5; ++it) {
					double mid = 0.5 * (lo + hi);
					std::vector<int> r_try;
					if (solve_leiserson_saxe_feas(N, HOST, delay, edges, allow_backward, mid, r_try)) {
						double pt = measure_critical_period(N, delay, edges, r_try);
						if (pt < p_best - 1e-6) {
							p_best = pt;
							r_best = r_try;
						}
						hi = mid;
					} else {
						lo = mid;
					}
				}
				solve_T = p_best;
				if (min_area && solve_T > 0.0 && solve_T < 1e17) {
					std::vector<int> r_ma;
					if (solve_leiserson_saxe_min_area(N, HOST, delay, edges, allow_backward, solve_T, r_ma)) {
						double pt = measure_critical_period(N, delay, edges, r_ma);
						if (pt <= solve_T + 1e-6) {
							r_best = r_ma;
							p_best = pt;
						}
					}
				}
			}

			period_after = std::max(period_after, p_best);

			// Emit witness entries even if no shift occurred
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				if (r_best[v] != 0) {
					witness_entries.push_back({strip_yosys_id(mod->name.str()), v, strip_yosys_id(comb_cells[i]->name.str()), r_best[v], 0});
				}
			}
			for (const auto &e : edges) {
				int wr = e.w + r_best[e.v] - r_best[e.u];
				if (wr != e.w) {
					witness_edges.push_back({strip_yosys_id(mod->name.str()), e.u, e.v, e.w, wr});
				}
			}

			bool any_nonzero = false;
			for (int v = 1; v < N; ++v) if (r_best[v] != 0) any_nonzero = true;
			if (!any_nonzero) {
				ffs_after += static_cast<int>(ff_bits.size());
				refold_en_ffs();
				continue;
			}

			bool safe_rewrite = true;
			if (!all_zero_init) {
				for (const auto &e : edges) {
					int wr = e.w + r_best[e.v] - r_best[e.u];
					if (wr > 1) { safe_rewrite = false; break; }
				}
				for (const auto &e : edges) {
					if (e.u == HOST && e.w > 1) safe_rewrite = false;
				}
			}
			if (!safe_rewrite) {
				ffs_after += static_cast<int>(ff_bits.size());
				refold_en_ffs();
				continue;
			}

			// Compute initial value at each gate output assuming previous FF outputs start at 0
			std::vector<RTLIL::State> node_init(N, RTLIL::State::S0);
			std::vector<std::vector<int>> z_adj(N);
			std::vector<int> z_indeg(N, 0);
			for (const auto &e : edges) {
				if (e.w == 0) {
					z_adj[e.u].push_back(e.v);
					z_indeg[e.v]++;
				}
			}
			std::queue<int> zq;
			for (int i = 0; i < N; ++i) if (z_indeg[i] == 0) zq.push(i);
			while (!zq.empty()) {
				int u = zq.front(); zq.pop();
				if (u >= 1) {
					RTLIL::Cell *cc = comb_cells[u - 1];
					std::vector<RTLIL::State> ivs;
					for (auto pin : comb_gate_inputs(cc)) {
						RTLIL::SigBit in_b = sigmap(cc->getPort(pin))[0];
						auto [src, w, iv, rb] = trace_bit(in_b);
						ivs.push_back(w > 0 ? (iv ? RTLIL::State::S1 : RTLIL::State::S0) : node_init[src]);
					}
					node_init[u] = eval_comb_gate_init(cc, ivs);
				}
				for (int v : z_adj[u]) if (--z_indeg[v] == 0) zq.push(v);
			}

			// Update witness init_val now that node_init is computed
			for (auto &we : witness_entries) {
				if (we.module == strip_yosys_id(mod->name.str()) && we.vertex >= 1 && we.vertex < N) {
					we.init_val = (node_init[we.vertex] == RTLIL::State::S1) ? 1 : 0;
				}
			}

			std::vector<RTLIL::Wire*> new_comb_y(N, nullptr);
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				new_comb_y[v] = mod->addWire(NEW_ID, 1);
				comb_cells[i]->setPort(ID::Y, new_comb_y[v]);
			}

			auto resolve_raw_bit = [&](RTLIL::SigBit b) -> RTLIL::SigBit {
				b = sigmap(b);
				pool<RTLIL::SigBit> visited;
				while (ff_by_q.count(b)) {
					if (visited.count(b)) break;
					visited.insert(b);
					b = sigmap(ff_by_q.at(b).d);
				}
				if (comb_driver_v.count(b)) {
					return RTLIL::SigBit(new_comb_y[comb_driver_v.at(b)]);
				}
				return b;
			};

			struct CombInRec { int v; RTLIL::IdString pin; int u; int wr; RTLIL::SigBit raw; RTLIL::State init_s; };
			std::vector<CombInRec> comb_in_recs;
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				for (auto pin : comb_gate_inputs(comb_cells[i])) {
					RTLIL::SigBit orig_b = sigmap(comb_cells[i]->getPort(pin))[0];
					auto [u, w, init_v, rb] = trace_bit(orig_b);
					int wr = w + r_best[v] - r_best[u];
					RTLIL::SigBit raw = resolve_raw_bit(orig_b);
					RTLIL::State init_s = (r_best[u] < 0 && u >= 1) ? node_init[u] : RTLIL::State::S0;
					comb_in_recs.push_back({v, pin, u, wr, raw, init_s});
				}
			}

			struct PoRec { RTLIL::SigBit po_sig; int u; int wr; RTLIL::SigBit raw; RTLIL::State init_s; };
			std::vector<PoRec> po_recs;
			for (const auto &pb : po_bits) {
				auto [u, w, init_v, rb] = trace_bit(pb.second);
				int wr = w + r_best[HOST] - r_best[u];
				RTLIL::SigBit raw = resolve_raw_bit(pb.second);
				RTLIL::State init_s = (r_best[u] < 0 && u >= 1) ? node_init[u] : RTLIL::State::S0;
				po_recs.push_back({pb.first, u, wr, raw, init_s});
			}

			for (auto *ff : orig_ffs) mod->remove(ff);

			RTLIL::SigBit en_pos = shared_en;
			if (uniform_enable && !shared_en_pol) {
				en_pos = mk_not(mod, shared_en);
			}

			dict<std::pair<RTLIL::SigBit, int>, RTLIL::SigBit> chain_cache;
			int new_ff_count = 0;
			auto get_delayed = [&](RTLIL::SigBit raw, int wr, RTLIL::State init_s) -> RTLIL::SigBit {
				RTLIL::SigBit cur = raw;
				for (int step = 1; step <= wr; ++step) {
					auto key = std::make_pair(raw, step);
					if (chain_cache.count(key)) {
						cur = chain_cache.at(key);
					} else {
						RTLIL::Wire *qw = mod->addWire(NEW_ID, 1);
						set_bit_init(qw, 0, init_s);
						if (uniform_enable) {
							RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFFE_PP_));
							nf->setPort(ID::C, main_clk);
							nf->setPort(ID::E, en_pos);
							nf->setPort(ID::D, cur);
							nf->setPort(ID::Q, qw);
						} else {
							RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFF_P_));
							nf->setPort(ID::C, main_clk);
							nf->setPort(ID::D, cur);
							nf->setPort(ID::Q, qw);
						}
						cur = RTLIL::SigBit(qw);
						chain_cache[key] = cur;
						++new_ff_count;
					}
				}
				return cur;
			};

			for (const auto &rec : comb_in_recs) {
				RTLIL::SigBit src = get_delayed(rec.raw, rec.wr, rec.init_s);
				comb_cells[rec.v - 1]->setPort(rec.pin, src);
			}
			for (const auto &rec : po_recs) {
				RTLIL::SigBit src = get_delayed(rec.raw, rec.wr, rec.init_s);
				mod->connect(rec.po_sig, src);
			}

			refold_en_ffs();

			for (int v = 1; v < N; ++v) if (r_best[v] != 0) ++ffs_moved;
			ffs_after += new_ff_count;

			auto &mon = get_or_install_monitor(design);
			mon.bump_module(mod);
		}

		log("phoenix_retime [%s]: period %.1f -> %.1f ps, ffs %d -> %d, moved=%d, icgs=%d, feasible=%s\n",
		    mode_report.c_str(), period_before, period_after, ffs_before, ffs_after, ffs_moved, icgs_inserted,
		    feasible ? "true" : "false");

		if (!witness_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.retime_witness.v1\",\n"
			    << "  \"min_area\": " << (min_area ? "true" : "false") << ",\n"
			    << "  \"feasible\": " << (feasible ? "true" : "false") << ",\n"
			    << "  \"period_before_ps\": " << period_before << ",\n"
			    << "  \"period_after_ps\": " << period_after << ",\n"
			    << "  \"ffs_before\": " << ffs_before << ",\n"
			    << "  \"ffs_after\": " << ffs_after << ",\n"
			    << "  \"latch_shift_witness\": [";
			for (size_t i = 0; i < witness_entries.size(); ++i) {
				const auto &we = witness_entries[i];
				if (i) oss << ",";
				oss << "\n    {\"module\": \"" << json_escape(we.module)
				    << "\", \"vertex\": " << we.vertex
				    << ", \"cell\": \"" << json_escape(we.cell)
				    << "\", \"r_shift\": " << we.r_shift
				    << ", \"init_val\": " << we.init_val << "}";
			}
			if (!witness_entries.empty()) oss << "\n  ";
			oss << "],\n  \"edge_weights\": [";
			for (size_t i = 0; i < witness_edges.size(); ++i) {
				const auto &ed = witness_edges[i];
				if (i) oss << ",";
				oss << "\n    {\"module\": \"" << json_escape(ed.module)
				    << "\", \"u\": " << ed.u << ", \"v\": " << ed.v
				    << ", \"w_before\": " << ed.w_before
				    << ", \"w_after\": " << ed.w_after << "}";
			}
			if (!witness_edges.empty()) oss << "\n  ";
			oss << "]\n}\n";
			std::ofstream ofs(witness_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_retime: cannot write witness '%s'.\n", witness_json.c_str());
			ofs << oss.str();
		}

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.retime.v1\",\n"
			    << "  \"mode\": \"" << mode_report << "\",\n"
			    << "  \"min_area\": " << (min_area ? "true" : "false") << ",\n"
			    << "  \"feasible\": " << (feasible ? "true" : "false") << ",\n"
			    << "  \"period_before_ps\": " << period_before << ",\n"
			    << "  \"period_after_ps\": " << period_after << ",\n"
			    << "  \"ffs_before\": " << ffs_before << ",\n"
			    << "  \"ffs_after\": " << ffs_after << ",\n"
			    << "  \"nodes_retimed\": " << ffs_moved << ",\n"
			    << "  \"icgs_inserted\": " << icgs_inserted << "\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_retime: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixRetimePass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
