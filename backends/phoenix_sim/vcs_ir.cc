/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y6 (M14 / VIR-01..06)
 *
 *  VcsSimIR RTLIL lowering, static 2-state island prover, dual-rail 4-state
 *  +xprop=tmerge|xmerge semantics, feedback-arc-set SCC ordering, and Merkle digest.
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "kernel/attributes/import_export.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <queue>
#include <sstream>
#include <unordered_set>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

void VcsState::init_from_ir(const VcsSimIR &ir, bool start_x_uninit) {
	size_t n = ir.sigs.size();
	val.assign(n, 0ULL);
	xz.assign(n, 0ULL);
	prev_val.assign(n, 0ULL);
	prev_xz.assign(n, 0ULL);
	for (size_t i = 0; i < n; ++i) {
		val[i] = ir.sigs[i].init_val;
		xz[i] = ir.sigs[i].init_xz;
		if (start_x_uninit && ir.sigs[i].is_ff_q && !ir.sigs[i].is_two_state && ir.sigs[i].init_xz == 0) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, ir.sigs[i].width)));
			val[i] = 0ULL;
			xz[i] = m;
		}
	}
	group_dirty.assign((ir.num_groups + 63u) / 64u, ~0ULL);
	cycle = 0;
}

uint32_t VcsSimIR::add_sig(const std::string &name, uint16_t width) {
	auto it = sig_map.find(name);
	if (it != sig_map.end()) return it->second;
	VcsSigDesc d;
	d.name = name;
	d.id = static_cast<uint32_t>(sigs.size());
	d.width = std::clamp<uint16_t>(width, 1, 64);
	sig_map[name] = d.id;
	sigs.push_back(std::move(d));
	return d.id;
}

uint32_t VcsSimIR::find_sig(const std::string &name) const {
	std::string nm = name;
	auto it = sig_map.find(nm);
	if (it != sig_map.end()) return it->second;
	if (!nm.empty() && nm[0] == '\\') {
		it = sig_map.find(nm.substr(1));
		if (it != sig_map.end()) return it->second;
	} else {
		it = sig_map.find("\\" + nm);
		if (it != sig_map.end()) return it->second;
	}
	return UINT32_MAX;
}

static void extract_const_4s(const RTLIL::Const &c, uint64_t &v, uint64_t &x) {
	v = 0; x = 0;
	int lim = std::min(c.size(), 64);
	for (int i = 0; i < lim; ++i) {
		RTLIL::State s = c[i];
		if (s == RTLIL::S1)      v |= (1ULL << i);
		else if (s == RTLIL::Sx) x |= (1ULL << i);
		else if (s == RTLIL::Sz) { v |= (1ULL << i); x |= (1ULL << i); }
	}
}

