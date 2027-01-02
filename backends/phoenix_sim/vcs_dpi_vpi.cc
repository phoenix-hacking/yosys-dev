/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y8 (M16 / VRF-05)
 *
 *  IEEE 1800 svdpi.h DPI-C & vpi_user.h VPI C ABI symbols exported from yosys,
 *  dlopen DPI-C shared library loader, and < 10 ms CoW mmap state-slab
 *  save_checkpoint / restore_checkpoint (PHXCHK01 + SHA-256).
 */

#include "backends/phoenix_sim/vcs_ir.h"
#include "backends/phoenix_sim/vcs_jit_compiler.h"
#include "kernel/flat_arena.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

static const VcsSimIR *g_active_ir = nullptr;
static VcsState *g_active_st = nullptr;
static const char *g_active_scope = "TOP";

void vcs_bind_active_context(const VcsSimIR *ir, VcsState *st) {
	g_active_ir = ir;
	g_active_st = st;
	if (ir && !ir->top_name.empty()) g_active_scope = ir->top_name.c_str();
}

namespace {

#pragma pack(push, 1)
struct CkptHeader {
	char magic[8];        // "PHXCHK01"
	uint64_t cycle;
	uint64_t num_words;
	uint64_t num_groups;
	char sha256_hex[64];
	uint8_t reserved[32];
};
#pragma pack(pop)
static_assert(sizeof(CkptHeader) == 128, "CkptHeader must be 128 bytes");

inline double ms_t(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

bool vcs_save_checkpoint(const std::string &path, const VcsState &st, double *elapsed_ms) {
	auto t0 = std::chrono::steady_clock::now();
	std::vector<uint64_t> blob;
	blob.reserve(st.val.size() + st.xz.size() + st.group_dirty.size());
	blob.insert(blob.end(), st.val.begin(), st.val.end());
	blob.insert(blob.end(), st.xz.begin(), st.xz.end());
	blob.insert(blob.end(), st.group_dirty.begin(), st.group_dirty.end());
	std::string sha = arena_sha256_hex(reinterpret_cast<const uint8_t*>(blob.data()), blob.size() * sizeof(uint64_t));

	// Optional backward-compatible trailing CoW dirty-page section (MEM-04)
	std::vector<uint8_t> cow_ext;
	auto append_bytes = [&](const void *p, size_t n) {
		const uint8_t *b = static_cast<const uint8_t*>(p);
		cow_ext.insert(cow_ext.end(), b, b + n);
	};
	bool has_cow_dirty = false;
	for (const auto &m : st.mems) if (m.count_dirty_pages() > 0) has_cow_dirty = true;
	if (has_cow_dirty) {
		uint32_t nmems = static_cast<uint32_t>(st.mems.size());
		append_bytes(&nmems, sizeof(nmems));
		for (const auto &m : st.mems) {
			uint32_t dp = m.count_dirty_pages();
			append_bytes(&m.depth, sizeof(m.depth));
			append_bytes(&m.width, sizeof(m.width));
			append_bytes(&dp, sizeof(dp));
			for (uint32_t pg = 0; pg < m.num_pages; ++pg) {
				if (!m.dirty_pages[pg]) continue;
				uint8_t has_xz = m.xz_pages[pg] ? 1u : 0u;
				append_bytes(&pg, sizeof(pg));
				append_bytes(&has_xz, sizeof(has_xz));
				if (m.val_pages[pg]) append_bytes(m.val_pages[pg]->words.data(), sizeof(VcsCowMemState::CowPage));
				else { VcsCowMemState::CowPage zero{}; append_bytes(zero.words.data(), sizeof(zero)); }
				if (has_xz) append_bytes(m.xz_pages[pg]->words.data(), sizeof(VcsCowMemState::CowPage));
			}
		}
	}

	CkptHeader hdr{};
	std::memcpy(hdr.magic, "PHXCHK01", 8);
	hdr.cycle = st.cycle;
	hdr.num_words = st.val.size();
	hdr.num_groups = st.group_dirty.size();
	std::memcpy(hdr.sha256_hex, sha.data(), 64);
	uint64_t cow_ext_bytes = static_cast<uint64_t>(cow_ext.size());
	std::memcpy(hdr.reserved, &cow_ext_bytes, sizeof(cow_ext_bytes));

	std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
	if (!ofs) return false;
	ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
	if (!blob.empty())
		ofs.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size() * sizeof(uint64_t)));
	if (!cow_ext.empty())
		ofs.write(reinterpret_cast<const char*>(cow_ext.data()), static_cast<std::streamsize>(cow_ext.size()));
	ofs.close();
	if (elapsed_ms) *elapsed_ms = ms_t(t0);
	return ofs.good();
}

