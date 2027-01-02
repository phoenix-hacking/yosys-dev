/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / ARN-01..06)
 *
 *  64B-aligned 16 B/node CSR/SoA FlatGraphArena, zero-copy mmap snapshots,
 *  bi-directional RTLIL::Module sync, synthetic 10M+-node SoC generator,
 *  and Yosys pass `phoenix_arena_sync`.
 */

#include "kernel/attributes/import_export.h"
#include "kernel/flat_arena.h"
#include "kernel/packed_sig.h"
#include "kernel/register.h"
#include "kernel/sigtools.h"
#include "kernel/work_stealing_pool.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <queue>
#include <sstream>
#include <unordered_map>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// Self-contained FIPS 180-4 SHA-256 (zero OpenSSL or passes/ dependency)
class ArenaSha256 {
public:
	ArenaSha256() { reset(); }

	void reset() {
		state_ = {
			0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
			0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
		};
		bitlen_ = 0;
		buflen_ = 0;
	}

	void update(const uint8_t *data, size_t len) {
		size_t off = 0;
		if (buflen_ > 0) {
			size_t take = std::min(len, size_t(64) - buflen_);
			std::memcpy(buf_.data() + buflen_, data, take);
			buflen_ += take;
			off += take;
			if (buflen_ == 64) {
				transform(buf_.data());
				bitlen_ += 512;
				buflen_ = 0;
			}
		}
		while (off + 64 <= len) {
			transform(data + off);
			bitlen_ += 512;
			off += 64;
		}
		if (off < len) {
			size_t rem = len - off;
			std::memcpy(buf_.data(), data + off, rem);
			buflen_ = rem;
		}
	}

	std::string finish() {
		size_t i = buflen_;
		buf_[i++] = 0x80;
		if (buflen_ < 56) {
			while (i < 56) buf_[i++] = 0;
		} else {
			while (i < 64) buf_[i++] = 0;
			transform(buf_.data());
			std::memset(buf_.data(), 0, 56);
		}
		bitlen_ += static_cast<uint64_t>(buflen_) * 8;
		for (int k = 7; k >= 0; --k)
			buf_[56 + (7 - k)] = static_cast<uint8_t>((bitlen_ >> (k * 8)) & 0xffu);
		transform(buf_.data());

		static constexpr char hex[] = "0123456789abcdef";
		std::string out;
		out.reserve(64);
		for (uint32_t w : state_) {
			for (int s = 28; s >= 0; s -= 4)
				out.push_back(hex[(w >> s) & 0xfu]);
		}
		return out;
	}

private:
	static constexpr uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

	void transform(const uint8_t *blk) {
		static constexpr uint32_t k[64] = {
			0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
			0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
			0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
			0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
			0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
			0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
			0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
			0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
		};
		uint32_t m[64];
		for (int i = 0; i < 16; ++i) {
			m[i] = (uint32_t(blk[4 * i]) << 24) | (uint32_t(blk[4 * i + 1]) << 16) |
			       (uint32_t(blk[4 * i + 2]) << 8) | uint32_t(blk[4 * i + 3]);
		}
		for (int i = 16; i < 64; ++i) {
			uint32_t s0 = rotr(m[i - 15], 7) ^ rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
			uint32_t s1 = rotr(m[i - 2], 17) ^ rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
			m[i] = m[i - 16] + s0 + m[i - 7] + s1;
		}
		uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
		uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
		for (int i = 0; i < 64; ++i) {
			uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
			uint32_t ch = (e & f) ^ ((~e) & g);
			uint32_t t1 = h + S1 + ch + k[i] + m[i];
			uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t t2 = S0 + maj;
			h = g; g = f; f = e; e = d + t1;
			d = c; c = b; b = a; a = t1 + t2;
		}
		state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
		state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
	}

	std::array<uint32_t, 8> state_{};
	std::array<uint8_t, 64> buf_{};
	uint64_t bitlen_ = 0;
	size_t buflen_ = 0;
};

static inline size_t align64(size_t x) { return (x + 63u) & ~size_t(63u); }

template <typename T>
static T *alloc_aligned_64(size_t count) {
	if (count == 0) return nullptr;
	size_t bytes = align64(count * sizeof(T));
	void *p = std::aligned_alloc(64, bytes);
	if (!p) log_error("FlatGraphArena: aligned_alloc(%zu) failed!\n", bytes);
	std::memset(p, 0, bytes);
	return static_cast<T*>(p);
}

struct alignas(64) ArenaMmapHeader {
	char magic[8];           // "PHXARN02"
	uint32_t version;        // 2
	uint32_t flags;          // bit 0: has_phys_xy
	uint32_t num_nodes;
	uint32_t num_edges;
	uint32_t num_pis;
	uint32_t num_pos;
	uint32_t num_dffs;
	uint32_t max_level;
	uint64_t generation_epoch;
	uint64_t off_node_op;
	uint64_t off_node_flags;
	uint64_t off_fanin_begin;
	uint64_t off_fo_lvl;
	uint64_t off_equiv_choice;
	uint64_t off_fanin_lit;
	uint64_t off_phys_xy;    // 0 if absent
	uint64_t total_bytes;
	char sha256_hex[65];     // digest of payload starting at first section
	uint8_t reserved[63];
};
static_assert(sizeof(ArenaMmapHeader) == 256, "ArenaMmapHeader must be 256 bytes (64B aligned)");

static inline uint32_t xorshift32(uint32_t &s) {
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	return s;
}

