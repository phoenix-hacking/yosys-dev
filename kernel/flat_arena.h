/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / ARN-01..06)
 *
 *  64-byte cache-line-aligned CSR/SoA FlatGraphArena (exact 16 bytes/node core),
 *  O(V+E) radix fanout CSR & topological levelizer, MFFC root indexer, zero-copy
 *  mmap (.phx_arena) snapshots with FIPS 180-4 SHA-256 verification, and
 *  bi-directional lazy RTLIL::Module synchronization.
 */

#ifndef PHOENIX_FLAT_ARENA_H
#define PHOENIX_FLAT_ARENA_H

#include "kernel/rtlil.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

enum FlatNodeOp : uint16_t {
	OP_CONST0    = 0,
	OP_PI        = 1,
	OP_PO        = 2,
	OP_AIG_AND   = 3,
	OP_MIG_MAJ3  = 4,
	OP_XAG_XOR   = 5,
	OP_MUX2      = 6,
	OP_DFF       = 7,
	OP_STDCELL   = 8,
	OP_MACRO_PIN = 9,
	OP_BUF       = 10,
	OP_AIG_OR    = 11,
	OP_COUNT     = 12
};

// node_flags bit layout
static constexpr uint16_t FLAG_INV_OUT       = 1u << 0;
static constexpr uint16_t FLAG_CHOICE_HEAD   = 1u << 1;
static constexpr uint16_t FLAG_DONT_TOUCH    = 1u << 2;
static constexpr uint16_t FLAG_KEEP          = 1u << 3;
static constexpr uint16_t FLAG_DEAD          = 1u << 4;
static constexpr uint16_t FLAG_IS_SEQ        = 1u << 5;
static constexpr uint16_t FLAG_DOMAIN_SHIFT  = 8u;
static constexpr uint16_t FLAG_DOMAIN_MASK   = 0x0Fu << 8;
static constexpr uint16_t FLAG_VT_SHIFT      = 12u;
static constexpr uint16_t FLAG_VT_MASK       = 0x0Fu << 12;

static constexpr uint32_t ARENA_NONE         = std::numeric_limits<uint32_t>::max();
static constexpr uint32_t ARENA_LIT0         = 0u; // node 0 = CONST0, inv 0
static constexpr uint32_t ARENA_LIT1         = 1u; // node 0 = CONST0, inv 1

inline constexpr uint32_t arena_lit_make(uint32_t node_id, uint32_t inv = 0u) {
	return (node_id << 1) | (inv & 1u);
}
inline constexpr uint32_t arena_lit_id(uint32_t lit) { return lit >> 1; }
inline constexpr uint32_t arena_lit_inv(uint32_t lit) { return lit & 1u; }
inline constexpr uint32_t arena_lit_not(uint32_t lit) { return lit ^ 1u; }

inline constexpr uint32_t arena_pack_fo_lvl(uint32_t fanout_deg, uint32_t level) {
	uint32_t fo = fanout_deg > 0xFFFFFu ? 0xFFFFFu : fanout_deg;
	uint32_t lv = level > 0xFFFu ? 0xFFFu : level;
	return (fo << 12) | lv;
}
inline constexpr uint32_t arena_get_fo(uint32_t packed) { return packed >> 12; }
inline constexpr uint32_t arena_get_lvl(uint32_t packed) { return packed & 0xFFFu; }

// Exact core per-node SoA footprint compile-time check:
//   node_op (2) + node_flags (2) + fanin_edge_begin (4) + fanout_count_lvl (4) + equiv_or_choice (4) = 16 bytes
struct ArenaNodeCoreBytesCheck {
	uint16_t op;
	uint16_t flags;
	uint32_t fanin_edge_begin;
	uint32_t fanout_count_lvl;
	uint32_t equiv_or_choice;
};
static_assert(sizeof(ArenaNodeCoreBytesCheck) == 16, "FlatGraphArena core SoA footprint must be exactly 16 B/node");

// Sidecar metadata preserving RTLIL identity & attributes across roundtrips (not allocated in pure bench mode)
struct ArenaSidecarMeta {
	std::vector<std::string> node_names;
	std::vector<std::string> cell_types;
	std::vector<std::string> domain_names; // index 0 = ""
	std::vector<uint32_t> pi_nodes;
	std::vector<uint32_t> po_nodes;
	std::vector<uint32_t> dff_nodes;
	std::unordered_map<uint32_t, std::string> stdcell_output_pins;
	std::unordered_map<uint32_t, std::vector<std::string>> stdcell_input_pins;
	std::unordered_map<uint32_t, std::string> dff_clk_expr;
};

struct alignas(64) FlatGraphArena {
	uint32_t num_nodes = 0;
	uint32_t num_edges = 0;
	uint32_t num_pis   = 0;
	uint32_t num_pos   = 0;
	uint32_t num_dffs  = 0;
	uint32_t max_level = 0;
	uint64_t generation_epoch = 0;