bool vcs_load_checkpoint(const std::string &path, VcsState &st, double *elapsed_ms) {
	auto t0 = std::chrono::steady_clock::now();
#ifndef _WIN32
	int fd = ::open(path.c_str(), O_RDONLY);
	if (fd < 0) return false;
	struct stat sb{};
	if (::fstat(fd, &sb) != 0 || static_cast<size_t>(sb.st_size) < sizeof(CkptHeader)) {
		::close(fd);
		return false;
	}
	size_t fsz = static_cast<size_t>(sb.st_size);
	void *mp = ::mmap(nullptr, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
	::close(fd);
	if (mp == MAP_FAILED) return false;

	CkptHeader hdr{};
	std::memcpy(&hdr, mp, sizeof(hdr));
	if (std::memcmp(hdr.magic, "PHXCHK01", 8) != 0) {
		::munmap(mp, fsz);
		return false;
	}
	uint64_t cow_ext_bytes = 0;
	std::memcpy(&cow_ext_bytes, hdr.reserved, sizeof(cow_ext_bytes));
	size_t total_u64 = static_cast<size_t>(hdr.num_words) * 2u + static_cast<size_t>(hdr.num_groups);
	size_t base_sz = sizeof(CkptHeader) + total_u64 * sizeof(uint64_t);
	if (fsz != base_sz + static_cast<size_t>(cow_ext_bytes)) {
		::munmap(mp, fsz);
		return false;
	}
	const uint8_t *payload = static_cast<const uint8_t*>(mp) + sizeof(CkptHeader);
	std::string sha = arena_sha256_hex(payload, total_u64 * sizeof(uint64_t));
	if (std::memcmp(sha.data(), hdr.sha256_hex, 64) != 0) {
		::munmap(mp, fsz);
		return false;
	}
	const uint64_t *u64p = reinterpret_cast<const uint64_t*>(payload);
	st.val.assign(u64p, u64p + hdr.num_words);
	st.xz.assign(u64p + hdr.num_words, u64p + hdr.num_words * 2u);
	st.group_dirty.assign(u64p + hdr.num_words * 2u, u64p + total_u64);
	st.prev_val = st.val;
	st.prev_xz = st.xz;
	st.cycle = hdr.cycle;

	if (cow_ext_bytes >= sizeof(uint32_t)) {
		const uint8_t *cp = static_cast<const uint8_t*>(mp) + base_sz;
		const uint8_t *cend = cp + cow_ext_bytes;
		auto read_b = [&](void *dst, size_t n) -> bool {
			if (static_cast<size_t>(cend - cp) < n) return false;
			std::memcpy(dst, cp, n);
			cp += n;
			return true;
		};
		uint32_t nmems = 0;
		if (read_b(&nmems, sizeof(nmems))) {
			if (st.mems.size() < nmems) st.mems.resize(nmems);
			for (uint32_t mi = 0; mi < nmems; ++mi) {
				uint32_t depth = 0, width = 8, dp = 0;
				if (!read_b(&depth, sizeof(depth)) || !read_b(&width, sizeof(width)) || !read_b(&dp, sizeof(dp))) break;
				auto &m = st.mems[mi];
				m.depth = depth; m.width = width;
				m.num_pages = (depth + VcsCowMemState::WORDS_PER_PAGE - 1u) / VcsCowMemState::WORDS_PER_PAGE;
				if (m.val_pages.size() != m.num_pages) m.val_pages.assign(m.num_pages, nullptr);
				if (m.xz_pages.size() != m.num_pages) m.xz_pages.assign(m.num_pages, nullptr);
				m.dirty_pages.assign(m.num_pages, 0u);
				for (uint32_t di = 0; di < dp; ++di) {
					uint32_t pg = 0; uint8_t has_xz = 0;
					if (!read_b(&pg, sizeof(pg)) || !read_b(&has_xz, sizeof(has_xz))) break;
					auto vp = std::make_shared<VcsCowMemState::CowPage>();
					if (!read_b(vp->words.data(), sizeof(VcsCowMemState::CowPage))) break;
					if (pg < m.num_pages) { m.val_pages[pg] = std::move(vp); m.dirty_pages[pg] = 1u; }
					if (has_xz) {
						auto xp = std::make_shared<VcsCowMemState::CowPage>();
						if (!read_b(xp->words.data(), sizeof(VcsCowMemState::CowPage))) break;
						if (pg < m.num_pages) m.xz_pages[pg] = std::move(xp);
					}
				}
			}
		}
	}

	::munmap(mp, fsz);
	if (elapsed_ms) *elapsed_ms = ms_t(t0);
	return true;
#else
	(void)path; (void)st; (void)elapsed_ms;
	return false;
#endif
}

struct PhxVpiTime {
	int type;
	unsigned int high, low;
	double real;
};

struct PhxVpiVecVal {
	unsigned int aval;
	unsigned int bval;
};

struct PhxVpiValue {
	int format; // 1=vpiIntVal, 2=vpiScalarVal, 4=vpiVectorVal, 5=vpiBinStrVal
	union {
		int integer;
		int scalar;
		char *str;
		PhxVpiVecVal *vector;
		void *ptr;
	} value;
};

struct PhxCbData {
	int reason; // cbValueChange=1, cbReadOnlySynch=7, cbAfterDelay=9, cbStartOfSimulation=11, cbEndOfSimulation=12
	int (*cb_rtn)(PhxCbData *);
	void *obj;
	PhxVpiTime *time;
	PhxVpiValue *value;
	int index;
	char *user_data;
};

struct PhxRegisteredCb {
	uint32_t id = 0;
	int reason = 0;
	int (*cb_rtn)(PhxCbData *) = nullptr;
	void *obj = nullptr;
	uint64_t trigger_time_ps = 0;
	uint64_t last_val = 0;
	uint64_t last_xz = 0;
	char *user_data = nullptr;
	bool active = true;
};

struct PhxVpiIter {
	uint32_t cursor = 1;
	int type = 0;
};

static std::vector<PhxRegisteredCb> g_vpi_cbs;
static uint32_t g_next_cb_id = 1;
static std::string g_vpi_bin_str_buf;

static void dispatch_vpi_cbs(int reason, uint64_t cur_time_ps) {
	// Copy size so callbacks registering new callbacks do not invalidate iteration
	size_t n = g_vpi_cbs.size();
	for (size_t i = 0; i < n; ++i) {
		if (i >= g_vpi_cbs.size()) break;
		auto &cb = g_vpi_cbs[i];
		if (!cb.active || !cb.cb_rtn || cb.reason != reason) continue;
		bool fire = false;
		uint64_t cur_v = 0, cur_x = 0;
		if (reason == 11 || reason == 12 || reason == 7) {
			fire = true;
		} else if (reason == 9) {
			if (cur_time_ps >= cb.trigger_time_ps) {
				fire = true;
				cb.active = false; // one-shot cbAfterDelay
			}
		} else if (reason == 1) {
			if (g_active_st && cb.obj) {
				uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cb.obj) - 1u);
				if (sid < g_active_st->val.size()) {
					cur_v = g_active_st->val[sid];
					cur_x = g_active_st->xz[sid];
					if (cur_v != cb.last_val || cur_x != cb.last_xz) {
						cb.last_val = cur_v;
						cb.last_xz = cur_x;
						fire = true;
					}
				}
			}
		}
		if (fire) {
			PhxVpiTime tm{};
			tm.type = 2; // vpiSimTime
			tm.high = static_cast<unsigned int>(cur_time_ps >> 32);
			tm.low = static_cast<unsigned int>(cur_time_ps & 0xFFFFFFFFULL);
			PhxVpiValue vv{};
			vv.format = 1;
			vv.value.integer = static_cast<int>(cur_v & 0xFFFFFFFFULL);
			PhxCbData data{};
			data.reason = reason;
			data.cb_rtn = cb.cb_rtn;
			data.obj = cb.obj;
			data.time = &tm;
			data.value = &vv;
			data.user_data = cb.user_data;
			cb.cb_rtn(&data);
		}
	}
}