static uint64_t fnv1a_bytes(const void *p, size_t n, uint64_t seed = 14695981039346656037ULL) {
	const uint8_t *b = static_cast<const uint8_t*>(p);
	uint64_t h = seed;
	for (size_t i = 0; i < n; ++i) {
		h ^= b[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static std::string arena_json_esc(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 4);
	for (char c : s) {
		if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
		else if (c == '\n') out += "\\n";
		else if (c == '\r') out += "\\r";
		else if (c == '\t') out += "\\t";
		else out.push_back(c);
	}
	return out;
}

} // namespace

std::string arena_sha256_hex(const uint8_t *data, size_t len) {
	ArenaSha256 h;
	h.update(data, len);
	return h.finish();
}

std::string arena_sha256_file_hex(const std::string &path) {
	std::ifstream ifs(path, std::ios::binary);
	if (!ifs) return "";
	ArenaSha256 h;
	std::vector<uint8_t> buf(1 << 20);
	while (ifs) {
		ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
		std::streamsize got = ifs.gcount();
		if (got > 0) h.update(buf.data(), static_cast<size_t>(got));
	}
	return h.finish();
}

FlatGraphArena::~FlatGraphArena() { release(); }

FlatGraphArena::FlatGraphArena(FlatGraphArena &&o) noexcept { *this = std::move(o); }

FlatGraphArena &FlatGraphArena::operator=(FlatGraphArena &&o) noexcept {
	if (this == &o) return *this;
	release();
	num_nodes = o.num_nodes; num_edges = o.num_edges;
	num_pis = o.num_pis; num_pos = o.num_pos; num_dffs = o.num_dffs;
	max_level = o.max_level; generation_epoch = o.generation_epoch;
	node_op = o.node_op; node_flags = o.node_flags;
	fanin_edge_begin = o.fanin_edge_begin; fanout_count_lvl = o.fanout_count_lvl;
	equiv_or_choice = o.equiv_or_choice; fanin_lit = o.fanin_lit;
	fanout_csr_begin = o.fanout_csr_begin; fanout_lit = o.fanout_lit;
	phys_xy_um_q4 = o.phys_xy_um_q4;
	mffc_roots = std::move(o.mffc_roots);
	topo_order = std::move(o.topo_order);
	meta = std::move(o.meta);
	has_meta = o.has_meta;
	is_mmap_backed = o.is_mmap_backed;
	mmap_base = o.mmap_base; mmap_len = o.mmap_len; mmap_fd = o.mmap_fd;
	cap_nodes = o.cap_nodes; cap_edges = o.cap_edges;

	o.node_op = nullptr; o.node_flags = nullptr; o.fanin_edge_begin = nullptr;
	o.fanout_count_lvl = nullptr; o.equiv_or_choice = nullptr; o.fanin_lit = nullptr;
	o.fanout_csr_begin = nullptr; o.fanout_lit = nullptr; o.phys_xy_um_q4 = nullptr;
	o.is_mmap_backed = false; o.mmap_base = nullptr; o.mmap_len = 0; o.mmap_fd = -1;
	o.num_nodes = 0; o.num_edges = 0; o.cap_nodes = 0; o.cap_edges = 0;
	return *this;
}

void FlatGraphArena::release() {
	if (fanout_csr_begin) { std::free(fanout_csr_begin); fanout_csr_begin = nullptr; }
	if (fanout_lit)       { std::free(fanout_lit);       fanout_lit = nullptr; }
	if (is_mmap_backed) {
#ifndef _WIN32
		if (mmap_base && mmap_len > 0) munmap(mmap_base, mmap_len);
		if (mmap_fd >= 0) close(mmap_fd);
#endif
		mmap_base = nullptr; mmap_len = 0; mmap_fd = -1;
		is_mmap_backed = false;
		node_op = nullptr; node_flags = nullptr; fanin_edge_begin = nullptr;
		fanout_count_lvl = nullptr; equiv_or_choice = nullptr; fanin_lit = nullptr;
		phys_xy_um_q4 = nullptr;
	} else {
		if (node_op)          std::free(node_op);
		if (node_flags)       std::free(node_flags);
		if (fanin_edge_begin) std::free(fanin_edge_begin);
		if (fanout_count_lvl) std::free(fanout_count_lvl);
		if (equiv_or_choice)  std::free(equiv_or_choice);
		if (fanin_lit)        std::free(fanin_lit);
		if (phys_xy_um_q4)    std::free(phys_xy_um_q4);
		node_op = nullptr; node_flags = nullptr; fanin_edge_begin = nullptr;
		fanout_count_lvl = nullptr; equiv_or_choice = nullptr; fanin_lit = nullptr;
		phys_xy_um_q4 = nullptr;
	}
	mffc_roots.clear();
	topo_order.clear();
	meta = ArenaSidecarMeta{};
	has_meta = false;
	num_nodes = 0; num_edges = 0; num_pis = 0; num_pos = 0; num_dffs = 0; max_level = 0;
	cap_nodes = 0; cap_edges = 0;
}

void FlatGraphArena::allocate(uint32_t n_nodes, uint32_t n_edges, bool alloc_phys_xy) {
	release();
	num_nodes = n_nodes;
	num_edges = n_edges;
	cap_nodes = n_nodes;
	cap_edges = n_edges;
	node_op          = alloc_aligned_64<uint16_t>(n_nodes);
	node_flags       = alloc_aligned_64<uint16_t>(n_nodes);
	fanin_edge_begin = alloc_aligned_64<uint32_t>(static_cast<size_t>(n_nodes) + 1u);
	fanout_count_lvl = alloc_aligned_64<uint32_t>(n_nodes);
	equiv_or_choice  = alloc_aligned_64<uint32_t>(n_nodes);
	if (n_edges > 0)
		fanin_lit = alloc_aligned_64<uint32_t>(n_edges);
	if (alloc_phys_xy && n_nodes > 0)
		phys_xy_um_q4 = alloc_aligned_64<int32_t>(static_cast<size_t>(n_nodes) * 2u);
	for (uint32_t i = 0; i < n_nodes; ++i)
		equiv_or_choice[i] = ARENA_NONE;
}

void FlatGraphArena::build_fanout_and_levels() {
	if (num_nodes == 0) return;
	if (fanout_csr_begin) std::free(fanout_csr_begin);
	if (fanout_lit)       std::free(fanout_lit);
	fanout_csr_begin = alloc_aligned_64<uint32_t>(static_cast<size_t>(num_nodes) + 1u);
	if (num_edges > 0)
		fanout_lit = alloc_aligned_64<uint32_t>(num_edges);

	// O(V + E) radix counting sort for fanout CSR
	for (uint32_t e = 0; e < num_edges; ++e) {
		uint32_t src = arena_lit_id(fanin_lit[e]);
		if (src < num_nodes)
			fanout_csr_begin[src + 1]++;
	}
	for (uint32_t i = 0; i < num_nodes; ++i)
		fanout_csr_begin[i + 1] += fanout_csr_begin[i];

	std::vector<uint32_t> write_ptr(fanout_csr_begin, fanout_csr_begin + num_nodes);
	for (uint32_t dst = 0; dst < num_nodes; ++dst) {
		uint32_t eb = fanin_edge_begin[dst];
		uint32_t ee = fanin_edge_begin[dst + 1];
		for (uint32_t e = eb; e < ee; ++e) {
			uint32_t src = arena_lit_id(fanin_lit[e]);
			uint32_t inv = arena_lit_inv(fanin_lit[e]);
			if (src < num_nodes && write_ptr[src] < num_edges) {
				fanout_lit[write_ptr[src]++] = arena_lit_make(dst, inv);
			}
		}
	}

	// Single-pass levelization (handles both already-topological and arbitrary node ordering)
	uint32_t max_lv = 0;
	bool need_kahn = false;
	for (uint32_t i = 0; i < num_nodes; ++i) {
		uint16_t op = node_op[i];
		if (op == OP_CONST0 || op == OP_PI || op == OP_DFF || op == OP_MACRO_PIN) {
			uint32_t fo = fanout_csr_begin[i + 1] - fanout_csr_begin[i];
			fanout_count_lvl[i] = arena_pack_fo_lvl(fo, 0);
			continue;
		}
		uint32_t eb = fanin_edge_begin[i];
		uint32_t ee = fanin_edge_begin[i + 1];
		uint32_t lv = 0;
		for (uint32_t e = eb; e < ee; ++e) {
			uint32_t src = arena_lit_id(fanin_lit[e]);
			if (src >= i && node_op[src] != OP_CONST0 && node_op[src] != OP_PI &&
			    node_op[src] != OP_DFF && node_op[src] != OP_MACRO_PIN) {
				need_kahn = true;
			}
			uint32_t slv = arena_get_lvl(fanout_count_lvl[src]);
			if (slv + 1u > lv) lv = slv + 1u;
		}
		uint32_t fo = fanout_csr_begin[i + 1] - fanout_csr_begin[i];
		fanout_count_lvl[i] = arena_pack_fo_lvl(fo, lv);
		if (lv > max_lv) max_lv = lv;
	}

	if (need_kahn && num_nodes <= 4000000u) {
		std::vector<uint32_t> indeg(num_nodes, 0);
		std::vector<uint32_t> lvl(num_nodes, 0);
		std::vector<uint32_t> q;
		q.reserve(num_nodes);
		for (uint32_t i = 0; i < num_nodes; ++i) {
			uint16_t op = node_op[i];
			if (op == OP_CONST0 || op == OP_PI || op == OP_DFF || op == OP_MACRO_PIN) {
				q.push_back(i);
				continue;
			}
			uint32_t d = 0;
			for (uint32_t e = fanin_edge_begin[i]; e < fanin_edge_begin[i + 1]; ++e) {
				uint32_t src = arena_lit_id(fanin_lit[e]);
				if (src < num_nodes && src != i) {
					uint16_t sop = node_op[src];
					if (sop != OP_CONST0 && sop != OP_PI && sop != OP_DFF && sop != OP_MACRO_PIN)
						++d;
				}
			}
			indeg[i] = d;
			if (d == 0) q.push_back(i);
		}
		max_lv = 0;
		for (size_t qi = 0; qi < q.size(); ++qi) {
			uint32_t u = q[qi];
			uint32_t ul = lvl[u];
			if (ul > max_lv) max_lv = ul;
			for (uint32_t e = fanout_csr_begin[u]; e < fanout_csr_begin[u + 1]; ++e) {
				uint32_t v = arena_lit_id(fanout_lit[e]);
				if (v >= num_nodes) continue;
				uint16_t vop = node_op[v];
				if (vop == OP_CONST0 || vop == OP_PI || vop == OP_DFF || vop == OP_MACRO_PIN) continue;
				if (ul + 1u > lvl[v]) lvl[v] = ul + 1u;
				if (indeg[v] > 0 && --indeg[v] == 0) q.push_back(v);
			}
		}
		for (uint32_t i = 0; i < num_nodes; ++i) {
			uint32_t fo = fanout_csr_begin[i + 1] - fanout_csr_begin[i];
			fanout_count_lvl[i] = arena_pack_fo_lvl(fo, lvl[i]);
		}
		if (q.size() == num_nodes)
			topo_order = std::move(q);
	}
	max_level = max_lv;
}

void FlatGraphArena::compute_mffc_roots() {
	mffc_roots.clear();
	for (uint32_t i = 0; i < num_nodes; ++i) {
		uint16_t op = node_op[i];
		if (op == OP_CONST0 || op == OP_PI || (node_flags[i] & FLAG_DEAD)) continue;
		uint32_t fo = fanout_count(i);
		if (op == OP_PO || op == OP_DFF || fo >= 2 || fo == 0)
			mffc_roots.push_back(i);
	}
}

std::string FlatGraphArena::compute_sha256() const {
	ArenaSha256 h;
	uint32_t hdr[6] = {num_nodes, num_edges, num_pis, num_pos, num_dffs, max_level};
	h.update(reinterpret_cast<const uint8_t*>(hdr), sizeof(hdr));
	if (num_nodes > 0) {
		h.update(reinterpret_cast<const uint8_t*>(node_op), num_nodes * sizeof(uint16_t));
		h.update(reinterpret_cast<const uint8_t*>(node_flags), num_nodes * sizeof(uint16_t));
		h.update(reinterpret_cast<const uint8_t*>(fanin_edge_begin), (size_t(num_nodes) + 1u) * sizeof(uint32_t));
		h.update(reinterpret_cast<const uint8_t*>(fanout_count_lvl), num_nodes * sizeof(uint32_t));
		h.update(reinterpret_cast<const uint8_t*>(equiv_or_choice), num_nodes * sizeof(uint32_t));
	}
	if (num_edges > 0) {
		h.update(reinterpret_cast<const uint8_t*>(fanin_lit), num_edges * sizeof(uint32_t));
	}
	return h.finish();
}

bool FlatGraphArena::save_mmap(const std::string &path, std::string *out_sha256) const {
#ifdef _WIN32
	(void)path; (void)out_sha256;
	return false;
#else
	size_t off = sizeof(ArenaMmapHeader);
	size_t sz_op   = align64(size_t(num_nodes) * sizeof(uint16_t));
	size_t sz_flg  = align64(size_t(num_nodes) * sizeof(uint16_t));
	size_t sz_fib  = align64((size_t(num_nodes) + 1u) * sizeof(uint32_t));
	size_t sz_folv = align64(size_t(num_nodes) * sizeof(uint32_t));
	size_t sz_eq   = align64(size_t(num_nodes) * sizeof(uint32_t));
	size_t sz_fil  = align64(size_t(num_edges) * sizeof(uint32_t));
	size_t sz_xy   = phys_xy_um_q4 ? align64(size_t(num_nodes) * 2u * sizeof(int32_t)) : 0;

	ArenaMmapHeader hdr{};
	std::memcpy(hdr.magic, "PHXARN02", 8);
	hdr.version = 2;
	hdr.flags = phys_xy_um_q4 ? 1u : 0u;
	hdr.num_nodes = num_nodes;
	hdr.num_edges = num_edges;
	hdr.num_pis = num_pis;
	hdr.num_pos = num_pos;
	hdr.num_dffs = num_dffs;
	hdr.max_level = max_level;
	hdr.generation_epoch = generation_epoch;
	hdr.off_node_op      = off; off += sz_op;
	hdr.off_node_flags   = off; off += sz_flg;
	hdr.off_fanin_begin  = off; off += sz_fib;
	hdr.off_fo_lvl       = off; off += sz_folv;
	hdr.off_equiv_choice = off; off += sz_eq;
	hdr.off_fanin_lit    = off; off += sz_fil;
	hdr.off_phys_xy      = sz_xy ? off : 0; off += sz_xy;
	hdr.total_bytes      = off;

	std::string sha = compute_sha256();
	std::memcpy(hdr.sha256_hex, sha.c_str(), 65);
	if (out_sha256) *out_sha256 = sha;

	std::string tmp_path = path + ".tmp." + std::to_string(getpid());
	int fd = open(tmp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return false;
	if (ftruncate(fd, static_cast<off_t>(off)) != 0) { close(fd); unlink(tmp_path.c_str()); return false; }

	void *base = mmap(nullptr, off, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED) { close(fd); unlink(tmp_path.c_str()); return false; }
	uint8_t *dst = static_cast<uint8_t*>(base);
	std::memcpy(dst, &hdr, sizeof(hdr));
	if (num_nodes > 0) {
		std::memcpy(dst + hdr.off_node_op, node_op, size_t(num_nodes) * sizeof(uint16_t));
		std::memcpy(dst + hdr.off_node_flags, node_flags, size_t(num_nodes) * sizeof(uint16_t));
		std::memcpy(dst + hdr.off_fanin_begin, fanin_edge_begin, (size_t(num_nodes) + 1u) * sizeof(uint32_t));
		std::memcpy(dst + hdr.off_fo_lvl, fanout_count_lvl, size_t(num_nodes) * sizeof(uint32_t));
		std::memcpy(dst + hdr.off_equiv_choice, equiv_or_choice, size_t(num_nodes) * sizeof(uint32_t));
	}
	if (num_edges > 0)
		std::memcpy(dst + hdr.off_fanin_lit, fanin_lit, size_t(num_edges) * sizeof(uint32_t));
	if (sz_xy && phys_xy_um_q4)
		std::memcpy(dst + hdr.off_phys_xy, phys_xy_um_q4, size_t(num_nodes) * 2u * sizeof(int32_t));
	msync(base, off, MS_SYNC);
	munmap(base, off);
	close(fd);
	if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
		unlink(tmp_path.c_str());
		return false;
	}
	return true;
#endif
}

bool FlatGraphArena::load_mmap(const std::string &path, std::string *err_msg, std::string *out_sha256) {
#ifdef _WIN32
	(void)path; (void)out_sha256;
	if (err_msg) *err_msg = "mmap unsupported on Windows";
	return false;
#else
	release();
	int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0) {
		if (err_msg) *err_msg = "open failed: " + path;
		return false;
	}
	struct stat st{};
	if (fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < sizeof(ArenaMmapHeader)) {
		close(fd);
		if (err_msg) *err_msg = "file too small";
		return false;
	}
	size_t fsize = static_cast<size_t>(st.st_size);
	void *base = mmap(nullptr, fsize, PROT_READ, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED) {
		close(fd);
		if (err_msg) *err_msg = "mmap failed";
		return false;
	}
	const ArenaMmapHeader *hdr = static_cast<const ArenaMmapHeader*>(base);
	if (std::memcmp(hdr->magic, "PHXARN02", 8) != 0 || hdr->version != 2 || hdr->total_bytes != fsize) {
		munmap(base, fsize);
		close(fd);
		if (err_msg) *err_msg = "invalid PHXARN02 header or size mismatch";
		return false;
	}
	is_mmap_backed = true;
	mmap_base = base;
	mmap_len = fsize;
	mmap_fd = fd;
	num_nodes = hdr->num_nodes;
	num_edges = hdr->num_edges;
	num_pis   = hdr->num_pis;
	num_pos   = hdr->num_pos;
	num_dffs  = hdr->num_dffs;
	max_level = hdr->max_level;
	generation_epoch = hdr->generation_epoch;

	uint8_t *src = static_cast<uint8_t*>(base);
	node_op          = reinterpret_cast<uint16_t*>(src + hdr->off_node_op);
	node_flags       = reinterpret_cast<uint16_t*>(src + hdr->off_node_flags);
	fanin_edge_begin = reinterpret_cast<uint32_t*>(src + hdr->off_fanin_begin);
	fanout_count_lvl = reinterpret_cast<uint32_t*>(src + hdr->off_fo_lvl);
	equiv_or_choice  = reinterpret_cast<uint32_t*>(src + hdr->off_equiv_choice);
	fanin_lit        = num_edges ? reinterpret_cast<uint32_t*>(src + hdr->off_fanin_lit) : nullptr;
	phys_xy_um_q4    = hdr->off_phys_xy ? reinterpret_cast<int32_t*>(src + hdr->off_phys_xy) : nullptr;

	std::string sha = compute_sha256();
	if (std::strncmp(sha.c_str(), hdr->sha256_hex, 64) != 0) {
		if (err_msg) *err_msg = "SHA-256 checksum mismatch in .phx_arena snapshot";
		release();
		return false;
	}
	if (out_sha256) *out_sha256 = sha;
	return true;
#endif
}

