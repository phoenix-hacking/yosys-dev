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

	CkptHeader hdr{};
	std::memcpy(hdr.magic, "PHXCHK01", 8);
	hdr.cycle = st.cycle;
	hdr.num_words = st.val.size();
	hdr.num_groups = st.group_dirty.size();
	std::memcpy(hdr.sha256_hex, sha.data(), 64);

	std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
	if (!ofs) return false;
	ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
	if (!blob.empty())
		ofs.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size() * sizeof(uint64_t)));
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
	size_t total_u64 = static_cast<size_t>(hdr.num_words) * 2u + static_cast<size_t>(hdr.num_groups);
	size_t expect_sz = sizeof(CkptHeader) + total_u64 * sizeof(uint64_t);
	if (fsz != expect_sz) {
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
	::munmap(mp, fsz);
	if (elapsed_ms) *elapsed_ms = ms_t(t0);
	return true;
#else
	(void)path; (void)st; (void)elapsed_ms;
	return false;
#endif
}

bool vcs_run_dpi_library(const std::string &so_path, const VcsSimIR &ir, VcsState &st,
                         int steps, std::string &err_out, int *dpi_calls_out) {
#ifndef _WIN32
	vcs_bind_active_context(&ir, &st);
	void *dl = ::dlopen(so_path.c_str(), RTLD_NOW | RTLD_GLOBAL);
	if (!dl) {
		err_out = ::dlerror() ? ::dlerror() : "dlopen failed";
		return false;
	}
	using DpiInitFn = int (*)();
	using DpiStepFn = int (*)(uint64_t cycle);
	auto init_fn = reinterpret_cast<DpiInitFn>(::dlsym(dl, "phx_dpi_init"));
	auto step_fn = reinterpret_cast<DpiStepFn>(::dlsym(dl, "phx_dpi_step"));
	int calls = 0;
	if (init_fn) {
		init_fn();
		++calls;
	}
	if (step_fn) {
		for (int i = 0; i < steps; ++i) {
			step_fn(st.cycle);
			++calls;
			ir.eval_comb(st);
			ir.step_clock_edge(st, true);
			++st.cycle;
		}
	}
	if (dpi_calls_out) *dpi_calls_out = calls;
	::dlclose(dl);
	if (!init_fn && !step_fn) {
		err_out = "DPI library exported neither phx_dpi_init nor phx_dpi_step";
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

// Minimal IEEE 1800 vpi_user.h C ABI compatible with cocotb/C testbenches
struct phx_vpi_value {
	int format; // 1=vpiIntVal, 2=vpiScalarVal, 4=vpiVectorVal
	union {
		int integer;
		int scalar;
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
	if (!obj || !val_p || !Yosys::Phoenix::g_active_st) return;
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_st->val.size()) return;
	val_p->value.integer = static_cast<int>(Yosys::Phoenix::g_active_st->val[sid] & 0xFFFFFFFFULL);
}

__attribute__((visibility("default")))
void vpi_put_value(void *obj, struct phx_vpi_value *val_p, void *time_p, int flags) {
	(void)time_p; (void)flags;
	if (!obj || !val_p || !Yosys::Phoenix::g_active_st) return;
	uint32_t sid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj) - 1u);
	if (sid >= Yosys::Phoenix::g_active_st->val.size()) return;
	Yosys::Phoenix::g_active_st->val[sid] = static_cast<uint64_t>(static_cast<uint32_t>(val_p->value.integer));
	Yosys::Phoenix::g_active_st->xz[sid] = 0ULL;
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

} // extern "C"