bool VcsSimIR::lower_from_module(RTLIL::Module *mod, XPropMode xprop) {
	if (!mod) return false;
	top_name = mod->name.str();
	xprop_mode = xprop;
	sigs.clear(); sig_map.clear(); ops.clear(); ffs.clear();
	pi_sigs.clear(); po_sigs.clear(); clk_sigs.clear(); templates.clear(); asserts.clear();
	two_state_ops = 0; four_state_ops = 0; feedback_arcs_broken = 0;

	SigMap sigmap(mod);
	std::unordered_map<std::string, uint32_t> chunk_sig_cache;

	auto wire_name = [&](RTLIL::Wire *w) -> std::string {
		std::string s = mod->twines().str(w->name.ref());
		if (!s.empty() && s[0] == '\\') s = s.substr(1);
		return s;
	};

	// Lower cells into raw VcsOps + VcsFfs
	std::vector<VcsOp> raw_ops;
	std::unordered_map<uint32_t, std::vector<uint32_t>> multi_drivers;

	auto add_op = [&](VcsOpKind k, uint32_t dst, std::initializer_list<uint32_t> ins, uint16_t w, bool is_signed = false, uint64_t iv = 0, uint64_t ix = 0) {
		VcsOp op;
		op.kind = k;
		op.dst = dst;
		op.num_in = static_cast<uint8_t>(std::min<size_t>(ins.size(), 3));
		size_t idx = 0;
		for (uint32_t x : ins) if (idx < 3) op.in[idx++] = x;
		op.width = static_cast<uint8_t>(std::clamp<uint16_t>(w, 1, 64));
		op.is_signed = is_signed ? 1 : 0;
		op.imm_val = iv;
		op.imm_xz = ix;
		raw_ops.push_back(op);
	};

	auto make_const_sig = [&](uint16_t w, uint64_t v, uint64_t x = 0ULL) -> uint32_t {
		uint16_t cw = std::clamp<uint16_t>(w, 1, 64);
		uint64_t m = vcs_mask_w(static_cast<uint8_t>(cw));
		v &= m; x &= m;
		std::string cname = "$c_" + std::to_string(cw) + "_" + std::to_string(v) + "_" + std::to_string(x);
		auto it = sig_map.find(cname);
		if (it != sig_map.end()) return it->second;
		uint32_t id = add_sig(cname, cw);
		sigs[id].init_val = v;
		sigs[id].init_xz = x;
		sigs[id].is_two_state = (x == 0) ? 1 : 0;
		return id;
	};

	// Pre-scan partial slices driven by cell outputs or connections to avoid read/write cycles
	std::unordered_set<std::string> driven_slices;
	std::unordered_map<uint32_t, std::vector<std::tuple<int, uint16_t, uint32_t>>> wire_write_slices;
	std::unordered_set<uint32_t> recorded_slice_sids;
	auto record_driven_chunk = [&](const RTLIL::SigSpec &raw_s) {
		RTLIL::SigSpec s = sigmap(raw_s);
		if (s.is_chunk()) {
			RTLIL::SigChunk ch = s.as_chunk();
			if (ch.wire && !ch.wire->port_input && (ch.offset > 0 || ch.width < ch.wire->width)) {
				std::string wn = wire_name(ch.wire);
				std::string sn = wn + "[" + std::to_string(ch.offset + ch.width - 1) + ":" + std::to_string(ch.offset) + "]";
				driven_slices.insert(std::move(sn));
			}
		}
	};
	for (auto *c : mod->cells()) {
		if (c->hasPort(ID::Y)) record_driven_chunk(c->getPort(ID::Y));
		if (c->hasPort(ID::Q)) record_driven_chunk(c->getPort(ID::Q));
	}

	auto get_or_const_sig = [&](const RTLIL::SigSpec &raw_s, bool is_drv = false) -> uint32_t {
		RTLIL::SigSpec s = sigmap(raw_s);
		if (s.empty()) {
			return make_const_sig(1, 0, 0);
		}
		if (s.is_fully_const()) {
			uint64_t v = 0, x = 0;
			extract_const_4s(s.as_const(), v, x);
			return make_const_sig(static_cast<uint16_t>(std::min(64, s.size())), v, x);
		}
		// Single contiguous wire chunk fast path (with real SHR extraction for read-only partial slices)
		if (s.is_chunk()) {
			RTLIL::SigChunk ch = s.as_chunk();
			if (ch.wire) {
				std::string wn = wire_name(ch.wire);
				uint16_t full_w = static_cast<uint16_t>(std::min(64, ch.wire->width));
				uint16_t cw = static_cast<uint16_t>(std::min(64, ch.width));
				if (ch.offset == 0 && ch.width == ch.wire->width) {
					return add_sig(wn, cw);
				}
				std::string sn = wn + "[" + std::to_string(ch.offset + ch.width - 1) + ":" + std::to_string(ch.offset) + "]";
				uint32_t full_sid = add_sig(wn, full_w);
				auto cit = chunk_sig_cache.find(sn);
				uint32_t sid = (cit != chunk_sig_cache.end()) ? cit->second : add_sig(sn, cw);
				if (cit == chunk_sig_cache.end()) {
					chunk_sig_cache[sn] = sid;
					if (!is_drv && !driven_slices.count(sn)) {
						if (ch.offset == 0) {
							add_op(VcsOpKind::BUF, sid, {full_sid}, cw);
						} else {
							uint32_t sh_c = make_const_sig(8, static_cast<uint64_t>(ch.offset), 0);
							add_op(VcsOpKind::SHR, sid, {full_sid, sh_c}, cw);
						}
					}
				}
				if (is_drv && recorded_slice_sids.insert(sid).second) {
					wire_write_slices[full_sid].emplace_back(ch.offset, cw, sid);
				}
				return sid;
			}
		}
		// General canonical key for concatenated SigSpecs — emit real SHL/OR assembly ops
		std::string key = "$cat_";
		for (int i = 0; i < std::min(64, s.size()); ++i) {
			if (s[i].wire) key += wire_name(s[i].wire) + "_" + std::to_string(s[i].offset) + ",";
			else key += (s[i].data == RTLIL::S1 ? "1," : (s[i].data == RTLIL::Sx ? "x," : (s[i].data == RTLIL::Sz ? "z," : "0,")));
		}
		auto cit = chunk_sig_cache.find(key);
		if (cit != chunk_sig_cache.end()) return cit->second;
		uint16_t tot_w = static_cast<uint16_t>(std::min(64, s.size()));
		uint32_t id = add_sig(key, tot_w);
		chunk_sig_cache[key] = id;
		if (!is_drv) {
			int pos = 0;
			bool has_acc = false;
			uint32_t acc = 0;
			int idx_c = 0;
			for (const auto &ch : s.chunks()) {
				if (pos >= 64) break;
				int cw = std::min(ch.width, 64 - pos);
				uint32_t csig = UINT32_MAX;
				if (!ch.wire) {
					uint64_t v = 0, x = 0;
					extract_const_4s(RTLIL::Const(ch.data), v, x);
					if (v != 0 || x != 0) csig = make_const_sig(static_cast<uint16_t>(cw), v, x);
				} else {
					std::string wn = wire_name(ch.wire);
					uint16_t fw = static_cast<uint16_t>(std::min(64, ch.wire->width));
					if (ch.offset == 0 && ch.width == ch.wire->width) {
						csig = add_sig(wn, static_cast<uint16_t>(cw));
					} else {
						std::string sn = wn + "[" + std::to_string(ch.offset + cw - 1) + ":" + std::to_string(ch.offset) + "]";
						auto sit = chunk_sig_cache.find(sn);
						if (sit != chunk_sig_cache.end()) {
							csig = sit->second;
						} else {
							uint32_t full_sid = add_sig(wn, fw);
							csig = add_sig(sn, static_cast<uint16_t>(cw));
							chunk_sig_cache[sn] = csig;
							if (!driven_slices.count(sn)) {
								if (ch.offset == 0) add_op(VcsOpKind::BUF, csig, {full_sid}, static_cast<uint16_t>(cw));
								else {
									uint32_t sh_c = make_const_sig(8, static_cast<uint64_t>(ch.offset), 0);
									add_op(VcsOpKind::SHR, csig, {full_sid, sh_c}, static_cast<uint16_t>(cw));
								}
							}
						}
					}
				}
				if (csig != UINT32_MAX) {
					uint32_t term = csig;
					if (pos > 0) {
						uint32_t sh_amt = make_const_sig(8, static_cast<uint64_t>(pos), 0);
						std::string tn = key + "_s" + std::to_string(idx_c);
						term = add_sig(tn, tot_w);
						add_op(VcsOpKind::SHL, term, {csig, sh_amt}, tot_w);
					}
					if (!has_acc) {
						acc = term;
						has_acc = true;
					} else {
						std::string an = key + "_a" + std::to_string(idx_c);
						uint32_t nacc = add_sig(an, tot_w);
						add_op(VcsOpKind::OR, nacc, {acc, term}, tot_w);
						acc = nacc;
					}
				}
				pos += ch.width;
				++idx_c;
			}
			if (!has_acc) add_op(VcsOpKind::BUF, id, {make_const_sig(tot_w, 0, 0)}, tot_w);
			else          add_op(VcsOpKind::BUF, id, {acc}, tot_w);
		}
		return id;
	};

	// Register ports first
	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());
	for (auto *w : sorted_wires) {
		std::string wn = wire_name(w);
		uint32_t sid = add_sig(wn, static_cast<uint16_t>(std::min(64, w->width)));
		if (w->port_input) {
			sigs[sid].is_pi = 1;
			pi_sigs.push_back(sid);
			std::string lw = wn;
			for (auto &ch : lw) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (lw == "clk" || lw == "clock" || lw.find("clk") != std::string::npos) {
				sigs[sid].is_clk = 1;
				clk_sigs.push_back(sid);
			}
			if (lw == "rst" || lw == "rst_n" || lw == "reset" || lw.find("rst") != std::string::npos)
				sigs[sid].is_rst = 1;
		}
		if (w->port_output) {
			sigs[sid].is_po = 1;
			po_sigs.push_back(sid);
		}
	}

	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	uint32_t tmp_id = 0;
	for (auto *c : sorted_cells) {
		bool is_signed = c->hasParam(ID::A_SIGNED) && c->getParam(ID::A_SIGNED).as_bool();
		if (c->type.in(ID($dff), ID($adff), ID($sdff), ID($dffe), ID($_DFF_P_), ID($_DFF_N_),
		               ID($_DFF_PP0_), ID($_DFF_PP1_), ID($_DFF_PN0_), ID($_DFF_PN1_),
		               ID($_SDFF_PP0_), ID($_SDFF_PP1_), ID($_DFFE_PP_), ID($_DFFE_PN_))) {
			VcsFf ff;
			ff.q_sig = get_or_const_sig(c->getPort(ID::Q), true);
			ff.d_sig = get_or_const_sig(c->getPort(ID::D));
			sigs[ff.q_sig].is_ff_q = 1;
			if (c->hasPort(ID::CLK)) ff.clk_sig = get_or_const_sig(c->getPort(ID::CLK));
			else if (c->hasPort(ID::C)) ff.clk_sig = get_or_const_sig(c->getPort(ID::C));
			if (c->type.in(ID($_DFF_N_))) ff.clk_neg = 1;
			if (c->hasParam(ID::CLK_POLARITY)) ff.clk_neg = c->getParam(ID::CLK_POLARITY).as_bool() ? 0 : 1;
			if (c->hasPort(ID::ARST)) {
				ff.rst_sig = get_or_const_sig(c->getPort(ID::ARST));
				ff.rst_async = 1;
				ff.rst_neg = c->hasParam(ID::ARST_POLARITY) && !c->getParam(ID::ARST_POLARITY).as_bool() ? 1 : 0;
				if (c->hasParam(ID::ARST_VALUE)) extract_const_4s(c->getParam(ID::ARST_VALUE), ff.rst_val, ff.rst_xz);
			} else if (c->hasPort(ID::SRST)) {
				ff.rst_sig = get_or_const_sig(c->getPort(ID::SRST));
				ff.rst_async = 0;
				ff.rst_neg = c->hasParam(ID::SRST_POLARITY) && !c->getParam(ID::SRST_POLARITY).as_bool() ? 1 : 0;
				if (c->hasParam(ID::SRST_VALUE)) extract_const_4s(c->getParam(ID::SRST_VALUE), ff.rst_val, ff.rst_xz);
			} else if (c->hasPort(ID::R)) {
				ff.rst_sig = get_or_const_sig(c->getPort(ID::R));
				ff.rst_async = c->type.in(ID($_DFF_PP0_), ID($_DFF_PP1_), ID($_DFF_PN0_), ID($_DFF_PN1_)) ? 1 : 0;
				ff.rst_neg = c->type.in(ID($_DFF_PN0_), ID($_DFF_PN1_)) ? 1 : 0;
				ff.rst_val = c->type.in(ID($_DFF_PP1_), ID($_DFF_PN1_), ID($_SDFF_PP1_)) ? 1ULL : 0ULL;
			}
			if (c->hasPort(ID::EN)) {
				ff.en_sig = get_or_const_sig(c->getPort(ID::EN));
				ff.en_neg = c->hasParam(ID::EN_POLARITY) && !c->getParam(ID::EN_POLARITY).as_bool() ? 1 : 0;
			} else if (c->hasPort(ID::E)) {
				ff.en_sig = get_or_const_sig(c->getPort(ID::E));
				ff.en_neg = c->type == ID($_DFFE_PN_) ? 1 : 0;
			}
			ffs.push_back(ff);
			continue;
		}
		if (c->type.in(ID($assert), ID($cover), ID($assume))) {
			VcsAssertion a;
			a.name = mod->twines().str(c->name.ref());
			a.prop_sig = c->hasPort(ID::A) ? get_or_const_sig(c->getPort(ID::A)) : 0;
			a.en_sig = c->hasPort(ID::EN) ? get_or_const_sig(c->getPort(ID::EN)) : 0;
			a.is_cover = (c->type == ID($cover)) ? 1 : 0;
			asserts.push_back(std::move(a));
			continue;
		}
		if (!c->hasPort(ID::Y)) continue;
		uint32_t y = get_or_const_sig(c->getPort(ID::Y), true);
		uint16_t wy = sigs[y].width;

		auto ga = [&](RTLIL::IdString pid) -> uint32_t {
			return c->hasPort(pid) ? get_or_const_sig(c->getPort(pid)) : add_sig("$c0", 1);
		};

		if (c->type.in(ID($and), ID($_AND_)))       add_op(VcsOpKind::AND,  y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type == ID($_NAND_))            add_op(VcsOpKind::NAND, y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type.in(ID($or), ID($_OR_)))    add_op(VcsOpKind::OR,   y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type == ID($_NOR_))             add_op(VcsOpKind::NOR,  y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type.in(ID($xor), ID($_XOR_)))  add_op(VcsOpKind::XOR,  y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type.in(ID($xnor), ID($_XNOR_))) add_op(VcsOpKind::XNOR, y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type.in(ID($not), ID($_NOT_)))  add_op(VcsOpKind::NOT,  y, {ga(ID::A)}, wy);
		else if (c->type.in(ID($pos), ID($_BUF_)))  add_op(VcsOpKind::BUF,  y, {ga(ID::A)}, wy);
		else if (c->type == ID($add))               add_op(VcsOpKind::ADD,  y, {ga(ID::A), ga(ID::B)}, wy, is_signed);
		else if (c->type == ID($sub))               add_op(VcsOpKind::SUB,  y, {ga(ID::A), ga(ID::B)}, wy, is_signed);
		else if (c->type == ID($mul))               add_op(VcsOpKind::MUL,  y, {ga(ID::A), ga(ID::B)}, wy, is_signed);
		else if (c->type == ID($shl))               add_op(VcsOpKind::SHL,  y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type == ID($shr))               add_op(VcsOpKind::SHR,  y, {ga(ID::A), ga(ID::B)}, wy);
		else if (c->type == ID($sshr))              add_op(VcsOpKind::SSHR, y, {ga(ID::A), ga(ID::B)}, wy, is_signed);
		else if (c->type == ID($eq))                add_op(VcsOpKind::EQ,   y, {ga(ID::A), ga(ID::B)}, 1);
		else if (c->type == ID($ne))                add_op(VcsOpKind::NE,   y, {ga(ID::A), ga(ID::B)}, 1);
		else if (c->type == ID($eqx))               add_op(VcsOpKind::EQX,  y, {ga(ID::A), ga(ID::B)}, 1);
		else if (c->type == ID($lt))                add_op(VcsOpKind::LT,   y, {ga(ID::A), ga(ID::B)}, 1, is_signed);
		else if (c->type == ID($le))                add_op(VcsOpKind::LE,   y, {ga(ID::A), ga(ID::B)}, 1, is_signed);
		else if (c->type == ID($gt))                add_op(VcsOpKind::GT,   y, {ga(ID::A), ga(ID::B)}, 1, is_signed);
		else if (c->type == ID($ge))                add_op(VcsOpKind::GE,   y, {ga(ID::A), ga(ID::B)}, 1, is_signed);
		else if (c->type.in(ID($mux), ID($_MUX_)))  add_op(VcsOpKind::MUX,  y, {ga(ID::A), ga(ID::B), ga(ID::S)}, wy);
		else if (c->type == ID($reduce_or) || c->type == ID($reduce_bool)) add_op(VcsOpKind::REDUCE_OR, y, {ga(ID::A)}, 1);
		else if (c->type == ID($reduce_and))        add_op(VcsOpKind::REDUCE_AND, y, {ga(ID::A)}, 1);
		else if (c->type == ID($reduce_xor))        add_op(VcsOpKind::REDUCE_XOR, y, {ga(ID::A)}, 1);
		else if (c->type == ID($tribuf)) {
			uint32_t zc = add_sig("$c_z_" + std::to_string(wy), wy);
			sigs[zc].init_val = vcs_mask_w(static_cast<uint8_t>(wy));
			sigs[zc].init_xz  = vcs_mask_w(static_cast<uint8_t>(wy));
			uint32_t td = add_sig("$tri_drv_" + std::to_string(tmp_id++), wy);
			add_op(VcsOpKind::MUX, td, {zc, ga(ID::A), ga(ID::EN)}, wy);
			multi_drivers[y].push_back(td);
		}
	}

	// Emit tri-state bus resolution ops
	for (auto &kv : multi_drivers) {
		if (kv.second.size() == 1) {
			add_op(VcsOpKind::BUF, kv.first, {kv.second[0]}, sigs[kv.first].width);
		} else {
			uint32_t acc = kv.second[0];
			for (size_t i = 1; i < kv.second.size(); ++i) {
				uint32_t dst = (i + 1 == kv.second.size()) ? kv.first : add_sig("$tri_m_" + std::to_string(tmp_id++), sigs[kv.first].width);
				add_op(VcsOpKind::TRI_RESOLVE, dst, {acc, kv.second[i]}, sigs[kv.first].width);
				acc = dst;
			}
		}
	}

	// Connect wire aliases (e.g., PO = internal net)
	for (const auto &conn : mod->connections()) {
		if (conn.first.is_chunk() && !conn.first.is_fully_const() && sigmap(conn.first) != sigmap(conn.second)) {
			uint32_t dst = get_or_const_sig(conn.first, true);
			uint32_t src = get_or_const_sig(conn.second);
			if (dst != src) add_op(VcsOpKind::BUF, dst, {src}, sigs[dst].width);
		}
	}
	// Reassemble full-width wires driven bit-by-bit / slice-by-slice (e.g. techmapped $_XOR_ driving \y[0]..\y[15])
	for (auto &kv : wire_write_slices) {
		uint32_t full_sid = kv.first;
		auto &slices = kv.second;
		if (slices.empty()) continue;
		std::sort(slices.begin(), slices.end(), [](const auto &a, const auto &b) {
			return std::get<0>(a) < std::get<0>(b);
		});
		uint16_t tot_w = sigs[full_sid].width;
		bool has_acc = false;
		uint32_t acc = 0;
		for (size_t si = 0; si < slices.size(); ++si) {
			int off = std::get<0>(slices[si]);
			uint32_t ssid = std::get<2>(slices[si]);
			if (off >= 64) continue;
			uint32_t term = ssid;
			if (off > 0) {
				uint32_t sh_amt = make_const_sig(8, static_cast<uint64_t>(off), 0);
				term = add_sig("$ws_" + std::to_string(full_sid) + "_" + std::to_string(si), tot_w);
				add_op(VcsOpKind::SHL, term, {ssid, sh_amt}, tot_w);
			}
			if (!has_acc) {
				acc = term;
				has_acc = true;
			} else {
				uint32_t nacc = add_sig("$wa_" + std::to_string(full_sid) + "_" + std::to_string(si), tot_w);
				add_op(VcsOpKind::OR, nacc, {acc, term}, tot_w);
				acc = nacc;
			}
		}
		if (has_acc) {
			add_op(VcsOpKind::BUF, full_sid, {acc}, tot_w);
		}
	}
	// Bridge primary input/output port names to their SigMap-canonical representatives
	// (e.g., when SigMap picks an internal wire name like $ternary$3_Y over output port \y)
	for (auto *w : sorted_wires) {
		if (!w->port_input && !w->port_output) continue;
		uint32_t psid = add_sig(wire_name(w), static_cast<uint16_t>(std::min(64, w->width)));
		uint32_t csid = get_or_const_sig(RTLIL::SigSpec(w));
		if (csid == psid) continue;
		if (w->port_input && !w->port_output) add_op(VcsOpKind::BUF, csid, {psid}, sigs[csid].width);
		if (w->port_output)                   add_op(VcsOpKind::BUF, psid, {csid}, sigs[psid].width);
	}

	// Kahn topological sort with deterministic Feedback-Arc-Set break on SCCs
	std::unordered_map<uint32_t, std::vector<size_t>> drv_ops;
	for (size_t i = 0; i < raw_ops.size(); ++i) drv_ops[raw_ops[i].dst].push_back(i);

	std::vector<uint32_t> indeg(raw_ops.size(), 0);
	std::vector<std::vector<size_t>> succs(raw_ops.size());
	for (size_t i = 0; i < raw_ops.size(); ++i) {
		for (uint8_t k = 0; k < raw_ops[i].num_in; ++k) {
			auto it = drv_ops.find(raw_ops[i].in[k]);
			if (it == drv_ops.end()) continue;
			for (size_t p : it->second) {
				if (p == i) continue;
				succs[p].push_back(i);
				indeg[i]++;
			}
		}
	}
	std::queue<size_t> q;
	std::vector<uint8_t> emitted(raw_ops.size(), 0);
	for (size_t i = 0; i < raw_ops.size(); ++i)
		if (indeg[i] == 0) q.push(i);
	ops.reserve(raw_ops.size());
	while (ops.size() < raw_ops.size()) {
		if (q.empty()) {
			// Break SCC feedback arc deterministically (lowest un-emitted index)
			for (size_t i = 0; i < raw_ops.size(); ++i) {
				if (!emitted[i]) {
					q.push(i);
					++feedback_arcs_broken;
					break;
				}
			}
		}
		size_t u = q.front(); q.pop();
		if (emitted[u]) continue;
		emitted[u] = 1;
		ops.push_back(raw_ops[u]);
		for (size_t v : succs[u]) {
			if (!emitted[v] && indeg[v] > 0 && --indeg[v] == 0) q.push(v);
		}
	}

	prove_two_state_islands();
	finalize_merkle_and_templates();
	return true;
}