bool vcs_run_dpi_library(const std::string &so_path, const VcsSimIR &ir, VcsState &st,
                         int steps, std::string &err_out, int *dpi_calls_out) {
#ifndef _WIN32
	vcs_bind_active_context(&ir, &st);
	g_vpi_cbs.clear();
	void *dl = ::dlopen(so_path.c_str(), RTLD_NOW | RTLD_GLOBAL);
	if (!dl) {
		err_out = ::dlerror() ? ::dlerror() : "dlopen failed";
		return false;
	}
	using DpiInitFn = int (*)();
	using DpiStepFn = int (*)(uint64_t cycle);
	using VpiStartupFn = void (*)();
	auto init_fn = reinterpret_cast<DpiInitFn>(::dlsym(dl, "phx_dpi_init"));
	auto step_fn = reinterpret_cast<DpiStepFn>(::dlsym(dl, "phx_dpi_step"));
	auto vpi_startup_fn = reinterpret_cast<VpiStartupFn>(::dlsym(dl, "phx_vpi_startup"));
	using StartupArr = VpiStartupFn *;
	auto startup_tbl = reinterpret_cast<StartupArr>(::dlsym(dl, "vlog_startup_routines"));

	int calls = 0;
	if (vpi_startup_fn) {
		vpi_startup_fn();
		++calls;
	}
	if (startup_tbl) {
		for (int i = 0; startup_tbl[i] != nullptr && i < 32; ++i) {
			startup_tbl[i]();
			++calls;
		}
	}
	if (init_fn) {
		init_fn();
		++calls;
	}
	// Dispatch cbStartOfSimulation (reason=11)
	size_t pre_cbs = g_vpi_cbs.size();
	dispatch_vpi_cbs(11, st.time_ps);
	if (pre_cbs > 0) ++calls;

	if (step_fn || !g_vpi_cbs.empty()) {
		for (int i = 0; i < steps; ++i) {
			if (step_fn) {
				step_fn(st.cycle);
				++calls;
			}
			ir.eval_comb(st);
			ir.step_clock_edge(st, true);
			++st.cycle;
			st.time_ps += 1000;
			dispatch_vpi_cbs(1, st.time_ps); // cbValueChange
			dispatch_vpi_cbs(9, st.time_ps); // cbAfterDelay
			dispatch_vpi_cbs(7, st.time_ps); // cbReadOnlySynch
		}
	}
	// Dispatch cbEndOfSimulation (reason=12)
	dispatch_vpi_cbs(12, st.time_ps);
	g_vpi_cbs.clear();

	if (dpi_calls_out) *dpi_calls_out = calls;
	::dlclose(dl);
	if (!init_fn && !step_fn && !vpi_startup_fn && !startup_tbl) {
		err_out = "DPI/VPI library exported no recognized init/step/startup symbols";
		return false;
	}
	return true;
#else
	(void)so_path; (void)ir; (void)st; (void)steps; (void)dpi_calls_out;
	err_out = "DPI dlopen unsupported on Windows";
	return false;
#endif
}

} // namespace Phoenix

