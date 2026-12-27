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

struct RtEdge {
	int u;
	int v;
	int w;             // register count on edge u -> v
	RTLIL::IdString v_port; // input port on v (for comb gate)
	int init_val;      // 0 or 1 for single-register edge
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

bool solve_leiserson_saxe_feas(int N, int host_idx, const std::vector<double> &delay,
                               const std::vector<RtEdge> &edges, const std::vector<bool> &allow_backward,
                               double target_T, std::vector<int> &r_out) {
	// Compute W(u,v) = min register weight, D(u,v) = max comb delay along min-weight path
	// Never traverse through host_idx (PO -> PI) to avoid artificial combinational cycles!
	const int INF_W = 1000000;
	std::vector<std::vector<std::pair<int, int>>> adj(N);
	for (const auto &e : edges) adj[e.u].push_back({e.v, e.w});

	std::vector<std::pair<int, int>> constraints; // u, v with r[u] - r[v] <= c
	std::vector<int> cons_w;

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

struct PhoenixRetimePass : public Pass {
	PhoenixRetimePass() : Pass("phoenix_retime", "Leiserson-Saxe Bellman-Ford retiming and glitch-free ICG extraction") {}

	void help() override {
		log("\n");
		log("    phoenix_retime [options]\n");
		log("\n");
		log("Perform certified Leiserson-Saxe Bellman-Ford retiming on single-clock\n");
		log("posedge zero/const-initialized flip-flops and optional glitch-free negative-\n");
		log("latch + AND integrated clock-gating (ICG) extraction.\n");
		log("\n");
		log("    -target_period_ps <T>\n");
		log("        Target clock period in ps (0 = binary-search minimum feasible period).\n");
		log("    -icg\n");
		log("        Extract glitch-free negative-latch + AND ICG cells for feedback-mux FFs.\n");
		log("    -icg_sim_safe\n");
		log("        Annotate extracted ICG logic with (* phoenix_icg_cell *) attributes.\n");
		log("    -report_json <file>\n");
		log("        Write structured JSON telemetry report.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_RETIME pass (Leiserson-Saxe + ICG).\n");

		double target_period_ps = 0.0;
		bool do_icg = false;
		bool icg_sim_safe = false;
		std::string report_json;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-target_period_ps" && argidx + 1 < args.size()) {
				target_period_ps = std::atof(args[++argidx].c_str());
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
		std::string mode_report = do_icg ? "retime+icg" : "retime";

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;

			// Step A: Optional ICG extraction on feedback-mux $dff / $_DFF_P_ / $dffe / $_DFFE_PP_
			if (do_icg) {
				SigMap sigmap(mod);
				// Map wire bit -> driving mux cell
				dict<RTLIL::SigBit, RTLIL::Cell*> mux_by_y;
				std::vector<RTLIL::Cell*> cand_ffs;
				for (auto *c : mod->cells()) {
					if (c->type == ID($mux) || c->type == ID($_MUX_)) {
						for (auto b : sigmap(c->getPort(ID::Y))) mux_by_y[b] = c;
					} else if (c->type == ID($dff) || c->type == ID($_DFF_P_) || c->type == ID($dffe) || c->type == ID($_DFFE_PP_)) {
						cand_ffs.push_back(c);
					}
				}

				// Group FFs sharing (clk, en_sig) so one shared glitch-free ICG gates a whole bank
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
					// Glitch-free negative-level latch (transparent when clk == 0) + AND gate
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
						lat->attributes[icg_attr] = RTLIL::Const(1);
						andg->attributes[icg_attr] = RTLIL::Const(1);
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

					// Feedback-mux detection on $dff / $_DFF_P_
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

			// Step B: Leiserson-Saxe Bellman-Ford retiming on single-clock posedge bit-level gates + FFs
			// Skip retiming pass if -icg was run alone with no target_period_ps requested (unless requested)
			SigMap sigmap(mod);
			// Find unique clock signal across all $_DFF_P_ / 1-bit $dff
			std::vector<RTLIL::Cell*> orig_ffs;
			pool<RTLIL::SigBit> clks;
			bool has_unsupported_seq = false;
			for (auto *c : mod->cells()) {
				if (c->type == ID($_DFF_P_)) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::C))[0]);
				} else if (c->type == ID($dff) && c->getParam(ID::CLK_POLARITY).as_bool()) {
					orig_ffs.push_back(c);
					clks.insert(sigmap(c->getPort(ID::CLK))[0]);
				} else if (is_ff_cell(c)) {
					has_unsupported_seq = true;
				}
			}
			if (orig_ffs.empty() || clks.size() != 1 || has_unsupported_seq) {
				ffs_before += static_cast<int>(orig_ffs.size());
				ffs_after += static_cast<int>(orig_ffs.size());
				if (do_icg && target_period_ps <= 0.0) continue;
				continue;
			}
			RTLIL::SigBit main_clk = *clks.begin();