void VcsSimIR::prove_two_state_islands() {
	// Mark primary inputs / constants free of X/Z as 2-state; propagate forward through ops
	two_state_ops = 0;
	four_state_ops = 0;
	for (auto &s : sigs) {
		if (s.is_pi) s.is_two_state = (xprop_mode == XPropMode::Off) ? 1 : 0;
		if (s.is_ff_q && xprop_mode == XPropMode::Off) s.is_two_state = 1;
	}
	for (auto &op : ops) {
		if (op.kind == VcsOpKind::TRI_RESOLVE) {
			op.is_two_state = 0;
			sigs[op.dst].is_two_state = 0;
		} else {
			bool all_2s = true;
			for (uint8_t k = 0; k < op.num_in; ++k) {
				if (!sigs[op.in[k]].is_two_state) { all_2s = false; break; }
			}
			op.is_two_state = all_2s ? 1 : 0;
			sigs[op.dst].is_two_state = all_2s ? 1 : 0;
		}
		if (op.is_two_state) ++two_state_ops;
		else ++four_state_ops;
	}
}

void VcsSimIR::finalize_merkle_and_templates() {
	// Assign activity groups (ESSENT) by top-level name prefix / cone buckets
	std::unordered_map<std::string, uint32_t> grp_map;
	std::unordered_map<std::string, uint32_t> tmpl_cnt;
	for (auto &op : ops) {
		const std::string &dn = sigs[op.dst].name;
		size_t dot = dn.find('.');
		std::string gname = (dot != std::string::npos) ? dn.substr(0, dot) : "top";
		auto it = grp_map.find(gname);
		if (it == grp_map.end()) {
			uint32_t gid = static_cast<uint32_t>(grp_map.size());
			grp_map[gname] = gid;
			op.group_id = gid;
		} else {
			op.group_id = it->second;
		}
		std::string tkey = std::to_string(static_cast<int>(op.kind)) + ":" + std::to_string(op.width);
		tmpl_cnt[tkey]++;
	}
	num_groups = std::max<uint32_t>(1, static_cast<uint32_t>(grp_map.size()));
	templates.clear();
	for (const auto &kv : tmpl_cnt)
		templates.push_back({kv.first, kv.second, 1});

	uint64_t h = 14695981039346656037ULL;
	for (const auto &op : ops) {
		h ^= static_cast<uint64_t>(op.kind) | (uint64_t(op.dst) << 8) | (uint64_t(op.in[0]) << 32);
		h *= 1099511628211ULL;
	}
	for (const auto &ff : ffs) {
		h ^= (uint64_t(ff.q_sig) << 32) | uint64_t(ff.d_sig);
		h *= 1099511628211ULL;
	}
	merkle_digest = h;
}