YOSYS_NAMESPACE_END

// ===========================================================================
// Standard IEEE 1800 svdpi.h & vpi_user.h C ABI symbols (exported from yosys)
// ===========================================================================
extern "C" {

__attribute__((visibility("default")))
void *svGetScope() {
	return const_cast<char*>(Yosys::Phoenix::g_active_scope);
}

__attribute__((visibility("default")))
void *svSetScope(void *scope) {
	void *old = const_cast<char*>(Yosys::Phoenix::g_active_scope);
	if (scope) Yosys::Phoenix::g_active_scope = static_cast<const char*>(scope);
	return old;
}

__attribute__((visibility("default")))
const char *svGetNameFromScope(void *scope) {
	return scope ? static_cast<const char*>(scope) : Yosys::Phoenix::g_active_scope;
}

__attribute__((visibility("default")))
unsigned char svGetBitselBit(const unsigned int *s, int i) {
	if (!s || i < 0) return 0;
	return static_cast<unsigned char>((s[i >> 5] >> (i & 31)) & 1u);
}

__attribute__((visibility("default")))
void svPutBitselBit(unsigned int *d, int i, unsigned char s) {
	if (!d || i < 0) return;
	unsigned int mask = 1u << (i & 31);
	if (s & 1u) d[i >> 5] |= mask;
	else        d[i >> 5] &= ~mask;
}

__attribute__((visibility("default")))
void svGetPartselBit(unsigned int *d, const unsigned int *s, int i, int w) {
	if (!d || !s || w <= 0) return;
	for (int b = 0; b < w; ++b)
		svPutBitselBit(d, b, svGetBitselBit(s, i + b));
}

__attribute__((visibility("default")))
void svPutPartselBit(unsigned int *d, unsigned int s, int i, int w) {
	if (!d || w <= 0) return;
	for (int b = 0; b < w && b < 32; ++b)
		svPutBitselBit(d, i + b, static_cast<unsigned char>((s >> b) & 1u));
}

// Wave Y24 (CRV-06): SV open-array helpers
struct phx_sv_open_array {
	void *data;
	int low;
	int high;
	int elem_bytes;
};

__attribute__((visibility("default")))
int svLow(const void *h, int d) {
	(void)d;
	if (!h) return 0;
	return static_cast<const phx_sv_open_array*>(h)->low;
}

__attribute__((visibility("default")))
int svHigh(const void *h, int d) {
	(void)d;
	if (!h) return -1;
	return static_cast<const phx_sv_open_array*>(h)->high;
}

__attribute__((visibility("default")))
int svLength(const void *h, int d) {
	(void)d;
	if (!h) return 0;
	const auto *oa = static_cast<const phx_sv_open_array*>(h);
	return (oa->high >= oa->low) ? (oa->high - oa->low + 1) : 0;
}

__attribute__((visibility("default")))
void *svGetArrayPtr(const void *h) {
	if (!h) return nullptr;
	return static_cast<const phx_sv_open_array*>(h)->data;
}

// IEEE 1800 vpi_user.h C ABI compatible with cocotb/C testbenches
struct phx_vpi_value {
	int format; // 1=vpiIntVal, 2=vpiScalarVal, 4=vpiVectorVal, 5=vpiBinStrVal
	union {
		int integer;
		int scalar;
		char *str;
		Yosys::Phoenix::PhxVpiVecVal *vector;
		void *ptr;
	} value;
};

__attribute__((visibility("default")))
void *vpi_handle_by_name(const char *name, void *scope) {
	(void)scope;
	if (!name || !Yosys::Phoenix::g_active_ir) return nullptr;
	uint32_t sid = Yosys::Phoenix::g_active_ir->find_sig(name);
	if (sid == UINT32_MAX) sid = Yosys::Phoenix::g_active_ir->find_sig(std::string("\\") + name);
	if (sid == UINT32_MAX) return nullptr;
	return reinterpret_cast<void*>(static_cast<uintptr_t>(sid + 1u));
}

__attribute__((visibility("default")))
void vpi_get_value(void *obj, struct phx_vpi_value *val_p) {
	if (!obj || !val_p || !Yosys::Phoenix::g_active_st || !Yosys::Phoenix::g_active_ir) return;
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_st->val.size()) return;
	uint64_t v = Yosys::Phoenix::g_active_st->val[sid];
	uint64_t x = Yosys::Phoenix::g_active_st->xz[sid];
	uint16_t w = (sid < Yosys::Phoenix::g_active_ir->sigs.size()) ? Yosys::Phoenix::g_active_ir->sigs[sid].width : 32;
	if (val_p->format == 4 && val_p->value.vector) { // vpiVectorVal
		val_p->value.vector[0].aval = static_cast<unsigned int>(v & 0xFFFFFFFFULL);
		val_p->value.vector[0].bval = static_cast<unsigned int>(x & 0xFFFFFFFFULL);
		if (w > 32) {
			val_p->value.vector[1].aval = static_cast<unsigned int>(v >> 32);
			val_p->value.vector[1].bval = static_cast<unsigned int>(x >> 32);
		}
	} else if (val_p->format == 5) { // vpiBinStrVal
		Yosys::Phoenix::g_vpi_bin_str_buf = Yosys::Phoenix::VcsSimIR::format_4state_wide(
			*Yosys::Phoenix::g_active_ir, *Yosys::Phoenix::g_active_st, sid);
		val_p->value.str = const_cast<char*>(Yosys::Phoenix::g_vpi_bin_str_buf.c_str());
	} else if (val_p->format == 2) { // vpiScalarVal
		uint64_t b = v & 1ULL, bx = x & 1ULL;
		val_p->value.scalar = bx ? (b ? 3 : 2) : static_cast<int>(b); // 0,1,X=2,Z=3
	} else {
		val_p->value.integer = static_cast<int>(v & 0xFFFFFFFFULL);
	}
}