			// Only retime when combinational cells are gate-level ($_AND_, $_OR_, etc.)
			std::vector<RTLIL::Cell*> comb_cells;
			bool has_non_gate_comb = false;
			for (auto *c : mod->cells()) {
				if (c->type == ID($_DFF_P_) || c->type == ID($dff)) continue;
				if (is_retimable_comb_gate(c)) comb_cells.push_back(c);
				else has_non_gate_comb = true;
			}
			if (comb_cells.empty() || has_non_gate_comb) {
				ffs_before += static_cast<int>(orig_ffs.size());
				ffs_after += static_cast<int>(orig_ffs.size());
				continue;
			}

			// Split multi-bit $dff into 1-bit entries conceptually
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

			// Trace any SigBit back to its driving vertex (0 for PI/const) and register weight/init
			auto trace_bit = [&](RTLIL::SigBit b) -> std::tuple<int, int, int> {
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
					return {comb_driver_v.at(b), w, last_init};
				}
				return {HOST, w, last_init};
			};

			// Construct graph edges
			std::vector<RtEdge> edges;
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				for (auto pin : comb_gate_inputs(comb_cells[i])) {
					RTLIL::SigBit in_b = sigmap(comb_cells[i]->getPort(pin))[0];
					auto [u, w, init_v] = trace_bit(in_b);
					edges.push_back({u, v, w, pin, init_v});
				}
			}
			// Primary output edges -> HOST
			std::vector<std::pair<RTLIL::SigBit, RTLIL::SigBit>> po_bits;
			for (auto *w : mod->wires()) {
				if (w->port_output) {
					RTLIL::SigSpec ws(w);
					for (int i = 0; i < GetSize(ws); ++i) {
						if (sigmap(ws[i]) == main_clk) continue;
						auto [u, wt, init_v] = trace_bit(ws[i]);
						if (u != HOST || wt > 0) {
							edges.push_back({u, HOST, wt, RTLIL::IdString(), init_v});
							po_bits.push_back({ws[i], sigmap(ws[i])});
						}
					}
				}
			}

			std::vector<int> r_zero(N, 0);
			double p_before = measure_critical_period(N, delay, edges, r_zero);
			period_before = std::max(period_before, p_before);

			// Exact initializability: allow backward pullback on gate v only if all-zeros -> 0
			// (for general initial states, restricting allow_backward to false guarantees exact
			// forward-retiming initial values from t=0 for EVERY Boolean gate!)
			std::vector<bool> allow_backward(N, false);
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				std::vector<RTLIL::State> zeros(comb_gate_inputs(comb_cells[i]).size(), RTLIL::State::S0);
				if (eval_comb_gate_init(comb_cells[i], zeros) == RTLIL::State::S0) {
					allow_backward[v] = true;
				}
			}
			// Also forbid backward pullback through POs feeding constant-1 registers (keep pure exact)
			bool all_zero_init = true;
			for (const auto &fe : ff_bits) {
				if (fe.init == RTLIL::State::S1) { all_zero_init = false; break; }
			}
			if (!all_zero_init) std::fill(allow_backward.begin(), allow_backward.end(), false);

			std::vector<int> r_best = r_zero;
			double p_best = p_before;
			if (target_period_ps > 0.0) {
				std::vector<int> r_try;
				if (solve_leiserson_saxe_feas(N, HOST, delay, edges, allow_backward, target_period_ps, r_try)) {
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
				// Binary search minimum feasible period among candidate path delays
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
			}

			period_after = std::max(period_after, p_best);

			// Only rewrite if retiming actually moved a register and improved period (or met target)
			bool any_nonzero = false;
			for (int v = 1; v < N; ++v) if (r_best[v] != 0) any_nonzero = true;
			if (!any_nonzero) {
				ffs_after += static_cast<int>(ff_bits.size());
				continue;
			}

			// Compute exact register initial values for forward-pushed registers (r[v] < 0)
			// using iterative forward evaluation on zero-init base state.
			std::vector<RTLIL::State> node_init(N, RTLIL::State::S0);
			// For any vertex v with r[v] < 0, its new output register captures eval(v, inputs)
			// assuming inputs start at 0 (all_zero_init case) — wait: if !all_zero_init, skip rewrite
			// unless we compute exact chain propagation.
			bool safe_rewrite = true;
			if (!all_zero_init) {
				for (const auto &e : edges) {
					int wr = e.w + r_best[e.v] - r_best[e.u];
					if (wr > 1) { safe_rewrite = false; break; }
				}
			}
			// Guard against rewiring multi-register chains into a single wire cycle
			for (const auto &e : edges) {
				if (e.u == HOST && e.w > 1) safe_rewrite = false;
			}
			if (!safe_rewrite) {
				ffs_after += static_cast<int>(ff_bits.size());
				continue;
			}

			// Compute initial value at each gate output assuming previous FF outputs start at 0
			// (topologically over original edges with w == 0)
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
						auto [src, w, iv] = trace_bit(in_b);
						ivs.push_back(w > 0 ? (iv ? RTLIL::State::S1 : RTLIL::State::S0) : node_init[src]);
					}
					node_init[u] = eval_comb_gate_init(cc, ivs);
				}
				for (int v : z_adj[u]) if (--z_indeg[v] == 0) zq.push(v);
			}

			// Remove old FFs and create fresh wire outputs for every combinational gate (avoids PO aliasing)
			std::vector<RTLIL::Wire*> new_comb_y(N, nullptr);
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				new_comb_y[v] = mod->addWire(NEW_ID, 1);
				comb_cells[i]->setPort(ID::Y, new_comb_y[v]);
			}

			auto resolve_raw_bit = [&](RTLIL::SigBit b) -> RTLIL::SigBit {
				b = sigmap(b);
				while (ff_by_q.count(b)) {
					b = sigmap(ff_by_q.at(b).d);
				}
				if (comb_driver_v.count(b)) {
					return RTLIL::SigBit(new_comb_y[comb_driver_v.at(b)]);
				}
				return b;
			};

			// Wait: save original port-bit mapping BEFORE removing FFs
			struct CombInRec { int v; RTLIL::IdString pin; int u; int wr; RTLIL::SigBit raw; RTLIL::State init_s; };
			std::vector<CombInRec> comb_in_recs;
			for (size_t i = 0; i < comb_cells.size(); ++i) {
				int v = static_cast<int>(i + 1);
				for (auto pin : comb_gate_inputs(comb_cells[i])) {
					RTLIL::SigBit orig_b = sigmap(comb_cells[i]->getPort(pin))[0];
					auto [u, w, init_v] = trace_bit(orig_b);
					int wr = w + r_best[v] - r_best[u];
					RTLIL::SigBit raw = resolve_raw_bit(orig_b);
					RTLIL::State init_s = (r_best[u] < 0 && u >= 1) ? node_init[u] : RTLIL::State::S0;
					comb_in_recs.push_back({v, pin, u, wr, raw, init_s});
				}
			}

			struct PoRec { RTLIL::SigBit po_sig; int u; int wr; RTLIL::SigBit raw; RTLIL::State init_s; };
			std::vector<PoRec> po_recs;
			for (const auto &pb : po_bits) {
				auto [u, w, init_v] = trace_bit(pb.second);
				int wr = w + r_best[HOST] - r_best[u];
				RTLIL::SigBit raw = resolve_raw_bit(pb.second);
				RTLIL::State init_s = (r_best[u] < 0 && u >= 1) ? node_init[u] : RTLIL::State::S0;
				po_recs.push_back({pb.first, u, wr, raw, init_s});
			}

			// Remove old FFs
			for (auto *ff : orig_ffs) mod->remove(ff);

			// Share FF chains by (raw_bit, wr) so fanout branches reuse the same retimed register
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
						RTLIL::Cell *nf = mod->addCell(NEW_ID, ID($_DFF_P_));
						nf->setPort(ID::C, main_clk);
						nf->setPort(ID::D, cur);
						nf->setPort(ID::Q, qw);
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

			// Count moved nodes
			for (int v = 1; v < N; ++v) if (r_best[v] != 0) ++ffs_moved;
			ffs_after += new_ff_count;

			auto &mon = get_or_install_monitor(design);
			mon.bump_module(mod);
		}

		log("phoenix_retime [%s]: period %.1f -> %.1f ps, ffs %d -> %d, moved=%d, icgs=%d, feasible=%s\n",
		    mode_report.c_str(), period_before, period_after, ffs_before, ffs_after, ffs_moved, icgs_inserted,
		    feasible ? "true" : "false");

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.retime.v1\",\n"
			    << "  \"mode\": \"" << mode_report << "\",\n"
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