void build_synthetic_tiled_soc_arena(FlatGraphArena &arena, uint32_t target_nodes, uint32_t seed) {
	if (target_nodes < 16) target_nodes = 16;
	uint32_t n_pis = std::max<uint32_t>(8, std::min<uint32_t>(1024, target_nodes / 256));
	uint32_t n_pos = std::max<uint32_t>(4, std::min<uint32_t>(512, target_nodes / 512));
	uint32_t n_body = target_nodes - 1u - n_pis - n_pos;

	// Exactly compute edge count: body nodes have 2 fanins (AIG_AND/XAG_XOR/BUF) or 3 (MIG_MAJ3/MUX2), POs have 1
	// Use deterministic cycle: 0..3 -> 2 fanin (AND/XOR/AND/AND), 4 -> 3 fanin (MAJ3/MUX2)
	uint64_t edges = 0;
	for (uint32_t i = 0; i < n_body; ++i) {
		uint32_t m = i % 8u;
		edges += (m == 4u || m == 7u) ? 3u : 2u;
	}
	edges += n_pos;
	if (edges > UINT32_MAX - 16u) log_error("Synthetic arena edge count overflow.\n");

	arena.allocate(target_nodes, static_cast<uint32_t>(edges), false);
	arena.num_pis = n_pis;
	arena.num_pos = n_pos;
	arena.num_dffs = 0;
	arena.generation_epoch = 1;

	// Node 0: CONST0
	arena.node_op[0] = OP_CONST0;
	arena.node_flags[0] = 0;
	arena.fanin_edge_begin[0] = 0;

	uint32_t eptr = 0;
	for (uint32_t i = 0; i < n_pis; ++i) {
		uint32_t nid = 1u + i;
		arena.node_op[nid] = OP_PI;
		arena.node_flags[nid] = 0;
		arena.fanin_edge_begin[nid] = eptr;
	}

	// Build tiled waves so topological order holds naturally and levels stay realistic (~20-40)
	uint32_t tile_size = 256;
	uint32_t s = seed ? seed : 0x50485831u;
	for (uint32_t i = 0; i < n_body; ++i) {
		uint32_t nid = 1u + n_pis + i;
		arena.fanin_edge_begin[nid] = eptr;
		uint32_t m = i % 8u;
		uint16_t op = (m == 2u) ? OP_XAG_XOR : (m == 4u) ? OP_MIG_MAJ3 : (m == 7u) ? OP_MUX2 : OP_AIG_AND;
		arena.node_op[nid] = op;
		arena.node_flags[nid] = 0;

		uint32_t tile_base = 1u + n_pis + (i / tile_size) * tile_size;
		uint32_t local = i % tile_size;
		uint32_t avail_local = local;
		auto pick_prev = [&]() -> uint32_t {
			uint32_t r = xorshift32(s);
			uint32_t src = 1u;
			if (avail_local >= 4u && (r & 3u) != 0u) {
				// Refer to earlier node in same tile (keeps wave depth bounded)
				uint32_t back = (r >> 2) % std::min<uint32_t>(avail_local, 64u);
				src = tile_base + (local - 1u - back);
			} else {
				src = 1u + ((r >> 2) % n_pis);
			}
			return arena_lit_make(src, (r >> 30) & 1u);
		};
		arena.fanin_lit[eptr++] = pick_prev();
		arena.fanin_lit[eptr++] = pick_prev();
		if (m == 4u || m == 7u)
			arena.fanin_lit[eptr++] = pick_prev();
	}

	uint32_t po_base = 1u + n_pis + n_body;
	for (uint32_t i = 0; i < n_pos; ++i) {
		uint32_t nid = po_base + i;
		arena.fanin_edge_begin[nid] = eptr;
		arena.node_op[nid] = OP_PO;
		arena.node_flags[nid] = 0;
		uint32_t src = (n_body > 0) ? (1u + n_pis + (n_body - 1u - (i % std::min<uint32_t>(n_body, tile_size)))) : (1u + (i % n_pis));
		arena.fanin_lit[eptr++] = arena_lit_make(src, i & 1u);
	}
	arena.fanin_edge_begin[target_nodes] = eptr;
}