__attribute__((visibility("default")))
void vpi_put_value(void *obj, struct phx_vpi_value *val_p, void *time_p, int flags) {
	(void)time_p; (void)flags;
	if (!obj || !val_p || !Yosys::Phoenix::g_active_st) return;
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_st->val.size()) return;
	if (val_p->format == 4 && val_p->value.vector) {
		Yosys::Phoenix::g_active_st->val[sid] = static_cast<uint64_t>(val_p->value.vector[0].aval);
		Yosys::Phoenix::g_active_st->xz[sid] = static_cast<uint64_t>(val_p->value.vector[0].bval);
	} else if (val_p->format == 5 && val_p->value.str) {
		uint64_t nv = 0, nx = 0;
		for (const char *p = val_p->value.str; *p; ++p) {
			nv <<= 1; nx <<= 1;
			if (*p == '1') nv |= 1ULL;
			else if (*p == 'x' || *p == 'X') nx |= 1ULL;
			else if (*p == 'z' || *p == 'Z') { nv |= 1ULL; nx |= 1ULL; }
		}
		Yosys::Phoenix::g_active_st->val[sid] = nv;
		Yosys::Phoenix::g_active_st->xz[sid] = nx;
	} else {
		Yosys::Phoenix::g_active_st->val[sid] = static_cast<uint64_t>(static_cast<uint32_t>(val_p->value.integer));
		Yosys::Phoenix::g_active_st->xz[sid] = 0ULL;
	}
}