	// Core 16 B/node cache-line-aligned SoA streams
	uint16_t *node_op          = nullptr; // [num_nodes]
	uint16_t *node_flags       = nullptr; // [num_nodes]
	uint32_t *fanin_edge_begin = nullptr; // [num_nodes + 1]
	uint32_t *fanout_count_lvl = nullptr; // [num_nodes]
	uint32_t *equiv_or_choice  = nullptr; // [num_nodes]

	// CSR edge streams
	uint32_t *fanin_lit        = nullptr; // [num_edges]
	uint32_t *fanout_csr_begin = nullptr; // [num_nodes + 1] (lazy)
	uint32_t *fanout_lit       = nullptr; // [num_edges]     (lazy)

	// Optional physical placement sidecar: packed (x_q16, y_q16) in um (1/16 um precision)
	int32_t  *phys_xy_um_q4    = nullptr; // [num_nodes * 2] or nullptr

	// Optional MFFC root index (built lazily by compute_mffc_roots())
	std::vector<uint32_t> mffc_roots;
	std::vector<uint32_t> topo_order;

	// Sidecar for lossless RTLIL <-> Arena sync
	ArenaSidecarMeta meta;
	bool has_meta = false;

	// Backing allocation state
	bool is_mmap_backed = false;
	void *mmap_base = nullptr;
	size_t mmap_len = 0;
	int mmap_fd = -1;
	uint32_t cap_nodes = 0;
	uint32_t cap_edges = 0;

	FlatGraphArena() = default;
	~FlatGraphArena();

	FlatGraphArena(const FlatGraphArena &) = delete;
	FlatGraphArena &operator=(const FlatGraphArena &) = delete;
	FlatGraphArena(FlatGraphArena &&o) noexcept;
	FlatGraphArena &operator=(FlatGraphArena &&o) noexcept;

	void release();
	void allocate(uint32_t n_nodes, uint32_t n_edges, bool alloc_phys_xy = false);
	void build_fanout_and_levels();
	void compute_mffc_roots();

	uint32_t fanin_count(uint32_t nid) const {
		return fanin_edge_begin[nid + 1] - fanin_edge_begin[nid];
	}
	uint32_t fanin_at(uint32_t nid, uint32_t idx) const {
		return fanin_lit[fanin_edge_begin[nid] + idx];
	}
	uint32_t fanout_count(uint32_t nid) const {
		return fanout_csr_begin ? (fanout_csr_begin[nid + 1] - fanout_csr_begin[nid]) : arena_get_fo(fanout_count_lvl[nid]);
	}

	// Memory accounting
	static constexpr size_t core_bytes_per_node() { return 16u; }
	size_t core_arena_bytes() const { return static_cast<size_t>(num_nodes) * 16u; }
	size_t total_allocated_bytes() const {
		size_t b = static_cast<size_t>(num_nodes) * 16u + sizeof(uint32_t);
		b += static_cast<size_t>(num_edges) * sizeof(uint32_t);
		if (fanout_csr_begin && fanout_lit) {
			b += (static_cast<size_t>(num_nodes) + 1u) * sizeof(uint32_t);
			b += static_cast<size_t>(num_edges) * sizeof(uint32_t);
		}
		if (phys_xy_um_q4)
			b += static_cast<size_t>(num_nodes) * 2u * sizeof(int32_t);
		return b;
	}

	// Deterministic structural SHA-256 digest of the arena graph (order-independent over core arrays)
	std::string compute_sha256() const;

	// Zero-copy mmap snapshot persistence (.phx_arena)
	bool save_mmap(const std::string &path, std::string *out_sha256 = nullptr) const;
	bool load_mmap(const std::string &path, std::string *err_msg = nullptr, std::string *out_sha256 = nullptr);
};

// Self-contained FIPS 180-4 SHA-256 helper available in kernel
std::string arena_sha256_hex(const uint8_t *data, size_t len);
std::string arena_sha256_file_hex(const std::string &path);

// Synthetic tiled SoC benchmark graph generator (pure CSR, zero RTLIL overhead)
void build_synthetic_tiled_soc_arena(FlatGraphArena &arena, uint32_t target_nodes, uint32_t seed = 0x50485831u);

// Bi-directional lazy coherency bridge preserving keep/dont_touch/UPF/macro attributes
void extract_arena_from_module(RTLIL::Module *mod, FlatGraphArena &arena);
void commit_arena_to_module(const FlatGraphArena &arena, RTLIL::Module *mod, bool replace_comb_only = false);

// Helper to create an RTLIL::Module from a synthetic or arena graph (small/medium verification)
void populate_rtlil_from_arena(const FlatGraphArena &arena, RTLIL::Module *mod);

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_FLAT_ARENA_H