void extract_arena_from_module(RTLIL::Module *mod, FlatGraphArena &arena) {
	SigMap sigmap(mod);
	std::vector<uint16_t> ops;
	std::vector<uint16_t> flags;
	std::vector<uint32_t> fin_beg;
	std::vector<uint32_t> fin_lits;
	ArenaSidecarMeta meta;
	meta.domain_names.push_back(""); // index 0 = default

	std::unordered_map<std::string, uint16_t> domain_id;
	domain_id[""] = 0;
	auto intern_domain = [&](const std::string &dom) -> uint16_t {
		auto it = domain_id.find(dom);
		if (it != domain_id.end()) return it->second;
		uint16_t id = static_cast<uint16_t>(std::min<size_t>(meta.domain_names.size(), 15));
		if (meta.domain_names.size() < 16) meta.domain_names.push_back(dom);
		domain_id[dom] = id;
		return id;
	};

	auto add_node = [&](uint16_t op, uint16_t flg, const std::string &name, const std::string &ctype = "") -> uint32_t {
		uint32_t id = static_cast<uint32_t>(ops.size());
		ops.push_back(op);
		flags.push_back(flg);
		fin_beg.push_back(static_cast<uint32_t>(fin_lits.size()));
		meta.node_names.push_back(name);
		meta.cell_types.push_back(ctype);
		return id;
	};

	// Node 0: CONST0
	add_node(OP_CONST0, 0, "$const0");

	dict<RTLIL::SigBit, uint32_t> bit_to_lit;
	bit_to_lit[RTLIL::S0] = ARENA_LIT0;
	bit_to_lit[RTLIL::S1] = ARENA_LIT1;
	bit_to_lit[RTLIL::Sx] = ARENA_LIT0;
	bit_to_lit[RTLIL::Sz] = ARENA_LIT0;

	std::vector<RTLIL::Wire*> sorted_wires;
	for (auto *w : mod->wires()) sorted_wires.push_back(w);
	std::sort(sorted_wires.begin(), sorted_wires.end(), RTLIL::sort_by_name_id<RTLIL::Wire>());

	RTLIL::IdString attr_upf = mod->twines().add("\\phoenix_upf_domain");
	RTLIL::IdString attr_dt  = mod->twines().add("\\dont_touch");
	auto read_upf_dom = [&](AttrSource src) -> uint16_t {
		auto v = export_attribute(src, attr_upf);
		if (v && !v->decode_string().empty()) return intern_domain(v->decode_string());
		return 0;
	};
	auto read_dt = [&](AttrSource src) -> bool {
		auto v = export_attribute(src, attr_dt);
		return v && v->as_bool();
	};
	// Primary inputs
	for (auto *w : sorted_wires) {
		if (!w->port_input) continue;
		uint16_t dom = read_upf_dom(w);
		uint16_t flg = static_cast<uint16_t>((dom & 0xFu) << FLAG_DOMAIN_SHIFT);
		if (w->get_bool_attribute(ID::keep)) flg |= FLAG_KEEP;
		std::string wn = mod->twines().str(w->name.ref());
		for (int b = 0; b < w->width; ++b) {
			RTLIL::SigBit sb = sigmap(RTLIL::SigBit(w, b));
			std::string nm = w->width == 1 ? wn : (wn + "[" + std::to_string(b) + "]");
			uint32_t nid = add_node(OP_PI, flg, nm);
			bit_to_lit[sb] = arena_lit_make(nid, 0);
			bit_to_lit[RTLIL::SigBit(w, b)] = arena_lit_make(nid, 0);
			meta.pi_nodes.push_back(nid);
		}
	}

	std::vector<RTLIL::Cell*> sorted_cells;
	for (auto *c : mod->cells()) sorted_cells.push_back(c);
	std::sort(sorted_cells.begin(), sorted_cells.end(), RTLIL::sort_by_name_id<RTLIL::Cell>());

	struct PendingCell {
		uint32_t nid;
		RTLIL::Cell *cell;
		std::vector<RTLIL::SigBit> inputs;
		std::vector<std::string> in_pins;
	};
	std::vector<PendingCell> pending;

	// Create nodes for every cell output bit first
	for (auto *c : sorted_cells) {
		uint16_t dom = read_upf_dom(c);
		uint16_t base_flg = static_cast<uint16_t>((dom & 0xFu) << FLAG_DOMAIN_SHIFT);
		if (c->get_bool_attribute(ID::keep)) base_flg |= FLAG_KEEP;
		if (read_dt(c)) base_flg |= FLAG_DONT_TOUCH;

		bool is_ff = c->type.in(ID($_DFF_P_), ID($_DFF_N_), ID($_DFF_PP0_), ID($_DFF_PP1_),
		                        ID($_DFF_PN0_), ID($_DFF_PN1_), ID($_SDFF_PP0_), ID($_SDFF_PP1_),
		                        ID($_DFFE_PP_), ID($_DFFE_PN_), ID($dff), ID($adff), ID($sdff), ID($dffe));
		uint16_t op = OP_STDCELL;
		uint16_t inv = 0;
		std::vector<std::string> in_pins;
		std::string ctype_s = mod->twines().str(c->type);
		std::string cname_s = mod->twines().str(c->name.ref());
		if (c->type == ID($_AND_))      { op = OP_AIG_AND; in_pins = {"A", "B"}; }
		else if (c->type == ID($_NAND_)) { op = OP_AIG_AND; inv = FLAG_INV_OUT; in_pins = {"A", "B"}; }
		else if (c->type == ID($_OR_))   { op = OP_AIG_OR; in_pins = {"A", "B"}; }
		else if (c->type == ID($_NOR_))  { op = OP_AIG_OR; inv = FLAG_INV_OUT; in_pins = {"A", "B"}; }
		else if (c->type == ID($_XOR_))  { op = OP_XAG_XOR; in_pins = {"A", "B"}; }
		else if (c->type == ID($_XNOR_)) { op = OP_XAG_XOR; inv = FLAG_INV_OUT; in_pins = {"A", "B"}; }
		else if (c->type == ID($_NOT_))  { op = OP_BUF; inv = FLAG_INV_OUT; in_pins = {"A"}; }
		else if (c->type == ID($_BUF_))  { op = OP_BUF; in_pins = {"A"}; }
		else if (c->type == ID($_MUX_))  { op = OP_MUX2; in_pins = {"A", "B", "S"}; }
		else if (is_ff)                  { op = OP_DFF; base_flg |= FLAG_IS_SEQ; in_pins = {"D"}; }
		else if (!ctype_s.empty() && ctype_s[0] == '\\') {
			RTLIL::Module *sub = mod->design ? mod->design->module(c->type) : nullptr;
			if (sub && sub->get_blackbox_attribute()) op = OP_MACRO_PIN;
			else op = OP_STDCELL;
		}

		if (op == OP_AIG_AND || op == OP_AIG_OR || op == OP_XAG_XOR || op == OP_BUF || op == OP_MUX2) {
			if (c->hasPort(ID::Y) && c->getPort(ID::Y).size() == 1) {
				uint32_t nid = add_node(op, base_flg | inv, cname_s, ctype_s);
				RTLIL::SigBit yb = sigmap(c->getPort(ID::Y)[0]);
				bit_to_lit[yb] = arena_lit_make(nid, 0);
				bit_to_lit[c->getPort(ID::Y)[0]] = arena_lit_make(nid, 0);
				std::vector<RTLIL::SigBit> ins;
				for (const auto &pn : in_pins) {
					RTLIL::IdString pid = mod->twines().add("\\" + pn);
					if (c->hasPort(pid) && c->getPort(pid).size() >= 1)
						ins.push_back(sigmap(c->getPort(pid)[0]));
				}
				pending.push_back({nid, c, std::move(ins), in_pins});
				continue;
			}
		}

		// Generic multi-port cell / DFF / stdcell / macro pin
		std::vector<std::string> conn_in_pins;
		std::vector<RTLIL::SigBit> conn_in_bits;
		std::vector<std::pair<std::string, RTLIL::SigSpec>> conn_outs;
		for (auto &kv : c->connections()) {
			std::string pn = mod->twines().str(kv.first);
			if (!pn.empty() && pn[0] == '\\') pn = pn.substr(1);
			if (pn == "Y" || pn == "Q" || pn == "QN" || pn == "S" ||
			    pn == "CO" || pn == "CON" || pn == "SN") {
				conn_outs.push_back({pn, kv.second});
			} else {
				for (int bi = 0; bi < kv.second.size(); ++bi) {
					conn_in_pins.push_back(pn);
					conn_in_bits.push_back(sigmap(kv.second[bi]));
				}
			}
		}
		if (conn_outs.empty()) {
			uint32_t nid = add_node(op, base_flg, cname_s, ctype_s);
			meta.stdcell_input_pins[nid] = conn_in_pins;
			if (op == OP_DFF) meta.dff_nodes.push_back(nid);
			pending.push_back({nid, c, std::move(conn_in_bits), conn_in_pins});
		} else {
			for (size_t oi = 0; oi < conn_outs.size(); ++oi) {
				for (int bi = 0; bi < conn_outs[oi].second.size(); ++bi) {
					uint32_t nid = add_node(op, base_flg, cname_s, ctype_s);
					meta.stdcell_output_pins[nid] = conn_outs[oi].first;
					meta.stdcell_input_pins[nid] = conn_in_pins;
					if (op == OP_DFF) meta.dff_nodes.push_back(nid);
					RTLIL::SigBit yb = sigmap(conn_outs[oi].second[bi]);
					bit_to_lit[yb] = arena_lit_make(nid, 0);
					bit_to_lit[conn_outs[oi].second[bi]] = arena_lit_make(nid, 0);
					pending.push_back({nid, c, conn_in_bits, conn_in_pins});
				}
			}
		}
	}

	// Reserve PO nodes
	std::vector<std::pair<uint32_t, RTLIL::SigBit>> po_bindings;
	for (auto *w : sorted_wires) {
		if (!w->port_output) continue;
		uint16_t dom = read_upf_dom(w);
		uint16_t flg = static_cast<uint16_t>((dom & 0xFu) << FLAG_DOMAIN_SHIFT);
		if (w->get_bool_attribute(ID::keep)) flg |= FLAG_KEEP;
		std::string wn = mod->twines().str(w->name.ref());
		for (int b = 0; b < w->width; ++b) {
			std::string nm = w->width == 1 ? wn : (wn + "[" + std::to_string(b) + "]");
			uint32_t nid = add_node(OP_PO, flg, nm);
			meta.po_nodes.push_back(nid);
			po_bindings.push_back({nid, sigmap(RTLIL::SigBit(w, b))});
		}
	}

	// Populate CSR edges cleanly in node-ID order
	uint32_t n_nodes = static_cast<uint32_t>(ops.size());
	std::vector<std::vector<uint32_t>> adj(n_nodes);
	for (auto &pc : pending) {
		auto &dst = adj[pc.nid];
		for (const auto &ib : pc.inputs) {
			auto it = bit_to_lit.find(ib);
			dst.push_back(it != bit_to_lit.end() ? it->second : ARENA_LIT0);
		}
	}
	for (auto &pb : po_bindings) {
		auto it = bit_to_lit.find(pb.second);
		adj[pb.first].push_back(it != bit_to_lit.end() ? it->second : ARENA_LIT0);
	}

	uint32_t total_edges = 0;
	for (uint32_t i = 0; i < n_nodes; ++i)
		total_edges += static_cast<uint32_t>(adj[i].size());

	arena.allocate(n_nodes, total_edges, false);
	arena.num_pis = static_cast<uint32_t>(meta.pi_nodes.size());
	arena.num_pos = static_cast<uint32_t>(meta.po_nodes.size());
	arena.num_dffs = static_cast<uint32_t>(meta.dff_nodes.size());
	arena.generation_epoch = mod->conn_epoch_;

	uint32_t eptr = 0;
	for (uint32_t i = 0; i < n_nodes; ++i) {
		arena.node_op[i] = ops[i];
		arena.node_flags[i] = flags[i];
		arena.fanin_edge_begin[i] = eptr;
		for (uint32_t lit : adj[i])
			arena.fanin_lit[eptr++] = lit;
	}
	arena.fanin_edge_begin[n_nodes] = eptr;
	arena.meta = std::move(meta);
	arena.has_meta = true;
	arena.build_fanout_and_levels();
}