__attribute__((visibility("default")))
int vpi_get(int property, void *obj) {
	(void)property;
	if (!obj || !Yosys::Phoenix::g_active_ir) return 0;
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_ir->sigs.size()) return 0;
	return static_cast<int>(Yosys::Phoenix::g_active_ir->sigs[sid].width);
}

__attribute__((visibility("default")))
const char *vpi_get_str(int property, void *obj) {
	(void)property;
	if (!obj || !Yosys::Phoenix::g_active_ir) return "";
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_ir->sigs.size()) return "";
	return Yosys::Phoenix::g_active_ir->sigs[sid].name.c_str();
}

__attribute__((visibility("default")))
void *vpi_register_cb(Yosys::Phoenix::PhxCbData *cb_data_p) {
	if (!cb_data_p || !cb_data_p->cb_rtn) return nullptr;
	Yosys::Phoenix::PhxRegisteredCb rec;
	rec.id = Yosys::Phoenix::g_next_cb_id++;
	rec.reason = cb_data_p->reason;
	rec.cb_rtn = cb_data_p->cb_rtn;
	rec.obj = cb_data_p->obj;
	rec.user_data = cb_data_p->user_data;
	if (cb_data_p->time && cb_data_p->reason == 9) {
		uint64_t dt = (static_cast<uint64_t>(cb_data_p->time->high) << 32) | cb_data_p->time->low;
		uint64_t base_t = Yosys::Phoenix::g_active_st ? Yosys::Phoenix::g_active_st->time_ps : 0;
		rec.trigger_time_ps = base_t + dt;
	}
	if (cb_data_p->obj && Yosys::Phoenix::g_active_st) {
		uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cb_data_p->obj) - 1u);
		if (sid < Yosys::Phoenix::g_active_st->val.size()) {
			rec.last_val = Yosys::Phoenix::g_active_st->val[sid];
			rec.last_xz = Yosys::Phoenix::g_active_st->xz[sid];
		}
	}
	Yosys::Phoenix::g_vpi_cbs.push_back(rec);
	return reinterpret_cast<void*>(static_cast<uintptr_t>(rec.id));
}

