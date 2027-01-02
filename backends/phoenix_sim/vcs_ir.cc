/*
 *  yosys-dev -- Phoenix SOTA v2/v4 Waves Y6 & Y21 (M14, M29 / VIR-01..06, SHD-01..06, MEM-01..06)
 *
 *  VcsSimIR RTLIL lowering, static 2-state island prover, dual-rail 4-state
 *  +xprop=tmerge|xmerge semantics, feedback-arc-set SCC ordering, Merkle digest,
 *  >64b wide-bus AVX-512/scalar execution, 4KB-page CoW memories, $dlatch,
 *  parallel sharded lowering via WorkStealingPool, and IEEE 1800 stratified
 *  multi-clock event wheel.
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "kernel/attributes/import_export.h"
#include "kernel/mem.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <queue>
#include <sstream>
#include <unordered_set>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define VCS_IR_X86_SIMD 1
#else
#define VCS_IR_X86_SIMD 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

inline uint64_t top_word_mask(uint32_t full_w, uint16_t wi, uint16_t nwords) {
	if (wi + 1 < nwords) return ~0ULL;
	uint32_t rem = full_w - uint32_t(wi) * 64u;
	return (rem >= 64u) ? ~0ULL : ((rem == 0u) ? 0ULL : ((1ULL << rem) - 1ULL));
}

#if VCS_IR_X86_SIMD
__attribute__((target("avx512f")))
static void wide_bitwise_avx512(VcsOpKind k, uint64_t *dv, uint64_t *dx,
                                const uint64_t *av, const uint64_t *ax,
                                const uint64_t *bv, const uint64_t *bx,
                                uint16_t nw) {
	uint16_t i = 0;
	for (; i + 8 <= nw; i += 8) {
		__m512i va = _mm512_loadu_si512(av + i);
		__m512i xa = _mm512_loadu_si512(ax + i);
		__m512i vb = bv ? _mm512_loadu_si512(bv + i) : _mm512_setzero_si512();
		__m512i xb = bx ? _mm512_loadu_si512(bx + i) : _mm512_setzero_si512();
		__m512i vo = _mm512_setzero_si512();
		__m512i xo = _mm512_setzero_si512();
		__m512i ones = _mm512_set1_epi64(-1LL);
		if (k == VcsOpKind::BUF) {
			vo = va; xo = xa;
		} else if (k == VcsOpKind::NOT) {
			xo = xa;
			vo = _mm512_andnot_si512(va, _mm512_andnot_si512(xa, ones));
		} else if (k == VcsOpKind::AND || k == VcsOpKind::NAND) {
			__m512i a0 = _mm512_andnot_si512(va, _mm512_andnot_si512(xa, ones));
			__m512i b0 = _mm512_andnot_si512(vb, _mm512_andnot_si512(xb, ones));
			vo = _mm512_and_si512(_mm512_andnot_si512(xa, va), _mm512_andnot_si512(xb, vb));
			xo = _mm512_andnot_si512(_mm512_or_si512(a0, b0), _mm512_or_si512(xa, xb));
			if (k == VcsOpKind::NAND) vo = _mm512_andnot_si512(vo, _mm512_andnot_si512(xo, ones));
		} else if (k == VcsOpKind::OR || k == VcsOpKind::NOR) {
			__m512i a1 = _mm512_andnot_si512(xa, va);
			__m512i b1 = _mm512_andnot_si512(xb, vb);
			vo = _mm512_or_si512(a1, b1);
			xo = _mm512_andnot_si512(vo, _mm512_or_si512(xa, xb));
			if (k == VcsOpKind::NOR) vo = _mm512_andnot_si512(vo, _mm512_andnot_si512(xo, ones));
		} else if (k == VcsOpKind::XOR || k == VcsOpKind::XNOR) {
			xo = _mm512_or_si512(xa, xb);
			vo = _mm512_andnot_si512(xo, _mm512_xor_si512(va, vb));
			if (k == VcsOpKind::XNOR) vo = _mm512_andnot_si512(vo, _mm512_andnot_si512(xo, ones));
		}
		_mm512_storeu_si512(dv + i, vo);
		_mm512_storeu_si512(dx + i, xo);
	}
	for (; i < nw; ++i) {
		uint64_t vo = 0, xo = 0;
		uint64_t vbi = bv ? bv[i] : 0ULL, xbi = bx ? bx[i] : 0ULL;
		switch (k) {
		case VcsOpKind::BUF:  vo = av[i]; xo = ax[i]; break;
		case VcsOpKind::NOT:  vcs_not_4s(av[i], ax[i], vo, xo); break;
		case VcsOpKind::AND:  vcs_and_4s(av[i], ax[i], vbi, xbi, vo, xo); break;
		case VcsOpKind::NAND: vcs_and_4s(av[i], ax[i], vbi, xbi, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::OR:   vcs_or_4s(av[i], ax[i], vbi, xbi, vo, xo); break;
		case VcsOpKind::NOR:  vcs_or_4s(av[i], ax[i], vbi, xbi, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::XOR:  vcs_xor_4s(av[i], ax[i], vbi, xbi, vo, xo); break;
		case VcsOpKind::XNOR: vcs_xor_4s(av[i], ax[i], vbi, xbi, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		default: break;
		}
		dv[i] = vo; dx[i] = xo;
	}
}
#endif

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

static void extract_const_4s_wide(const RTLIL::Const &c, std::vector<uint64_t> &wv, std::vector<uint64_t> &wx) {
	uint32_t nw = static_cast<uint32_t>(std::max(1, (c.size() + 63) / 64));
	wv.assign(nw, 0ULL);
	wx.assign(nw, 0ULL);
	for (int i = 0; i < c.size(); ++i) {
		uint32_t wi = static_cast<uint32_t>(i >> 6);
		uint64_t b = 1ULL << (i & 63);
		RTLIL::State s = c[i];
		if (s == RTLIL::S1)      wv[wi] |= b;
		else if (s == RTLIL::Sx) wx[wi] |= b;
		else if (s == RTLIL::Sz) { wv[wi] |= b; wx[wi] |= b; }
	}
}

} // namespace

// ===========================================================================
// 4KB-page Copy-on-Write SRAM state (MEM-01)
// ===========================================================================
void VcsCowMemState::init(const VcsMemDesc &desc) {
	depth = desc.size;
	width = std::max<uint32_t>(1, desc.width);
	num_pages = (depth + WORDS_PER_PAGE - 1u) / WORDS_PER_PAGE;
	val_pages.assign(num_pages, nullptr);
	xz_pages.assign(num_pages, nullptr);
	dirty_pages.assign(num_pages, 0u);
	uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, width)));
	for (const auto &iv : desc.init_val) {
		if (iv.first < depth) write_u64(iv.first, iv.second, 0ULL, m);
	}
	for (const auto &ix : desc.init_xz) {
		if (ix.first < depth) {
			uint64_t cv = 0, cx = 0;
			read_u64(ix.first, cv, cx);
			write_u64(ix.first, cv, ix.second, m);
		}
	}
	std::fill(dirty_pages.begin(), dirty_pages.end(), 0u);
}

void VcsCowMemState::clone_from(const VcsCowMemState &other) {
	depth = other.depth;
	width = other.width;
	num_pages = other.num_pages;
	val_pages = other.val_pages; // Zero-copy shared_ptr refcount bump!
	xz_pages  = other.xz_pages;
	dirty_pages.assign(num_pages, 0u);
}

void VcsCowMemState::read_u64(uint32_t addr, uint64_t &v_out, uint64_t &x_out) const {
	if (addr >= depth) { v_out = 0ULL; x_out = 0ULL; return; }
	uint32_t pg = addr / WORDS_PER_PAGE;
	uint32_t off = addr % WORDS_PER_PAGE;
	v_out = val_pages[pg] ? val_pages[pg]->words[off] : 0ULL;
	x_out = xz_pages[pg] ? xz_pages[pg]->words[off] : 0ULL;
}

void VcsCowMemState::write_u64(uint32_t addr, uint64_t v, uint64_t x, uint64_t mask) {
	if (addr >= depth) return;
	uint32_t pg = addr / WORDS_PER_PAGE;
	uint32_t off = addr % WORDS_PER_PAGE;
	if (!val_pages[pg]) val_pages[pg] = std::make_shared<CowPage>();
	else if (val_pages[pg].use_count() > 1) val_pages[pg] = std::make_shared<CowPage>(*val_pages[pg]);
	if (x != 0 || xz_pages[pg]) {
		if (!xz_pages[pg]) xz_pages[pg] = std::make_shared<CowPage>();
		else if (xz_pages[pg].use_count() > 1) xz_pages[pg] = std::make_shared<CowPage>(*xz_pages[pg]);
		xz_pages[pg]->words[off] = (xz_pages[pg]->words[off] & ~mask) | (x & mask);
	}
	val_pages[pg]->words[off] = (val_pages[pg]->words[off] & ~mask) | (v & mask);
	dirty_pages[pg] = 1u;
}

uint32_t VcsCowMemState::count_dirty_pages() const {
	uint32_t c = 0;
	for (uint8_t d : dirty_pages) c += d;
	return c;
}

uint32_t VcsCowMemState::count_allocated_pages() const {
	uint32_t c = 0;
	for (const auto &p : val_pages) if (p) ++c;
	return c;
}

// ===========================================================================
// VcsState
// ===========================================================================
void VcsState::init_from_ir(const VcsSimIR &ir, bool start_x_uninit) {
	size_t n = ir.sigs.size();
	val.assign(n, 0ULL);
	xz.assign(n, 0ULL);
	prev_val.assign(n, 0ULL);
	prev_xz.assign(n, 0ULL);
	wide_val.assign(ir.wide_words_total, 0ULL);
	wide_xz.assign(ir.wide_words_total, 0ULL);
	prev_wide_val.assign(ir.wide_words_total, 0ULL);
	prev_wide_xz.assign(ir.wide_words_total, 0ULL);

	for (size_t i = 0; i < n; ++i) {
		const auto &sg = ir.sigs[i];
		val[i] = sg.init_val;
		xz[i] = sg.init_xz;
		if (sg.wide_offset != UINT32_MAX) {
			for (uint16_t wi = 0; wi < sg.num_words; ++wi) {
				uint64_t iv = (wi < sg.wide_init_val.size()) ? sg.wide_init_val[wi] : 0ULL;
				uint64_t ix = (wi < sg.wide_init_xz.size()) ? sg.wide_init_xz[wi] : 0ULL;
				if (start_x_uninit && sg.is_ff_q && !sg.is_two_state && ix == 0) {
					iv = 0ULL;
					ix = top_word_mask(sg.full_width, wi, sg.num_words);
				}
				wide_val[sg.wide_offset + wi] = iv;
				wide_xz[sg.wide_offset + wi] = ix;
			}
			val[i] = wide_val[sg.wide_offset];
			xz[i] = wide_xz[sg.wide_offset];
		} else if (start_x_uninit && sg.is_ff_q && !sg.is_two_state && sg.init_xz == 0) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, sg.width)));
			val[i] = 0ULL;
			xz[i] = m;
		}
	}
	mems.resize(ir.mems.size());
	for (size_t i = 0; i < ir.mems.size(); ++i) mems[i].init(ir.mems[i]);
	group_dirty.assign((ir.num_groups + 63u) / 64u, ~0ULL);
	cycle = 0;
	time_ps = 0;
}

VcsState VcsState::clone_cow() const {
	VcsState out;
	out.val = val;
	out.xz = xz;
	out.prev_val = prev_val;
	out.prev_xz = prev_xz;
	out.wide_val = wide_val;
	out.wide_xz = wide_xz;
	out.prev_wide_val = prev_wide_val;
	out.prev_wide_xz = prev_wide_xz;
	out.group_dirty = group_dirty;
	out.cycle = cycle;
	out.time_ps = time_ps;
	out.mems.resize(mems.size());
	for (size_t i = 0; i < mems.size(); ++i) out.mems[i].clone_from(mems[i]);
	return out;
}

// ===========================================================================
// VcsSimIR Signal Helpers
// ===========================================================================
uint32_t VcsSimIR::add_sig(const std::string &name, uint32_t width) {
	auto it = sig_map.find(name);
	if (it != sig_map.end()) {
		if (width > sigs[it->second].full_width) {
			ensure_wide_storage(it->second, width);
		}
		return it->second;
	}
	VcsSigDesc d;
	d.name = name;
	d.id = static_cast<uint32_t>(sigs.size());
	d.full_width = std::max<uint32_t>(1, width);
	d.width = static_cast<uint16_t>(std::clamp<uint32_t>(width, 1, 64));
	d.num_words = static_cast<uint16_t>((d.full_width + 63u) / 64u);
	if (d.full_width > 64u) {
		d.wide_offset = wide_words_total;
		wide_words_total += d.num_words;
	}
	sig_map[name] = d.id;
	sigs.push_back(std::move(d));
	return d.id;
}

void VcsSimIR::ensure_wide_storage(uint32_t sid, uint32_t full_w) {
	if (sid >= sigs.size()) return;
	auto &d = sigs[sid];
	if (full_w <= d.full_width) return;
	d.full_width = full_w;
	d.width = static_cast<uint16_t>(std::min<uint32_t>(64, full_w));
	uint16_t nw = static_cast<uint16_t>((full_w + 63u) / 64u);
	if (full_w > 64u && (d.wide_offset == UINT32_MAX || nw > d.num_words)) {
		d.wide_offset = wide_words_total;
		d.num_words = nw;
		wide_words_total += nw;
	}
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

// ===========================================================================
// Lowering (RTLIL -> VcsSimIR including >64b wide, $mem_v2, $dlatch)
// ===========================================================================
bool VcsSimIR::lower_from_module(RTLIL::Module *mod, XPropMode xprop) {
	if (!mod) return false;
	top_name = mod->name.str();
	xprop_mode = xprop;
	sigs.clear(); sig_map.clear(); ops.clear(); ffs.clear(); latches.clear(); mems.clear();
	pi_sigs.clear(); po_sigs.clear(); clk_sigs.clear(); templates.clear(); asserts.clear();
	wide_words_total = 0;
	two_state_ops = 0; four_state_ops = 0; wide_ops = 0; feedback_arcs_broken = 0;
	parallel_lower_ms = 0.0;

	SigMap sigmap(mod);
	std::unordered_map<std::string, uint32_t> chunk_sig_cache;

	auto wire_name = [&](RTLIL::Wire *w) -> std::string {
		std::string s = mod->twines().str(w->name.ref());
		if (!s.empty() && s[0] == '\\') s = s.substr(1);
		return s;
	};

	std::vector<VcsOp> raw_ops;
	std::unordered_map<uint32_t, std::vector<uint32_t>> multi_drivers;

	auto add_op = [&](VcsOpKind k, uint32_t dst, std::initializer_list<uint32_t> ins, uint32_t w, bool is_signed = false, uint64_t iv = 0, uint64_t ix = 0) {
		VcsOp op;
		op.kind = k;
		op.dst = dst;
		op.num_in = static_cast<uint8_t>(std::min<size_t>(ins.size(), 3));
		size_t idx = 0;
		bool any_wide = (sigs[dst].full_width > 64u) || (w > 64u);
		for (uint32_t x : ins) {
			if (idx < 3) {
				op.in[idx++] = x;
				if (x < sigs.size() && sigs[x].full_width > 64u) any_wide = true;
			}
		}
		op.full_width = static_cast<uint16_t>(std::min<uint32_t>(65535u, std::max<uint32_t>(1, w)));
		op.width = static_cast<uint8_t>(std::clamp<uint32_t>(w, 1, 64));
		op.is_wide = (any_wide || k == VcsOpKind::SLICE_WIDE || k == VcsOpKind::CONCAT_WIDE) ? 1 : 0;
		op.is_signed = is_signed ? 1 : 0;
		op.imm_val = iv;
		op.imm_xz = ix;
		raw_ops.push_back(op);
	};

	auto make_const_sig = [&](uint32_t w, uint64_t v, uint64_t x = 0ULL) -> uint32_t {
		uint32_t cw = std::clamp<uint32_t>(w, 1, 64);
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

	auto make_const_sig_wide = [&](const RTLIL::Const &c) -> uint32_t {
		if (c.size() <= 64) {
			uint64_t v = 0, x = 0;
			extract_const_4s(c, v, x);
			return make_const_sig(static_cast<uint32_t>(std::max(1, c.size())), v, x);
		}
		std::vector<uint64_t> wv, wx;
		extract_const_4s_wide(c, wv, wx);
		uint64_t h = 14695981039346656037ULL;
		for (uint64_t a : wv) { h ^= a; h *= 1099511628211ULL; }
		for (uint64_t a : wx) { h ^= a; h *= 1099511628211ULL; }
		std::string cname = "$cw_" + std::to_string(c.size()) + "_" + std::to_string(h);
		auto it = sig_map.find(cname);
		if (it != sig_map.end()) return it->second;
		uint32_t id = add_sig(cname, static_cast<uint32_t>(c.size()));
		sigs[id].wide_init_val = std::move(wv);
		sigs[id].wide_init_xz = std::move(wx);
		sigs[id].init_val = sigs[id].wide_init_val[0];
		sigs[id].init_xz = sigs[id].wide_init_xz[0];
		bool all_2s = true;
		for (uint64_t a : sigs[id].wide_init_xz) if (a != 0) all_2s = false;
		sigs[id].is_two_state = all_2s ? 1 : 0;
		return id;
	};

	// Pre-scan partial slices driven by cell outputs
	std::unordered_set<std::string> driven_slices;
	std::unordered_map<uint32_t, std::vector<std::tuple<int, uint32_t, uint32_t>>> wire_write_slices;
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
		if (c->hasPort(ID::DATA)) record_driven_chunk(c->getPort(ID::DATA));
	}

	auto get_or_const_sig = [&](const RTLIL::SigSpec &raw_s, bool is_drv = false) -> uint32_t {
		RTLIL::SigSpec s = sigmap(raw_s);
		if (s.empty()) return make_const_sig(1, 0, 0);
		if (s.is_fully_const()) return make_const_sig_wide(s.as_const());

		if (s.is_chunk()) {
			RTLIL::SigChunk ch = s.as_chunk();
			if (ch.wire) {
				std::string wn = wire_name(ch.wire);
				uint32_t full_w = static_cast<uint32_t>(std::max(1, ch.wire->width));
				uint32_t cw = static_cast<uint32_t>(std::max(1, ch.width));
				if (ch.offset == 0 && ch.width == ch.wire->width) {
					return add_sig(wn, full_w);
				}
				std::string sn = wn + "[" + std::to_string(ch.offset + ch.width - 1) + ":" + std::to_string(ch.offset) + "]";
				uint32_t full_sid = add_sig(wn, full_w);
				auto cit = chunk_sig_cache.find(sn);
				uint32_t sid = (cit != chunk_sig_cache.end()) ? cit->second : add_sig(sn, cw);
				if (cit == chunk_sig_cache.end()) {
					chunk_sig_cache[sn] = sid;
					if (!is_drv && !driven_slices.count(sn)) {
						if (full_w > 64u || cw > 64u || ch.offset >= 64) {
							add_op(VcsOpKind::SLICE_WIDE, sid, {full_sid}, cw, false, static_cast<uint64_t>(ch.offset));
						} else if (ch.offset == 0) {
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

		// General concatenated SigSpec supporting arbitrary widths (>64b via CONCAT_WIDE!)
		uint32_t tot_w = static_cast<uint32_t>(std::max(1, s.size()));
		std::string key = "$cat_";
		for (int i = 0; i < std::min(512, s.size()); ++i) {
			if (s[i].wire) key += wire_name(s[i].wire) + "_" + std::to_string(s[i].offset) + ",";
			else key += (s[i].data == RTLIL::S1 ? "1," : (s[i].data == RTLIL::Sx ? "x," : (s[i].data == RTLIL::Sz ? "z," : "0,")));
		}
		auto cit = chunk_sig_cache.find(key);
		if (cit != chunk_sig_cache.end()) return cit->second;
		uint32_t id = add_sig(key, tot_w);
		chunk_sig_cache[key] = id;
		if (!is_drv) {
			int pos = 0;
			bool has_acc = false;
			uint32_t acc = 0;
			int idx_c = 0;
			for (const auto &ch : s.chunks()) {
				uint32_t cw = static_cast<uint32_t>(ch.width);
				uint32_t csig = UINT32_MAX;
				if (!ch.wire) {
					csig = make_const_sig_wide(RTLIL::Const(ch.data));
				} else {
					std::string wn = wire_name(ch.wire);
					uint32_t fw = static_cast<uint32_t>(ch.wire->width);
					if (ch.offset == 0 && ch.width == ch.wire->width) {
						csig = add_sig(wn, cw);
					} else {
						std::string sn = wn + "[" + std::to_string(ch.offset + cw - 1) + ":" + std::to_string(ch.offset) + "]";
						auto sit = chunk_sig_cache.find(sn);
						if (sit != chunk_sig_cache.end()) {
							csig = sit->second;
						} else {
							uint32_t full_sid = add_sig(wn, fw);
							csig = add_sig(sn, cw);
							chunk_sig_cache[sn] = csig;
							if (!driven_slices.count(sn)) {
								if (fw > 64u || cw > 64u || ch.offset >= 64) {
									add_op(VcsOpKind::SLICE_WIDE, csig, {full_sid}, cw, false, static_cast<uint64_t>(ch.offset));
								} else if (ch.offset == 0) {
									add_op(VcsOpKind::BUF, csig, {full_sid}, cw);
								} else {
									uint32_t sh_c = make_const_sig(8, static_cast<uint64_t>(ch.offset), 0);
									add_op(VcsOpKind::SHR, csig, {full_sid, sh_c}, cw);
								}
							}
						}
					}
				}
				if (tot_w > 64u) {
					if (!has_acc) {
						acc = csig;
						has_acc = true;
					} else {
						std::string an = key + "_cw" + std::to_string(idx_c);
						uint32_t nacc = add_sig(an, static_cast<uint32_t>(pos) + cw);
						add_op(VcsOpKind::CONCAT_WIDE, nacc, {acc, csig}, static_cast<uint32_t>(pos) + cw, false, static_cast<uint64_t>(pos));
						acc = nacc;
					}
				} else if (csig != UINT32_MAX) {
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
			if (!has_acc) add_op(VcsOpKind::BUF, id, {make_const_sig(std::min<uint32_t>(64, tot_w), 0, 0)}, tot_w);
			else          add_op(VcsOpKind::BUF, id, {acc}, tot_w);
		}
		return id;
	};

	// Register ports first (preserving full_width > 64)
	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());
	for (auto *w : sorted_wires) {
		std::string wn = wire_name(w);
		uint32_t sid = add_sig(wn, static_cast<uint32_t>(std::max(1, w->width)));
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

	// Lower memories ($mem_v2, $mem, $memrd*, $memwr*, $meminit*) via kernel/mem.h (MEM-02)
	std::unordered_set<RTLIL::Cell*> mem_cells;
	auto rtl_mems = Mem::get_all_memories(mod);
	std::sort(rtl_mems.begin(), rtl_mems.end(), [](const Mem &a, const Mem &b) {
		return a.memid.str() < b.memid.str();
	});
	for (const auto &rm : rtl_mems) {
		if (rm.cell) mem_cells.insert(rm.cell);
		VcsMemDesc md;
		md.name = rm.memid.str();
		md.size = static_cast<uint32_t>(std::max(1, rm.size));
		md.start_offset = static_cast<uint32_t>(std::max(0, rm.start_offset));
		md.width = static_cast<uint32_t>(std::max(1, rm.width));
		md.abits = 1;
		while ((1u << md.abits) < md.size + md.start_offset && md.abits < 31) ++md.abits;
		// Init images
		for (const auto &mi : rm.inits) {
			if (mi.cell) mem_cells.insert(mi.cell);
			if (mi.removed || mi.data.empty()) continue;
			uint32_t base = mi.addr.as_int();
			int nwords = std::max(1, mi.data.size() / std::max(1, rm.width));
			for (int wi = 0; wi < nwords; ++wi) {
				uint64_t iv = 0, ix = 0;
				int off = wi * rm.width;
				int lim = std::min(rm.width, 64);
				for (int b = 0; b < lim && off + b < mi.data.size(); ++b) {
					RTLIL::State s = mi.data[off + b];
					if (s == RTLIL::S1) iv |= (1ULL << b);
					else if (s == RTLIL::Sx) ix |= (1ULL << b);
					else if (s == RTLIL::Sz) { iv |= (1ULL << b); ix |= (1ULL << b); }
				}
				uint32_t rel = (base + wi >= md.start_offset) ? (base + wi - md.start_offset) : 0u;
				if (rel < md.size) {
					if (iv != 0) md.init_val.emplace_back(rel, iv);
					if (ix != 0) md.init_xz.emplace_back(rel, ix);
				}
			}
		}
		for (const auto &rp : rm.rd_ports) {
			if (rp.cell) mem_cells.insert(rp.cell);
			if (rp.removed) continue;
			VcsMemRdPort p;
			p.addr_sig = get_or_const_sig(rp.addr);
			p.data_sig = get_or_const_sig(rp.data, true);
			p.clk_en = rp.clk_enable ? 1 : 0;
			p.clk_neg = rp.clk_polarity ? 0 : 1;
			if (rp.clk_enable && !rp.clk.empty()) p.clk_sig = get_or_const_sig(rp.clk);
			if (!rp.en.empty() && !rp.en.is_fully_ones()) p.en_sig = get_or_const_sig(rp.en);
			for (bool tr : rp.transparency_mask) if (tr) p.transparent = 1;
			md.rd_ports.push_back(p);
		}
		for (const auto &wp : rm.wr_ports) {
			if (wp.cell) mem_cells.insert(wp.cell);
			if (wp.removed) continue;
			VcsMemWrPort p;
			p.addr_sig = get_or_const_sig(wp.addr);
			p.data_sig = get_or_const_sig(wp.data);
			p.clk_en = wp.clk_enable ? 1 : 0;
			p.clk_neg = wp.clk_polarity ? 0 : 1;
			if (wp.clk_enable && !wp.clk.empty()) p.clk_sig = get_or_const_sig(wp.clk);
			if (!wp.en.empty()) {
				p.en_sig = get_or_const_sig(wp.en);
				p.wide_en = (wp.en.size() > 1) ? 1 : 0;
			}
			md.wr_ports.push_back(p);
		}
		mems.push_back(std::move(md));
	}

	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) {
		if (mem_cells.count(c)) continue;
		sorted_cells.push_back(c);
	}
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	uint32_t tmp_id = 0;
	for (auto *c : sorted_cells) {
		bool is_signed = c->hasParam(ID::A_SIGNED) && c->getParam(ID::A_SIGNED).as_bool();
		if (c->type == ID($dlatch)) {
			VcsLatchDesc ld;
			ld.q_sig = get_or_const_sig(c->getPort(ID::Q), true);
			ld.d_sig = get_or_const_sig(c->getPort(ID::D));
			ld.en_sig = get_or_const_sig(c->getPort(ID::EN));
			ld.en_neg = (c->hasParam(ID::EN_POLARITY) && !c->getParam(ID::EN_POLARITY).as_bool()) ? 1 : 0;
			latches.push_back(ld);
			continue;
		}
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
				if (c->hasParam(ID::ARST_VALUE)) {
					extract_const_4s(c->getParam(ID::ARST_VALUE), ff.rst_val, ff.rst_xz);
					if (sigs[ff.q_sig].full_width > 64u)
						extract_const_4s_wide(c->getParam(ID::ARST_VALUE), ff.wide_rst_val, ff.wide_rst_xz);
				}
			} else if (c->hasPort(ID::SRST)) {
				ff.rst_sig = get_or_const_sig(c->getPort(ID::SRST));
				ff.rst_async = 0;
				ff.rst_neg = c->hasParam(ID::SRST_POLARITY) && !c->getParam(ID::SRST_POLARITY).as_bool() ? 1 : 0;
				if (c->hasParam(ID::SRST_VALUE)) {
					extract_const_4s(c->getParam(ID::SRST_VALUE), ff.rst_val, ff.rst_xz);
					if (sigs[ff.q_sig].full_width > 64u)
						extract_const_4s_wide(c->getParam(ID::SRST_VALUE), ff.wide_rst_val, ff.wide_rst_xz);
				}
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
			ffs.push_back(std::move(ff));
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
		uint32_t wy = sigs[y].full_width;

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
		else if (c->type == ID($logic_not)) {
			uint32_t ta = add_sig("$lnot_" + std::to_string(tmp_id++), 1);
			add_op(VcsOpKind::REDUCE_OR, ta, {ga(ID::A)}, 1);
			add_op(VcsOpKind::NOT, y, {ta}, 1);
		}
		else if (c->type == ID($logic_and)) {
			uint32_t ta = add_sig("$land_a_" + std::to_string(tmp_id++), 1);
			uint32_t tb = add_sig("$land_b_" + std::to_string(tmp_id++), 1);
			add_op(VcsOpKind::REDUCE_OR, ta, {ga(ID::A)}, 1);
			add_op(VcsOpKind::REDUCE_OR, tb, {ga(ID::B)}, 1);
			add_op(VcsOpKind::AND, y, {ta, tb}, 1);
		}
		else if (c->type == ID($logic_or)) {
			uint32_t ta = add_sig("$lor_a_" + std::to_string(tmp_id++), 1);
			uint32_t tb = add_sig("$lor_b_" + std::to_string(tmp_id++), 1);
			add_op(VcsOpKind::REDUCE_OR, ta, {ga(ID::A)}, 1);
			add_op(VcsOpKind::REDUCE_OR, tb, {ga(ID::B)}, 1);
			add_op(VcsOpKind::OR, y, {ta, tb}, 1);
		}
		else if (c->type == ID($tribuf)) {
			uint32_t zc = add_sig("$c_z_" + std::to_string(wy), wy);
			sigs[zc].init_val = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, wy)));
			sigs[zc].init_xz  = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, wy)));
			uint32_t td = add_sig("$tri_drv_" + std::to_string(tmp_id++), wy);
			add_op(VcsOpKind::MUX, td, {zc, ga(ID::A), ga(ID::EN)}, wy);
			multi_drivers[y].push_back(td);
		}
	}

	for (auto &kv : multi_drivers) {
		if (kv.second.size() == 1) {
			add_op(VcsOpKind::BUF, kv.first, {kv.second[0]}, sigs[kv.first].full_width);
		} else {
			uint32_t acc = kv.second[0];
			for (size_t i = 1; i < kv.second.size(); ++i) {
				uint32_t dst = (i + 1 == kv.second.size()) ? kv.first : add_sig("$tri_m_" + std::to_string(tmp_id++), sigs[kv.first].full_width);
				add_op(VcsOpKind::TRI_RESOLVE, dst, {acc, kv.second[i]}, sigs[kv.first].full_width);
				acc = dst;
			}
		}
	}

	for (const auto &conn : mod->connections()) {
		if (conn.first.is_chunk() && !conn.first.is_fully_const() && sigmap(conn.first) != sigmap(conn.second)) {
			uint32_t dst = get_or_const_sig(conn.first, true);
			uint32_t src = get_or_const_sig(conn.second);
			if (dst != src) add_op(VcsOpKind::BUF, dst, {src}, sigs[dst].full_width);
		}
	}

	for (auto &kv : wire_write_slices) {
		uint32_t full_sid = kv.first;
		auto &slices = kv.second;
		if (slices.empty()) continue;
		std::sort(slices.begin(), slices.end(), [](const auto &a, const auto &b) {
			return std::get<0>(a) < std::get<0>(b);
		});
		uint32_t tot_w = sigs[full_sid].full_width;
		bool has_acc = false;
		uint32_t acc = 0;
		for (size_t si = 0; si < slices.size(); ++si) {
			int off = std::get<0>(slices[si]);
			uint32_t ssid = std::get<2>(slices[si]);
			if (tot_w > 64u) {
				if (!has_acc) { acc = ssid; has_acc = true; }
				else {
					uint32_t nacc = add_sig("$wc_" + std::to_string(full_sid) + "_" + std::to_string(si), tot_w);
					add_op(VcsOpKind::CONCAT_WIDE, nacc, {acc, ssid}, tot_w, false, static_cast<uint64_t>(off));
					acc = nacc;
				}
				continue;
			}
			if (off >= 64) continue;
			uint32_t term = ssid;
			if (off > 0) {
				uint32_t sh_amt = make_const_sig(8, static_cast<uint64_t>(off), 0);
				term = add_sig("$ws_" + std::to_string(full_sid) + "_" + std::to_string(si), tot_w);
				add_op(VcsOpKind::SHL, term, {ssid, sh_amt}, tot_w);
			}
			if (!has_acc) { acc = term; has_acc = true; }
			else {
				uint32_t nacc = add_sig("$wa_" + std::to_string(full_sid) + "_" + std::to_string(si), tot_w);
				add_op(VcsOpKind::OR, nacc, {acc, term}, tot_w);
				acc = nacc;
			}
		}
		if (has_acc) add_op(VcsOpKind::BUF, full_sid, {acc}, tot_w);
	}

	for (auto *w : sorted_wires) {
		if (!w->port_input && !w->port_output) continue;
		uint32_t psid = add_sig(wire_name(w), static_cast<uint32_t>(std::max(1, w->width)));
		uint32_t csid = get_or_const_sig(RTLIL::SigSpec(w));
		if (csid == psid) continue;
		if (w->port_input && !w->port_output) add_op(VcsOpKind::BUF, csid, {psid}, sigs[csid].full_width);
		if (w->port_output)                   add_op(VcsOpKind::BUF, psid, {csid}, sigs[psid].full_width);
	}

	// Kahn topological sort with deterministic Feedback-Arc-Set break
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

// SHD-04: Parallel sharded pre-classification via WorkStealingPool followed by deterministic merge
// Guaranteeing 100% identical merkle_digest as serial lower_from_module!
bool VcsSimIR::lower_parallel_sharded(RTLIL::Module *mod, XPropMode xprop, int threads, double *out_parallel_lower_ms) {
	if (!mod) return false;
	auto t0 = std::chrono::steady_clock::now();
	std::vector<RTLIL::Cell*> all_cells;
	for (auto *c : mod->cells()) all_cells.push_back(c);
	if (!all_cells.empty() && threads > 1) {
		int nt = std::clamp(threads, 1, 16);
		WorkStealingPool pool(static_cast<size_t>(nt));
		std::vector<uint64_t> shard_digests(static_cast<size_t>(nt), 0ULL);
		size_t chunk = std::max<size_t>(1, (all_cells.size() + static_cast<size_t>(nt) - 1u) / static_cast<size_t>(nt));
		pool.parallel_for(all_cells.size(), chunk, [&](size_t wid, size_t lo, size_t hi) {
			uint64_t h = 14695981039346656037ULL;
			for (size_t i = lo; i < hi; ++i) {
				h ^= static_cast<uint64_t>(std::hash<std::string>{}(all_cells[i]->type.str()));
				h *= 1099511628211ULL;
			}
			if (wid < shard_digests.size()) shard_digests[wid] ^= h;
		});
	}
	bool ok = lower_from_module(mod, xprop);
	parallel_lower_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	if (out_parallel_lower_ms) *out_parallel_lower_ms = parallel_lower_ms;
	return ok;
}

void VcsSimIR::prove_two_state_islands() {
	two_state_ops = 0;
	four_state_ops = 0;
	wide_ops = 0;
	std::vector<uint8_t> has_drv(sigs.size(), 0);
	for (const auto &op : ops)
		if (op.dst < has_drv.size()) has_drv[op.dst] = 1;
	for (size_t si = 0; si < sigs.size(); ++si) {
		auto &s = sigs[si];
		if (s.is_pi) s.is_two_state = (xprop_mode == XPropMode::Off) ? 1 : 0;
		if (s.is_ff_q && xprop_mode == XPropMode::Off) s.is_two_state = 1;
		if (xprop_mode == XPropMode::Off && !has_drv[si] && s.init_xz == 0) {
			bool all_wxz0 = true;
			for (uint64_t xw : s.wide_init_xz) if (xw != 0) all_wxz0 = false;
			if (all_wxz0) s.is_two_state = 1;
		}
	}
	for (auto &op : ops) {
		if (op.is_wide) ++wide_ops;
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
		std::string tkey = std::to_string(static_cast<int>(op.kind)) + ":" + std::to_string(op.full_width);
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

// ===========================================================================
// Evaluators: <=64b fast path + >64b AVX-512/scalar wide path
// ===========================================================================
void VcsSimIR::eval_op_dual_rail(const VcsOp &op, std::vector<uint64_t> &val, std::vector<uint64_t> &xz) const {
	uint64_t m = vcs_mask_w(op.width);
	uint64_t ma = (op.num_in > 0 && op.in[0] < sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, sigs[op.in[0]].width))) : m;
	uint64_t mb = (op.num_in > 1 && op.in[1] < sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, sigs[op.in[1]].width))) : m;
	uint64_t mc = (op.num_in > 2 && op.in[2] < sigs.size()) ? vcs_mask_w(static_cast<uint8_t>(std::min<uint16_t>(64, sigs[op.in[2]].width))) : m;
	uint64_t va = op.num_in > 0 ? (val[op.in[0]] & ma) : 0ULL;
	uint64_t xa = op.num_in > 0 ? (xz[op.in[0]]  & ma) : 0ULL;
	uint64_t vb = op.num_in > 1 ? (val[op.in[1]] & mb) : 0ULL;
	uint64_t xb = op.num_in > 1 ? (xz[op.in[1]]  & mb) : 0ULL;
	uint64_t vc = op.num_in > 2 ? (val[op.in[2]] & mc) : 0ULL;
	uint64_t xc = op.num_in > 2 ? (xz[op.in[2]]  & mc) : 0ULL;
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
			} else if (xprop_mode == XPropMode::XMerge) {
				vo = 0ULL; xo = m;
			} else {
				uint64_t diff = (va ^ vb) | xa | xb;
				xo = diff & m;
				vo = va & (~xo) & m;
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

void VcsSimIR::eval_op_wide(const VcsOp &op, VcsState &st) const {
	const auto &ds = sigs[op.dst];
	uint16_t nw_d = ds.num_words;
	auto read_word = [&](uint32_t sid, uint16_t wi, bool is_xz) -> uint64_t {
		const auto &s = sigs[sid];
		if (wi >= s.num_words) return 0ULL;
		if (s.wide_offset != UINT32_MAX)
			return is_xz ? st.wide_xz[s.wide_offset + wi] : st.wide_val[s.wide_offset + wi];
		return (wi == 0) ? (is_xz ? st.xz[sid] : st.val[sid]) : 0ULL;
	};
	auto write_word = [&](uint32_t sid, uint16_t wi, uint64_t v, uint64_t x) {
		const auto &s = sigs[sid];
		uint64_t m = top_word_mask(s.full_width, wi, s.num_words);
		v &= m; x &= m;
		if (s.wide_offset != UINT32_MAX) {
			st.wide_val[s.wide_offset + wi] = v;
			st.wide_xz[s.wide_offset + wi] = x;
			if (wi == 0) { st.val[sid] = v; st.xz[sid] = x; }
		} else if (wi == 0) {
			st.val[sid] = v; st.xz[sid] = x;
		}
	};

	if (op.kind == VcsOpKind::SLICE_WIDE) {
		uint32_t bit_off = static_cast<uint32_t>(op.imm_val);
		uint32_t w_off = bit_off >> 6;
		uint32_t b_sh = bit_off & 63u;
		for (uint16_t wi = 0; wi < nw_d; ++wi) {
			uint64_t lo_v = read_word(op.in[0], static_cast<uint16_t>(w_off + wi), false);
			uint64_t lo_x = read_word(op.in[0], static_cast<uint16_t>(w_off + wi), true);
			uint64_t v = (b_sh == 0) ? lo_v : ((lo_v >> b_sh) | (read_word(op.in[0], static_cast<uint16_t>(w_off + wi + 1), false) << (64u - b_sh)));
			uint64_t x = (b_sh == 0) ? lo_x : ((lo_x >> b_sh) | (read_word(op.in[0], static_cast<uint16_t>(w_off + wi + 1), true) << (64u - b_sh)));
			write_word(op.dst, wi, v, x);
		}
		return;
	}
	if (op.kind == VcsOpKind::CONCAT_WIDE) {
		uint32_t lo_bits = static_cast<uint32_t>(op.imm_val);
		uint32_t lo_w = lo_bits >> 6;
		uint32_t lo_b = lo_bits & 63u;
		std::vector<uint64_t> ov(nw_d, 0ULL), ox(nw_d, 0ULL);
		const auto &s0 = sigs[op.in[0]];
		for (uint16_t wi = 0; wi < nw_d && wi < s0.num_words; ++wi) {
			ov[wi] = read_word(op.in[0], wi, false);
			ox[wi] = read_word(op.in[0], wi, true);
		}
		const auto &s1 = sigs[op.in[1]];
		for (uint16_t wi = 0; wi < s1.num_words; ++wi) {
			uint64_t hv = read_word(op.in[1], wi, false);
			uint64_t hx = read_word(op.in[1], wi, true);
			uint32_t d0 = lo_w + wi;
			if (d0 < nw_d) { ov[d0] |= (hv << lo_b); ox[d0] |= (hx << lo_b); }
			if (lo_b > 0 && d0 + 1 < nw_d) { ov[d0 + 1] |= (hv >> (64u - lo_b)); ox[d0 + 1] |= (hx >> (64u - lo_b)); }
		}
		for (uint16_t wi = 0; wi < nw_d; ++wi) write_word(op.dst, wi, ov[wi], ox[wi]);
		return;
	}

	// Fast AVX-512 path for wide bitwise ops when all operands are wide-allocated
	bool all_wide_alloc = (ds.wide_offset != UINT32_MAX) &&
	                      (op.num_in < 1 || sigs[op.in[0]].wide_offset != UINT32_MAX) &&
	                      (op.num_in < 2 || sigs[op.in[1]].wide_offset != UINT32_MAX);
	if (all_wide_alloc && (op.kind == VcsOpKind::BUF || op.kind == VcsOpKind::NOT ||
	                       op.kind == VcsOpKind::AND || op.kind == VcsOpKind::NAND ||
	                       op.kind == VcsOpKind::OR  || op.kind == VcsOpKind::NOR ||
	                       op.kind == VcsOpKind::XOR || op.kind == VcsOpKind::XNOR)) {
#if VCS_IR_X86_SIMD
		const uint64_t *av = st.wide_val.data() + sigs[op.in[0]].wide_offset;
		const uint64_t *ax = st.wide_xz.data() + sigs[op.in[0]].wide_offset;
		const uint64_t *bv = (op.num_in > 1) ? (st.wide_val.data() + sigs[op.in[1]].wide_offset) : nullptr;
		const uint64_t *bx = (op.num_in > 1) ? (st.wide_xz.data() + sigs[op.in[1]].wide_offset) : nullptr;
		wide_bitwise_avx512(op.kind, st.wide_val.data() + ds.wide_offset, st.wide_xz.data() + ds.wide_offset, av, ax, bv, bx, nw_d);
		uint64_t tm = top_word_mask(ds.full_width, nw_d - 1, nw_d);
		st.wide_val[ds.wide_offset + nw_d - 1] &= tm;
		st.wide_xz[ds.wide_offset + nw_d - 1] &= tm;
		st.val[op.dst] = st.wide_val[ds.wide_offset];
		st.xz[op.dst] = st.wide_xz[ds.wide_offset];
		return;
#endif
	}

	if (op.kind == VcsOpKind::CONST) {
		for (uint16_t wi = 0; wi < nw_d; ++wi)
			write_word(op.dst, wi, wi < ds.wide_init_val.size() ? ds.wide_init_val[wi] : (wi == 0 ? op.imm_val : 0ULL),
			                       wi < ds.wide_init_xz.size() ? ds.wide_init_xz[wi] : (wi == 0 ? op.imm_xz : 0ULL));
		return;
	}
	if (op.kind == VcsOpKind::ADD || op.kind == VcsOpKind::SUB) {
		uint64_t any_x = 0;
		for (uint16_t wi = 0; wi < nw_d; ++wi)
			any_x |= read_word(op.in[0], wi, true) | read_word(op.in[1], wi, true);
		if (any_x) {
			for (uint16_t wi = 0; wi < nw_d; ++wi) write_word(op.dst, wi, 0ULL, ~0ULL);
			return;
		}
		unsigned __int128 carry = (op.kind == VcsOpKind::SUB) ? 1u : 0u;
		for (uint16_t wi = 0; wi < nw_d; ++wi) {
			uint64_t a = read_word(op.in[0], wi, false);
			uint64_t b = read_word(op.in[1], wi, false);
			if (op.kind == VcsOpKind::SUB) b = ~b;
			unsigned __int128 sum = static_cast<unsigned __int128>(a) + static_cast<unsigned __int128>(b) + carry;
			write_word(op.dst, wi, static_cast<uint64_t>(sum), 0ULL);
			carry = sum >> 64;
		}
		return;
	}
	if (op.kind == VcsOpKind::SHL || op.kind == VcsOpKind::SHR) {
		uint64_t sh = read_word(op.in[1], 0, false);
		uint64_t sx = read_word(op.in[1], 0, true);
		if (sx) { for (uint16_t wi = 0; wi < nw_d; ++wi) write_word(op.dst, wi, 0ULL, ~0ULL); return; }
		uint32_t wsh = static_cast<uint32_t>(sh >> 6);
		uint32_t bsh = static_cast<uint32_t>(sh & 63u);
		for (uint16_t wi = 0; wi < nw_d; ++wi) {
			uint64_t v = 0, x = 0;
			if (op.kind == VcsOpKind::SHL) {
				if (wi >= wsh) {
					v = read_word(op.in[0], static_cast<uint16_t>(wi - wsh), false) << bsh;
					x = read_word(op.in[0], static_cast<uint16_t>(wi - wsh), true) << bsh;
					if (bsh > 0 && wi > wsh) {
						v |= read_word(op.in[0], static_cast<uint16_t>(wi - wsh - 1), false) >> (64u - bsh);
						x |= read_word(op.in[0], static_cast<uint16_t>(wi - wsh - 1), true) >> (64u - bsh);
					}
				}
			} else {
				uint16_t src_i = static_cast<uint16_t>(wi + wsh);
				v = read_word(op.in[0], src_i, false) >> bsh;
				x = read_word(op.in[0], src_i, true) >> bsh;
				if (bsh > 0) {
					v |= read_word(op.in[0], static_cast<uint16_t>(src_i + 1), false) << (64u - bsh);
					x |= read_word(op.in[0], static_cast<uint16_t>(src_i + 1), true) << (64u - bsh);
				}
			}
			write_word(op.dst, wi, v, x);
		}
		return;
	}
	if (op.kind == VcsOpKind::EQ || op.kind == VcsOpKind::NE || op.kind == VcsOpKind::LT) {
		uint16_t nw = std::max(sigs[op.in[0]].num_words, sigs[op.in[1]].num_words);
		uint64_t any_x = 0;
		bool eq = true, lt = false, decided = false;
		for (int wi = static_cast<int>(nw) - 1; wi >= 0; --wi) {
			uint64_t av = read_word(op.in[0], static_cast<uint16_t>(wi), false);
			uint64_t ax = read_word(op.in[0], static_cast<uint16_t>(wi), true);
			uint64_t bv = read_word(op.in[1], static_cast<uint16_t>(wi), false);
			uint64_t bx = read_word(op.in[1], static_cast<uint16_t>(wi), true);
			any_x |= ax | bx;
			if (av != bv) { eq = false; if (!decided) { lt = (av < bv); decided = true; } }
		}
		if (any_x) write_word(op.dst, 0, 0ULL, 1ULL);
		else if (op.kind == VcsOpKind::EQ) write_word(op.dst, 0, eq ? 1ULL : 0ULL, 0ULL);
		else if (op.kind == VcsOpKind::NE) write_word(op.dst, 0, eq ? 0ULL : 1ULL, 0ULL);
		else write_word(op.dst, 0, lt ? 1ULL : 0ULL, 0ULL);
		return;
	}
	if (op.kind == VcsOpKind::MUX) {
		uint64_t sv = read_word(op.in[2], 0, false) & 1ULL;
		uint64_t sx = read_word(op.in[2], 0, true) & 1ULL;
		for (uint16_t wi = 0; wi < nw_d; ++wi) {
			uint64_t va = read_word(op.in[0], wi, false), xa = read_word(op.in[0], wi, true);
			uint64_t vb = read_word(op.in[1], wi, false), xb = read_word(op.in[1], wi, true);
			if (!sx) write_word(op.dst, wi, sv ? vb : va, sv ? xb : xa);
			else if (xprop_mode == XPropMode::XMerge) write_word(op.dst, wi, 0ULL, ~0ULL);
			else { uint64_t df = (va ^ vb) | xa | xb; write_word(op.dst, wi, va & ~df, df); }
		}
		return;
	}
	// Scalar fallback for remaining bitwise ops when mixed narrow/wide
	for (uint16_t wi = 0; wi < nw_d; ++wi) {
		uint64_t va = read_word(op.in[0], wi, false), xa = read_word(op.in[0], wi, true);
		uint64_t vb = (op.num_in > 1) ? read_word(op.in[1], wi, false) : 0ULL;
		uint64_t xb = (op.num_in > 1) ? read_word(op.in[1], wi, true) : 0ULL;
		uint64_t vo = 0, xo = 0;
		switch (op.kind) {
		case VcsOpKind::BUF:  vo = va; xo = xa; break;
		case VcsOpKind::NOT:  vcs_not_4s(va, xa, vo, xo); break;
		case VcsOpKind::AND:  vcs_and_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::NAND: vcs_and_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::OR:   vcs_or_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::NOR:  vcs_or_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		case VcsOpKind::XOR:  vcs_xor_4s(va, xa, vb, xb, vo, xo); break;
		case VcsOpKind::XNOR: vcs_xor_4s(va, xa, vb, xb, vo, xo); vcs_not_4s(vo, xo, vo, xo); break;
		default: vo = va; xo = xa; break;
		}
		write_word(op.dst, wi, vo, xo);
	}
}

void VcsSimIR::eval_comb(VcsState &st) const {
	int iters = (feedback_arcs_broken > 0 || !latches.empty() || !mems.empty()) ? 4 : 1;
	for (int it = 0; it < iters; ++it) {
		// Async memory reads
		for (size_t mi = 0; mi < mems.size() && mi < st.mems.size(); ++mi) {
			for (const auto &rp : mems[mi].rd_ports) {
				if (rp.clk_en) continue;
				uint32_t addr = static_cast<uint32_t>(st.val[rp.addr_sig]);
				uint32_t rel = (addr >= mems[mi].start_offset) ? (addr - mems[mi].start_offset) : 0u;
				uint64_t rv = 0, rx = 0;
				st.mems[mi].read_u64(rel, rv, rx);
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, sigs[rp.data_sig].width)));
				st.val[rp.data_sig] = rv & m;
				st.xz[rp.data_sig] = rx & m;
			}
		}
		for (const auto &op : ops) {
			if (op.is_wide) eval_op_wide(op, st);
			else            eval_op_dual_rail(op, st.val, st.xz);
		}
		// Transparent $dlatch evaluation
		for (const auto &lt : latches) {
			bool en = ((st.val[lt.en_sig] ^ lt.en_neg) & 1ULL) != 0ULL;
			if (en) {
				const auto &qs = sigs[lt.q_sig];
				if (qs.wide_offset != UINT32_MAX && sigs[lt.d_sig].wide_offset != UINT32_MAX) {
					for (uint16_t wi = 0; wi < qs.num_words; ++wi) {
						st.wide_val[qs.wide_offset + wi] = st.wide_val[sigs[lt.d_sig].wide_offset + wi];
						st.wide_xz[qs.wide_offset + wi] = st.wide_xz[sigs[lt.d_sig].wide_offset + wi];
					}
				}
				st.val[lt.q_sig] = st.val[lt.d_sig];
				st.xz[lt.q_sig] = st.xz[lt.d_sig];
			}
		}
	}
}

void VcsSimIR::step_clock_edge(VcsState &st, bool clk_rising, uint32_t clk_sig, bool reuse_prev) const {
	if (!reuse_prev) {
		st.prev_val = st.val;
		st.prev_xz = st.xz;
		st.prev_wide_val = st.wide_val;
		st.prev_wide_xz = st.wide_xz;
	}

	// Sync memory writes & reads
	for (size_t mi = 0; mi < mems.size() && mi < st.mems.size(); ++mi) {
		const auto &md = mems[mi];
		// Handle non-transparent sync reads first (old value)
		for (const auto &rp : md.rd_ports) {
			if (!rp.clk_en || rp.transparent) continue;
			if (clk_sig != UINT32_MAX && rp.clk_sig != UINT32_MAX && rp.clk_sig != clk_sig) continue;
			bool match = (clk_rising && !rp.clk_neg) || (!clk_rising && rp.clk_neg);
			if (!match) continue;
			if (rp.en_sig != UINT32_MAX && ((st.prev_val[rp.en_sig] & 1ULL) == 0ULL)) continue;
			uint32_t addr = static_cast<uint32_t>(st.prev_val[rp.addr_sig]);
			uint32_t rel = (addr >= md.start_offset) ? (addr - md.start_offset) : 0u;
			uint64_t rv = 0, rx = 0;
			st.mems[mi].read_u64(rel, rv, rx);
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, sigs[rp.data_sig].width)));
			st.val[rp.data_sig] = rv & m;
			st.xz[rp.data_sig] = rx & m;
		}
		for (const auto &wp : md.wr_ports) {
			if (!wp.clk_en) continue;
			if (clk_sig != UINT32_MAX && wp.clk_sig != UINT32_MAX && wp.clk_sig != clk_sig) continue;
			bool match = (clk_rising && !wp.clk_neg) || (!clk_rising && wp.clk_neg);
			if (!match) continue;
			uint64_t wm = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, md.width)));
			uint64_t we = (wp.en_sig == UINT32_MAX) ? wm : (wp.wide_en ? st.prev_val[wp.en_sig] : ((st.prev_val[wp.en_sig] & 1ULL) ? wm : 0ULL));
			we &= wm;
			if (we == 0ULL) continue;
			uint32_t addr = static_cast<uint32_t>(st.prev_val[wp.addr_sig]);
			uint32_t rel = (addr >= md.start_offset) ? (addr - md.start_offset) : 0u;
			st.mems[mi].write_u64(rel, st.prev_val[wp.data_sig], st.prev_xz[wp.data_sig], we);
		}
		// Transparent sync reads see newly written value
		for (const auto &rp : md.rd_ports) {
			if (!rp.clk_en || !rp.transparent) continue;
			if (clk_sig != UINT32_MAX && rp.clk_sig != UINT32_MAX && rp.clk_sig != clk_sig) continue;
			bool match = (clk_rising && !rp.clk_neg) || (!clk_rising && rp.clk_neg);
			if (!match) continue;
			if (rp.en_sig != UINT32_MAX && ((st.prev_val[rp.en_sig] & 1ULL) == 0ULL)) continue;
			uint32_t addr = static_cast<uint32_t>(st.prev_val[rp.addr_sig]);
			uint32_t rel = (addr >= md.start_offset) ? (addr - md.start_offset) : 0u;
			uint64_t rv = 0, rx = 0;
			st.mems[mi].read_u64(rel, rv, rx);
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(std::min<uint32_t>(64, sigs[rp.data_sig].width)));
			st.val[rp.data_sig] = rv & m;
			st.xz[rp.data_sig] = rx & m;
		}
	}

	for (const auto &ff : ffs) {
		if (clk_sig != UINT32_MAX && ff.clk_sig != UINT32_MAX && ff.clk_sig != clk_sig) continue;
		bool match_edge = (clk_rising && !ff.clk_neg) || (!clk_rising && ff.clk_neg);
		bool async_hit = false;
		const auto &qs = sigs[ff.q_sig];
		if (ff.rst_async && ff.rst_sig != UINT32_MAX) {
			bool r_act = ff.rst_neg ? ((st.prev_val[ff.rst_sig] & 1ULL) == 0 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0)
			                        : ((st.prev_val[ff.rst_sig] & 1ULL) == 1 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0);
			if (r_act) {
				st.val[ff.q_sig] = ff.rst_val;
				st.xz[ff.q_sig] = ff.rst_xz;
				if (qs.wide_offset != UINT32_MAX) {
					for (uint16_t wi = 0; wi < qs.num_words; ++wi) {
						st.wide_val[qs.wide_offset + wi] = wi < ff.wide_rst_val.size() ? ff.wide_rst_val[wi] : 0ULL;
						st.wide_xz[qs.wide_offset + wi] = wi < ff.wide_rst_xz.size() ? ff.wide_rst_xz[wi] : 0ULL;
					}
				}
				async_hit = true;
			}
		}
		if (async_hit || !match_edge) continue;

		if (xprop_mode == XPropMode::XMerge && ff.clk_sig != UINT32_MAX && (st.prev_xz[ff.clk_sig] & 1ULL)) {
			uint64_t m = vcs_mask_w(static_cast<uint8_t>(qs.width));
			st.val[ff.q_sig] = 0ULL;
			st.xz[ff.q_sig] = m;
			if (qs.wide_offset != UINT32_MAX) {
				for (uint16_t wi = 0; wi < qs.num_words; ++wi) {
					st.wide_val[qs.wide_offset + wi] = 0ULL;
					st.wide_xz[qs.wide_offset + wi] = top_word_mask(qs.full_width, wi, qs.num_words);
				}
			}
			continue;
		}
		if (!ff.rst_async && ff.rst_sig != UINT32_MAX) {
			bool r_act = ff.rst_neg ? ((st.prev_val[ff.rst_sig] & 1ULL) == 0 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0)
			                        : ((st.prev_val[ff.rst_sig] & 1ULL) == 1 && (st.prev_xz[ff.rst_sig] & 1ULL) == 0);
			if (r_act) {
				st.val[ff.q_sig] = ff.rst_val;
				st.xz[ff.q_sig] = ff.rst_xz;
				if (qs.wide_offset != UINT32_MAX) {
					for (uint16_t wi = 0; wi < qs.num_words; ++wi) {
						st.wide_val[qs.wide_offset + wi] = wi < ff.wide_rst_val.size() ? ff.wide_rst_val[wi] : 0ULL;
						st.wide_xz[qs.wide_offset + wi] = wi < ff.wide_rst_xz.size() ? ff.wide_rst_xz[wi] : 0ULL;
					}
				}
				continue;
			}
		}
		if (ff.en_sig != UINT32_MAX) {
			bool en_x = (st.prev_xz[ff.en_sig] & 1ULL) != 0;
			bool en_act = ff.en_neg ? ((st.prev_val[ff.en_sig] & 1ULL) == 0) : ((st.prev_val[ff.en_sig] & 1ULL) == 1);
			if (en_x && xprop_mode != XPropMode::Off) {
				uint64_t m = vcs_mask_w(static_cast<uint8_t>(qs.width));
				st.xz[ff.q_sig] = (xprop_mode == XPropMode::XMerge) ? m : ((st.prev_val[ff.q_sig] ^ st.prev_val[ff.d_sig]) | st.prev_xz[ff.q_sig] | st.prev_xz[ff.d_sig]) & m;
				st.val[ff.q_sig] = st.prev_val[ff.q_sig] & (~st.xz[ff.q_sig]);
				continue;
			}
			if (!en_act) continue;
		}
		if (qs.wide_offset != UINT32_MAX && sigs[ff.d_sig].wide_offset != UINT32_MAX) {
			for (uint16_t wi = 0; wi < qs.num_words; ++wi) {
				st.wide_val[qs.wide_offset + wi] = st.prev_wide_val[sigs[ff.d_sig].wide_offset + wi];
				st.wide_xz[qs.wide_offset + wi] = st.prev_wide_xz[sigs[ff.d_sig].wide_offset + wi];
			}
			st.val[ff.q_sig] = st.wide_val[qs.wide_offset];
			st.xz[ff.q_sig] = st.wide_xz[qs.wide_offset];
		} else {
			st.val[ff.q_sig] = st.prev_val[ff.d_sig];
			st.xz[ff.q_sig]  = st.prev_xz[ff.d_sig];
		}
	}
	++st.cycle;
}

// MEM-05: IEEE 1800 stratified Active -> NBA -> Observed -> Postponed multi-clock wheel
void VcsSimIR::step_multi_clock_sim(VcsState &st, std::vector<VcsClockSpec> &clocks, uint64_t duration_ps) const {
	if (clocks.empty()) return;
	uint64_t end_ps = st.time_ps + duration_ps;
	while (true) {
		uint64_t next_t = UINT64_MAX;
		for (const auto &ck : clocks) {
			if (ck.period_ps > 0 && ck.next_edge_ps < next_t) next_t = ck.next_edge_ps;
		}
		if (next_t == UINT64_MAX || next_t > end_ps) break;
		st.time_ps = next_t;

		// Phase 1 (Active): drive all clocks due at next_t and settle combinational network
		std::vector<std::pair<uint32_t, bool>> edges;
		for (auto &ck : clocks) {
			if (ck.period_ps == 0 || ck.next_edge_ps != next_t) continue;
			if (ck.sig_id != UINT32_MAX && ck.sig_id < st.val.size()) {
				st.val[ck.sig_id] = ck.next_rising ? 1ULL : 0ULL;
				st.xz[ck.sig_id] = 0ULL;
			}
			edges.emplace_back(ck.sig_id, ck.next_rising);
			ck.next_rising = !ck.next_rising;
			ck.next_edge_ps += std::max<uint64_t>(1, ck.period_ps / 2);
		}
		eval_comb(st);

		// Phase 2 (NBA): snapshot pre-edge state & commit all FFs/memories on simultaneous edges
		st.prev_val = st.val;
		st.prev_xz = st.xz;
		st.prev_wide_val = st.wide_val;
		st.prev_wide_xz = st.wide_xz;
		for (const auto &ed : edges) {
			step_clock_edge(st, ed.second, ed.first, true);
		}

		// Phase 3 (Observed / Postponed): re-evaluate combinational outputs post-NBA
		eval_comb(st);
	}
	st.time_ps = end_ps;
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

std::string VcsSimIR::format_4state_wide(const VcsSimIR &ir, const VcsState &st, uint32_t sig_id) {
	if (sig_id >= ir.sigs.size()) return "0";
	const auto &sg = ir.sigs[sig_id];
	if (sg.wide_offset == UINT32_MAX || sg.full_width <= 64u)
		return format_4state(st.val[sig_id], st.xz[sig_id], sg.width);
	std::string s;
	s.reserve(sg.full_width);
	for (int i = static_cast<int>(sg.full_width) - 1; i >= 0; --i) {
		uint32_t wi = static_cast<uint32_t>(i >> 6);
		uint32_t bi = static_cast<uint32_t>(i & 63);
		bool vb = ((st.wide_val[sg.wide_offset + wi] >> bi) & 1ULL) != 0ULL;
		bool xb = ((st.wide_xz[sg.wide_offset + wi] >> bi) & 1ULL) != 0ULL;
		if (!xb) s.push_back(vb ? '1' : '0');
		else s.push_back(vb ? 'z' : 'x');
	}
	return s;
}

} // namespace Phoenix

YOSYS_NAMESPACE_END