void commit_arena_to_module(const FlatGraphArena &arena, RTLIL::Module *mod, bool replace_comb_only) {
	if (!arena.has_meta || mod == nullptr) return;
	RTLIL::IdString attr_upf = mod->twines().add("\\phoenix_upf_domain");
	RTLIL::IdString attr_dt  = mod->twines().add("\\dont_touch");
	std::unordered_map<std::string, uint32_t> name_to_nid;
	for (uint32_t i = 0; i < arena.num_nodes; ++i) {
		if (!arena.meta.node_names[i].empty())
			name_to_nid[arena.meta.node_names[i]] = i;
	}
	std::vector<RTLIL::Cell*> to_remove;
	for (auto *c : mod->cells()) {
		auto it = name_to_nid.find(mod->twines().str(c->name.ref()));
		if (it == name_to_nid.end()) continue;
		uint32_t nid = it->second;
		uint16_t flg = arena.node_flags[nid];
		if ((flg & FLAG_DEAD) && !(flg & FLAG_KEEP) && !(flg & FLAG_DONT_TOUCH)) {
			if (!replace_comb_only || !(flg & FLAG_IS_SEQ))
				to_remove.push_back(c);
			continue;
		}
		if (flg & FLAG_KEEP) c->set_bool_attribute(ID::keep, true);
		if (flg & FLAG_DONT_TOUCH) import_attribute(c, attr_dt, RTLIL::Const(1));
		uint16_t dom = (flg & FLAG_DOMAIN_MASK) >> FLAG_DOMAIN_SHIFT;
		if (dom > 0 && dom < arena.meta.domain_names.size())
			import_attribute(c, attr_upf, RTLIL::Const(arena.meta.domain_names[dom]));
	}
	for (auto *c : to_remove)
		mod->remove(c);
	mod->conn_epoch_++;
}