__attribute__((visibility("default")))
int vpi_remove_cb(void *cb_obj) {
	if (!cb_obj) return 0;
	uint32_t cid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cb_obj));
	for (auto &rec : Yosys::Phoenix::g_vpi_cbs) {
		if (rec.id == cid) { rec.active = false; return 1; }
	}
	return 0;
}

__attribute__((visibility("default")))
void vpi_get_time(void *obj, Yosys::Phoenix::PhxVpiTime *time_p) {
	(void)obj;
	if (!time_p) return;
	uint64_t t = Yosys::Phoenix::g_active_st ? Yosys::Phoenix::g_active_st->time_ps : 0;
	time_p->type = 2; // vpiSimTime
	time_p->high = static_cast<unsigned int>(t >> 32);
	time_p->low = static_cast<unsigned int>(t & 0xFFFFFFFFULL);
	time_p->real = static_cast<double>(t);
}

__attribute__((visibility("default")))
void *vpi_iterate(int type, void *refHandle) {
	(void)refHandle;
	auto *it = new Yosys::Phoenix::PhxVpiIter();
	it->type = type;
	it->cursor = 1;
	return it;
}

__attribute__((visibility("default")))
void *vpi_scan(void *iter) {
	if (!iter || !Yosys::Phoenix::g_active_ir) return nullptr;
	auto *it = static_cast<Yosys::Phoenix::PhxVpiIter*>(iter);
	if (it->cursor >= Yosys::Phoenix::g_active_ir->sigs.size()) {
		delete it;
		return nullptr;
	}
	uint32_t sid = it->cursor++;
	return reinterpret_cast<void*>(static_cast<uintptr_t>(sid + 1u));
}

__attribute__((visibility("default")))
int vpi_free_object(void *obj) {
	(void)obj;
	return 1;
}

} // extern "C"