void VcsSimIR::eval_op_dual_rail(const VcsOp &op, std::vector<uint64_t> &val, std::vector<uint64_t> &xz) const {
	uint64_t m = vcs_mask_w(op.width);
	uint64_t va = op.num_in > 0 ? (val[op.in[0]] & m) : 0ULL;
	uint64_t xa = op.num_in > 0 ? (xz[op.in[0]]  & m) : 0ULL;
	uint64_t vb = op.num_in > 1 ? (val[op.in[1]] & m) : 0ULL;
	uint64_t xb = op.num_in > 1 ? (xz[op.in[1]]  & m) : 0ULL;
	uint64_t vc = op.num_in > 2 ? (val[op.in[2]] & m) : 0ULL;
	uint64_t xc = op.num_in > 2 ? (xz[op.in[2]]  & m) : 0ULL;
	uint64_t vo = 0ULL, xo = 0ULL;

	switch (op.kind) {
		case VcsOpKind::CONST: vo = op.imm_val & m; xo = op.imm_xz & m; break;
		case VcsOpKind::BUF:   vo = va; xo = xa; break;
		case VcsOpKind::NOT:   vcs_not_4s(va, xa, vo, xo); break;
		case VcsOpKind::AND:   vcs_and_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::NAND:  vcs_and_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::OR:    vcs_or_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::NOR:   vcs_or_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::XOR:   vcs_xor_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::XNOR:  vcs_xor_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::TRI_RESOLVE: vcs_tri_resolve(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::ADD:
			if (xa | xb) { vo = 0; xo = m; }
			else { vo = (va + vb) & m; xo = 0; }
			break;
		case VcsOpKind::SUB:
			if (xa | xb) { vo = 0; xo = m; }
			else { vo = (va - vb) & m; xo = 0; }
			break;
		case VcsOpKind::MUL:
			if (xa | xb) { vo = 0; xo = m; }
			else { vo = (va * vb) & m; xo = 0; }
			break;
		case VcsOpKind::SHL:
			if (xb) { vo = 0; xo = m; }
			else if (vb >= 64) { vo = 0; xo = 0; }
			else { vo = (va << vb) & m; xo = (xa << vb) & m; }
			break;
		case VcsOpKind::SHR:
			if (xb) { vo = 0; xo = m; }
			else if (vb >= 64) { vo = 0; xo = 0; }
			else { vo = (va >> vb) & m; xo = (xa >> vb) & m; }
			break;
		case VcsOpKind::SSHR:
			if (xb) { vo = 0; xo = m; }
			else {
				uint64_t sh = std::min<uint64_t>(vb, 63);
				int64_t sa = static_cast<int64_t>(va << (64 - op.width)) >> (64 - op.width);
				vo = static_cast<uint64_t>(sa >> sh) & m;
				xo = (xa >> sh) & m;
			}
			break;
		case VcsOpKind::EQ:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va == vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::NE:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va != vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::EQX: vo = (va == vb && xa == xb) ? 1 : 0; xo = 0; break;
		case VcsOpKind::LT:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va < vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::LE:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va <= vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::GT:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va > vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::GE:  if (xa | xb) { vo = 0; xo = 1; } else { vo = (va >= vb) ? 1 : 0; xo = 0; } break;
		case VcsOpKind::MUX: {
			uint64_t s_bit = vc & 1ULL;
			uint64_t s_x   = xc & 1ULL;
			if (!s_x) {
				vo = s_bit ? vb : va;
				xo = s_bit ? xb : xa;
			} else {
				if (xprop_mode == XPropMode::XMerge) {
					vo = 0ULL;
					xo = m;
				} else {
					// tmerge: matching known bits keep their value; differing or X/Z bits become X
					uint64_t diff = (va ^ vb) | xa | xb;
					xo = diff & m;
					vo = va & (~xo) & m;
				}
			}
			break;
		}
		case VcsOpKind::REDUCE_OR:  vo = (va & ~xa) ? 1 : 0; xo = (vo == 0 && xa) ? 1 : 0; break;
		case VcsOpKind::REDUCE_AND: { uint64_t am = vcs_mask_w(sigs[op.in[0]].width); vo = ((va & ~xa) == am) ? 1 : 0; xo = (vo == 0 && ((~va & ~xa) & am) == 0 && xa) ? 1 : 0; break; }
		case VcsOpKind::REDUCE_XOR: xo = xa ? 1 : 0; vo = xo ? 0 : (__builtin_popcountll(va) & 1); break;
		default: break;
	}
	val[op.dst] = vo & m;
	xz[op.dst]  = xo & m;
}

void VcsSimIR::eval_comb(VcsState &st) const {
	int iters = (feedback_arcs_broken > 0) ? 4 : 1;
	for (int it = 0; it < iters; ++it) {
		for (const auto &op : ops)
			eval_op_dual_rail(op, st.val, st.xz);
	}
}

void VcsSimIR::step_clock_edge(VcsState &st, bool clk_rising, uint32_t clk_sig) const {
	st.prev_val = st.val;
	st.prev_xz = st.xz;
	for (const auto &ff : ffs) {
		if (clk_sig != UINT32_MAX && ff.clk_sig != UINT32_MAX && ff.clk_sig != clk_sig) continue;
		bool match_edge = (clk_rising && !ff.clk_neg) || (!clk_rising && ff.clk_neg);
		bool async_hit = false;
		if (ff.rst_async && ff.rst_sig != UINT32_MAX) {
			bool r_act = ff.rst_neg ? ((st.prev_val[ff.rst_sig] & 1ULL) == 0 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0)
			                        : ((st.prev_val[ff.rst_sig] & 1ULL) == 1 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0);
			if (r_act) {
				st.val[ff.q_sig] = ff.rst_val;
				st.xz[ff.q_sig] = ff.rst_xz;
				async_hit = true;
			}
		}
		if (async_hit || !match_edge) continue;

		// X-pessimistic clock corruption under +xprop=xmerge
		if (xprop_mode == XPropMode::XMerge && ff.clk_sig != UINT32_MAX && (st.prev_xz[ff.clk_sig] & 1ULL)) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(sigs[ff.q_sig].width));
			st.val[ff.q_sig] = 0ULL;
			st.xz[ff.q_sig] = m;
			continue;
		}
		if (!ff.rst_async && ff.rst_sig != UINT32_MAX) {
			bool r_act = ff.rst_neg ? ((st.prev_val[ff.rst_sig] & 1ULL) == 0 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0)
			                        : ((st.prev_val[ff.rst_sig] & 1ULL) == 1 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0);
			if (r_act) {
				st.val[ff.q_sig] = ff.rst_val;
				st.xz[ff.q_sig] = ff.rst_xz;
				continue;
			}
		}
		if (ff.en_sig != UINT32_MAX) {
			bool en_x = (st.prev_xz[ff.en_sig] & 1ULL) != 0;
			bool en_act = ff.en_neg ? ((st.prev_val[ff.en_sig] & 1ULL) == 0) : ((st.prev_val[ff.en_sig] & 1ULL) == 1);
			if (en_x && xprop_mode != XPropMode::Off) {
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(sigs[ff.q_sig].width));
				st.xz[ff.q_sig] = (xprop_mode == XPropMode::XMerge) ? m : ((st.prev_val[ff.q_sig] ^ st.prev_val[ff.d_sig]) | st.prev_xz[ff.q_sig] | st.prev_xz[ff.d_sig]) & m;
				st.val[ff.q_sig] = st.prev_val[ff.q_sig] & (~st.xz[ff.q_sig]);
				continue;
			}
			if (!en_act) continue;
		}
		st.val[ff.q_sig] = st.prev_val[ff.d_sig];
		st.xz[ff.q_sig]  = st.prev_xz[ff.d_sig];
	}
	++st.cycle;
}

std::string VcsSimIR::format_4state(uint64_t v, uint64_t x, uint16_t width) {
	std::string s;
	s.reserve(width);
	for (int i = width - 1; i >= 0; --i) {
		bool vb = ((v >> i) & 1ULL) != 0ULL;
		bool xb = ((x >> i) & 1ULL) != 0ULL;
		if (!xb) s.push_back(vb ? '1' : '0');
		else s.push_back(vb ? 'z' : 'x');
	}
	return s;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