void populate_rtlil_from_arena(const FlatGraphArena &arena, RTLIL::Module *mod) {
	std::vector<RTLIL::SigBit> node_sig(arena.num_nodes, RTLIL::S0);
	for (uint32_t i = 1; i < arena.num_nodes; ++i) {
		uint16_t op = arena.node_op[i];
		if (op == OP_PI) {
			RTLIL::Wire *w = mod->addWire(mod->twines().add("\\pi_" + std::to_string(i)), 1);
			w->port_input = true;
			node_sig[i] = RTLIL::SigBit(w);
		} else if (op == OP_PO) {
			RTLIL::Wire *w = mod->addWire(mod->twines().add("\\po_" + std::to_string(i)), 1);
			w->port_output = true;
			node_sig[i] = RTLIL::SigBit(w);
		} else if (op != OP_CONST0) {
			RTLIL::Wire *w = mod->addWire(mod->twines().add("\\n_" + std::to_string(i)), 1);
			node_sig[i] = RTLIL::SigBit(w);
		}
	}
	auto get_bit = [&](uint32_t lit) -> RTLIL::SigBit {
		RTLIL::SigBit b = node_sig[arena_lit_id(lit)];
		if (arena_lit_inv(lit)) {
			if (b == RTLIL::S0) return RTLIL::S1;
			if (b == RTLIL::S1) return RTLIL::S0;
			RTLIL::Wire *iw = mod->addWire(NEW_ID, 1);
			mod->addNotGate(NEW_ID, b, iw);
			return RTLIL::SigBit(iw);
		}
		return b;
	};
	for (uint32_t i = 1; i < arena.num_nodes; ++i) {
		uint16_t op = arena.node_op[i];
		uint32_t fc = arena.fanin_count(i);
		if (op == OP_AIG_AND && fc >= 2) {
			mod->addAndGate(NEW_ID, get_bit(arena.fanin_at(i, 0)), get_bit(arena.fanin_at(i, 1)), node_sig[i]);
		} else if (op == OP_AIG_OR && fc >= 2) {
			mod->addOrGate(NEW_ID, get_bit(arena.fanin_at(i, 0)), get_bit(arena.fanin_at(i, 1)), node_sig[i]);
		} else if (op == OP_XAG_XOR && fc >= 2) {
			mod->addXorGate(NEW_ID, get_bit(arena.fanin_at(i, 0)), get_bit(arena.fanin_at(i, 1)), node_sig[i]);
		} else if (op == OP_MIG_MAJ3 && fc >= 3) {
			RTLIL::SigBit a = get_bit(arena.fanin_at(i, 0));
			RTLIL::SigBit b = get_bit(arena.fanin_at(i, 1));
			RTLIL::SigBit c = get_bit(arena.fanin_at(i, 2));
			RTLIL::Wire *ab = mod->addWire(NEW_ID, 1), *ac = mod->addWire(NEW_ID, 1), *bc = mod->addWire(NEW_ID, 1), *abac = mod->addWire(NEW_ID, 1);
			mod->addAndGate(NEW_ID, a, b, ab);
			mod->addAndGate(NEW_ID, a, c, ac);
			mod->addAndGate(NEW_ID, b, c, bc);
			mod->addOrGate(NEW_ID, ab, ac, abac);
			mod->addOrGate(NEW_ID, abac, bc, node_sig[i]);
		} else if (op == OP_MUX2 && fc >= 3) {
			mod->addMuxGate(NEW_ID, get_bit(arena.fanin_at(i, 0)), get_bit(arena.fanin_at(i, 1)), get_bit(arena.fanin_at(i, 2)), node_sig[i]);
		} else if (op == OP_BUF && fc >= 1) {
			if (arena.node_flags[i] & FLAG_INV_OUT)
				mod->addNotGate(NEW_ID, get_bit(arena.fanin_at(i, 0)), node_sig[i]);
			else
				mod->connect(node_sig[i], get_bit(arena.fanin_at(i, 0)));
		} else if (op == OP_PO && fc >= 1) {
			mod->connect(node_sig[i], get_bit(arena.fanin_at(i, 0)));
		}
	}
	mod->fixup_ports();
}

// ============================================================================
// Yosys Pass: phoenix_arena_sync (Wave Y1 / M9 CLI driver & self-verifier)
// ============================================================================

struct PhoenixArenaSyncPass : public Pass {
	PhoenixArenaSyncPass() : Pass("phoenix_arena_sync", "Wave Y1 FlatGraphArena (16 B/node CSR/SoA), mmap snapshot, PackedSigChunk & WorkStealingPool") {}

	void help() override {
		log("\n");
		log("    phoenix_arena_sync [-extract] [-commit] [-mmap_out <file.phx_arena>]\n");
		log("                       [-mmap_in <file.phx_arena>] [-bench_nodes <N>]\n");
		log("                       [-threads <T>] [-verify_packed_sig] [-verify_interner]\n");
		log("                       [-report_json <out.json>]\n");
		log("\n");
		log("Synchronizes RTLIL::Module <-> 64B-aligned 16 B/node CSR/SoA FlatGraphArena,\n");
		log("persists zero-copy mmap snapshots with SHA-256 verification, and benchmarks\n");
		log("10M+-node arena construction, PackedSigChunk bus compression, EpochSigMap,\n");
		log("64-shard IdString interning, and deterministic Chase-Lev work stealing.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		bool do_extract = false, do_commit = false;
		bool verify_packed_sig = false, verify_interner = false;
		std::string mmap_out, mmap_in, report_json;
		uint32_t bench_nodes = 0;
		int threads = 0;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-extract") do_extract = true;
			else if (args[argidx] == "-commit") do_commit = true;
			else if (args[argidx] == "-verify_packed_sig") verify_packed_sig = true;
			else if (args[argidx] == "-verify_interner") verify_interner = true;
			else if (args[argidx] == "-mmap_out" && argidx + 1 < args.size()) mmap_out = args[++argidx];
			else if (args[argidx] == "-mmap_in" && argidx + 1 < args.size()) mmap_in = args[++argidx];
			else if (args[argidx] == "-bench_nodes" && argidx + 1 < args.size()) bench_nodes = static_cast<uint32_t>(std::strtoul(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-threads" && argidx + 1 < args.size()) threads = std::atoi(args[++argidx].c_str());
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		FlatGraphArena arena;
		double build_ms = 0.0, mmap_save_ms = 0.0, mmap_load_ms = 0.0, levels_ms = 0.0;
		std::string saved_sha, loaded_sha, mod_name;
		bool mmap_roundtrip_ok = true;
		uint64_t det_hash = 0;
		bool packed_sig_ok = true;
		size_t packed_chunks = 0;
		size_t packed_bytes = 0;
		uint64_t epoch_hits = 0, epoch_rebuilds = 0;
		bool interner_ok = true;
		size_t interner_unique = 0;

		if (bench_nodes > 0) {
			auto tb = std::chrono::steady_clock::now();
			build_synthetic_tiled_soc_arena(arena, bench_nodes);
			build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb).count();
			auto tl = std::chrono::steady_clock::now();
			arena.build_fanout_and_levels();
			levels_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tl).count();
		} else if (!mmap_in.empty() && !do_extract) {
			auto tl = std::chrono::steady_clock::now();
			std::string err;
			if (!arena.load_mmap(mmap_in, &err, &loaded_sha))
				log_error("phoenix_arena_sync: failed to load mmap '%s': %s\n", mmap_in.c_str(), err.c_str());
			mmap_load_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tl).count();
		} else {
			RTLIL::Module *top = design->top_module();
			if (!top) {
				auto mods = design->selected_modules();
				if (!mods.empty()) top = mods.front();
			}
			if (top && (do_extract || do_commit || !mmap_out.empty())) {
				mod_name = top->name.str();
				auto tb = std::chrono::steady_clock::now();
				extract_arena_from_module(top, arena);
				build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb).count();
				if (do_commit)
					commit_arena_to_module(arena, top, false);
			}
		}

		if (arena.num_nodes > 0) {
			WorkStealingPool pool(threads);
			// Deterministic fixed-grain reduction over node_op + fanin_edge_begin (identical across -j 1,4,16,32)
			size_t grain = 65536;
			det_hash = pool.parallel_reduce_deterministic<uint64_t>(
				arena.num_nodes, grain, 0ULL,
				[&](size_t lo, size_t hi) -> uint64_t {
					uint64_t h = 14695981039346656037ULL ^ static_cast<uint64_t>(lo);
					h = fnv1a_bytes(arena.node_op + lo, (hi - lo) * sizeof(uint16_t), h);
					h = fnv1a_bytes(arena.node_flags + lo, (hi - lo) * sizeof(uint16_t), h);
					h = fnv1a_bytes(arena.fanin_edge_begin + lo, (hi - lo) * sizeof(uint32_t), h);
					return h;
				},
				[](uint64_t a, uint64_t b) -> uint64_t {
					uint64_t h = a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
					return h;
				});
		}

		if (!mmap_out.empty() && arena.num_nodes > 0) {
			auto ts = std::chrono::steady_clock::now();
			if (!arena.save_mmap(mmap_out, &saved_sha))
				log_error("phoenix_arena_sync: save_mmap failed for '%s'\n", mmap_out.c_str());
			mmap_save_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ts).count();

			// Verify zero-copy load roundtrip immediately if requested via both flags
			if (mmap_in == mmap_out) {
				FlatGraphArena reloaded;
				std::string err;
				auto tl = std::chrono::steady_clock::now();
				mmap_roundtrip_ok = reloaded.load_mmap(mmap_in, &err, &loaded_sha) && (loaded_sha == saved_sha);
				mmap_load_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tl).count();
				if (!mmap_roundtrip_ok)
					log_error("phoenix_arena_sync: mmap roundtrip failed: %s\n", err.c_str());
			}
		}

		if (verify_packed_sig) {
			RTLIL::Design tmp_d;
			RTLIL::Module *m = tmp_d.addModule(tmp_d.twines().add("\\ps_test"));
			RTLIL::Wire *w4096 = m->addWire(m->twines().add("\\wide_bus"), 4096);
			RTLIL::Wire *w64 = m->addWire(m->twines().add("\\small_bus"), 64);
			RTLIL::SigSpec orig(w4096);
			orig.append(RTLIL::Const(RTLIL::S0, 128));
			orig.append(RTLIL::SigSpec(w64, 16, 32));
			PackedSigSpec pss;
			std::unordered_map<RTLIL::Wire*, uint32_t> wm;
			pss.from_sigspec(orig, wm);
			packed_chunks = pss.chunks.size();
			packed_bytes = pss.chunk_bytes();
			RTLIL::SigSpec back = pss.to_sigspec();
			packed_sig_ok = (back == orig) && (packed_chunks == 3) && (packed_bytes == 48);

			EpochSigMap esm;
			esm.sync(m); // rebuild #1
			esm.sync(m); // hit #1
			esm.sync(m); // hit #2
			m->connect(RTLIL::SigSpec(w64, 0, 8), RTLIL::Const(0, 8));
			esm.sync(m); // rebuild #2
			esm.sync(m); // hit #3
			epoch_hits = esm.cache_hits();
			epoch_rebuilds = esm.rebuilds();
			packed_sig_ok = packed_sig_ok && (epoch_rebuilds == 2) && (epoch_hits == 3);
			if (!packed_sig_ok)
				log_error("phoenix_arena_sync: PackedSigChunk/EpochSigMap verification FAILED!\n");
		}

		if (verify_interner) {
			ShardedIdInterner i1, i2;
			const size_t N = 4096;
			WorkStealingPool p1(1), p2(std::max(2, threads > 0 ? threads : 4));
			p1.parallel_for(N, 128, [&](size_t, size_t lo, size_t hi) {
				for (size_t k = lo; k < hi; ++k)
					i1.intern_local("net_sig_" + std::to_string((k * 2654435761u) % N));
			});
			p2.parallel_for(N, 64, [&](size_t, size_t lo, size_t hi) {
				for (size_t k = lo; k < hi; ++k)
					i2.intern_local("net_sig_" + std::to_string(((N - 1 - k) * 2654435761u) % N));
			});
			std::vector<std::string> v1, v2;
			i1.finalize_deterministic_ids(v1);
			i2.finalize_deterministic_ids(v2);
			interner_unique = v1.size();
			interner_ok = (v1 == v2) && (v1.size() == N);
			if (!interner_ok)
				log_error("phoenix_arena_sync: ShardedIdInterner determinism FAILED!\n");
		}

		double total_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		double core_mb = static_cast<double>(arena.core_arena_bytes()) / (1024.0 * 1024.0);
		double total_mb = static_cast<double>(arena.total_allocated_bytes()) / (1024.0 * 1024.0);
		std::string sha_final = !saved_sha.empty() ? saved_sha : (!loaded_sha.empty() ? loaded_sha : arena.compute_sha256());

		log("phoenix_arena_sync: nodes=%u edges=%u core=%.2fMiB (%.1fB/node) total=%.2fMiB max_lvl=%u build=%.2fms lvl=%.2fms det_hash=%016llx\n",
		    arena.num_nodes, arena.num_edges, core_mb,
		    static_cast<double>(FlatGraphArena::core_bytes_per_node()),
		    total_mb, arena.max_level, build_ms, levels_ms,
		    static_cast<unsigned long long>(det_hash));

		if (!report_json.empty()) {
			std::ostringstream hs;
			hs << std::hex << std::setfill('0') << std::setw(16) << det_hash;
			std::ofstream ofs(report_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.yosys.arena_sync.v2\",\n"
			    << "  \"module\": \"" << arena_json_esc(mod_name) << "\",\n"
			    << "  \"num_nodes\": " << arena.num_nodes << ",\n"
			    << "  \"num_edges\": " << arena.num_edges << ",\n"
			    << "  \"num_pis\": " << arena.num_pis << ",\n"
			    << "  \"num_pos\": " << arena.num_pos << ",\n"
			    << "  \"num_dffs\": " << arena.num_dffs << ",\n"
			    << "  \"max_level\": " << arena.max_level << ",\n"
			    << "  \"core_bytes_per_node\": " << FlatGraphArena::core_bytes_per_node() << ",\n"
			    << "  \"core_arena_mb\": " << core_mb << ",\n"
			    << "  \"total_arena_mb\": " << total_mb << ",\n"
			    << "  \"build_ms\": " << build_ms << ",\n"
			    << "  \"levels_ms\": " << levels_ms << ",\n"
			    << "  \"mmap_save_ms\": " << mmap_save_ms << ",\n"
			    << "  \"mmap_load_ms\": " << mmap_load_ms << ",\n"
			    << "  \"mmap_roundtrip_ok\": " << (mmap_roundtrip_ok ? "true" : "false") << ",\n"
			    << "  \"threads_requested\": " << threads << ",\n"
			    << "  \"deterministic_hash64\": \"" << hs.str() << "\",\n"
			    << "  \"arena_sha256\": \"" << sha_final << "\",\n"
			    << "  \"packed_sig_ok\": " << (packed_sig_ok ? "true" : "false") << ",\n"
			    << "  \"packed_sig_chunks\": " << packed_chunks << ",\n"
			    << "  \"packed_sig_bytes\": " << packed_bytes << ",\n"
			    << "  \"epoch_sigmap_hits\": " << epoch_hits << ",\n"
			    << "  \"epoch_sigmap_rebuilds\": " << epoch_rebuilds << ",\n"
			    << "  \"interner_ok\": " << (interner_ok ? "true" : "false") << ",\n"
			    << "  \"interner_unique\": " << interner_unique << ",\n"
			    << "  \"elapsed_ms\": " << total_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixArenaSyncPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
