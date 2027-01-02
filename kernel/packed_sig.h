/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / ARN-03, PAR-02)
 *
 *  PackedSigChunk (exact 16-byte descriptor compressing 64..4096-bit contiguous bus slices
 *  without eager std::vector<RTLIL::SigBit> expansion) + EpochSigMap (O(1) conn_epoch_-tracked
 *  incremental dense union-find cache keyed on RTLIL::Module::conn_epoch_).
 */

#ifndef PHOENIX_PACKED_SIG_H
#define PHOENIX_PACKED_SIG_H

#include "kernel/rtlil.h"
#include "kernel/sigtools.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

static constexpr uint32_t PACKED_WIRE_CONST = 0xFFFFFFFFu;
static constexpr uint64_t PACKED_FLAG_CONST_INLINE = 1ULL << 62;
static constexpr uint64_t PACKED_FLAG_CONST_BIG    = 1ULL << 61;
static constexpr uint64_t PACKED_FLAG_STATE_MASK   = 0x0Full;

// Exact 16-byte contiguous signal slice descriptor (any width 1..65535 bits in 16 bytes!)
struct alignas(16) PackedSigChunk {
	uint32_t wire_idx = PACKED_WIRE_CONST; // dense wire index or PACKED_WIRE_CONST
	uint16_t offset   = 0;                 // LSB offset in wire (or stride for repeated slices)
	uint16_t width    = 0;                 // bit width (1..65535)
	uint64_t const_or_meta = 0;            // inline <=32b 4-state value, pool index, or Flags

	bool is_const() const { return wire_idx == PACKED_WIRE_CONST; }
	bool is_wire() const { return wire_idx != PACKED_WIRE_CONST; }

	bool operator==(const PackedSigChunk &o) const {
		return wire_idx == o.wire_idx && offset == o.offset &&
		       width == o.width && const_or_meta == o.const_or_meta;
	}
};
static_assert(sizeof(PackedSigChunk) == 16, "PackedSigChunk must be exactly 16 bytes");

struct PackedSigSpec {
	std::vector<PackedSigChunk> chunks;
	std::vector<RTLIL::Wire*> wire_table;
	std::vector<RTLIL::Const> big_consts; // fallback only for >32-bit 4-state constants

	uint32_t total_width() const {
		uint32_t w = 0;
		for (const auto &c : chunks) w += c.width;
		return w;
	}

	void clear() {
		chunks.clear();
		wire_table.clear();
		big_consts.clear();
	}

	static uint32_t intern_wire(std::vector<RTLIL::Wire*> &wt,
	                            std::unordered_map<RTLIL::Wire*, uint32_t> &wm,
	                            RTLIL::Wire *w) {
		auto it = wm.find(w);
		if (it != wm.end()) return it->second;
		uint32_t id = static_cast<uint32_t>(wt.size());
		wt.push_back(w);
		wm.emplace(w, id);
		return id;
	}

	void from_sigspec(const RTLIL::SigSpec &sig,
	                  std::unordered_map<RTLIL::Wire*, uint32_t> &wire_map) {
		chunks.clear();
		for (const RTLIL::SigChunk &sc : sig.chunks()) {
			int rem = sc.width;
			int off = sc.offset;
			if (sc.wire != nullptr) {
				uint32_t wid = intern_wire(wire_table, wire_map, sc.wire);
				while (rem > 0) {
					uint16_t piece = static_cast<uint16_t>(std::min(rem, 65535));
					PackedSigChunk pc;
					pc.wire_idx = wid;
					pc.offset = static_cast<uint16_t>(off);
					pc.width = piece;
					pc.const_or_meta = 0;
					chunks.push_back(pc);
					off += piece;
					rem -= piece;
				}
			} else {
				// Compress constant chunk: <=32 2-state/4-state bits fit inline in 64 bits (2 bits/bit)
				int cur = 0;
				while (cur < sc.width) {
					int piece = std::min(sc.width - cur, 32);
					// Check if uniform replicated state (e.g., 4096'b0 or 4096'bx)
					RTLIL::State s0 = sc.data[cur];
					int run = 1;
					while (cur + run < sc.width && sc.data[cur + run] == s0 && run < 65535)
						++run;
					if (run >= 32) {
						PackedSigChunk pc;
						pc.wire_idx = PACKED_WIRE_CONST;
						pc.offset = 0;
						pc.width = static_cast<uint16_t>(run);
						pc.const_or_meta = static_cast<uint64_t>(static_cast<uint8_t>(s0)) & 0xFFULL; // uniform fill
						chunks.push_back(pc);
						cur += run;
					} else if (sc.width - cur <= 32) {
						uint64_t packed = PACKED_FLAG_CONST_INLINE;
						for (int k = 0; k < piece; ++k) {
							uint64_t enc = static_cast<uint64_t>(static_cast<uint8_t>(sc.data[cur + k])) & 0x1ULL;
							if (sc.data[cur + k] == RTLIL::Sx) enc = 2ULL;
							else if (sc.data[cur + k] == RTLIL::Sz) enc = 3ULL;
							else if (sc.data[cur + k] == RTLIL::Sa) enc = 0ULL;
							packed |= (enc << (k * 2));
						}
						// Wait: encode 2 bits/bit cleanly in [59:0] -> up to 30 bits inline!
						if (piece <= 30) {
							PackedSigChunk pc;
							pc.wire_idx = PACKED_WIRE_CONST;
							pc.offset = 0;
							pc.width = static_cast<uint16_t>(piece);
							pc.const_or_meta = packed & ~((0x3ULL) << 60);
							pc.const_or_meta |= PACKED_FLAG_CONST_INLINE;
							chunks.push_back(pc);
							cur += piece;
						} else {
							RTLIL::Const c(std::vector<RTLIL::State>(sc.data.begin() + cur, sc.data.begin() + cur + piece));
							uint32_t bidx = static_cast<uint32_t>(big_consts.size());
							big_consts.push_back(std::move(c));
							PackedSigChunk pc;
							pc.wire_idx = PACKED_WIRE_CONST;
							pc.offset = 0;
							pc.width = static_cast<uint16_t>(piece);
							pc.const_or_meta = PACKED_FLAG_CONST_BIG | static_cast<uint64_t>(bidx);
							chunks.push_back(pc);
							cur += piece;
						}
					} else {
						int take = std::min(sc.width - cur, 65535);
						RTLIL::Const c(std::vector<RTLIL::State>(sc.data.begin() + cur, sc.data.begin() + cur + take));
						uint32_t bidx = static_cast<uint32_t>(big_consts.size());
						big_consts.push_back(std::move(c));
						PackedSigChunk pc;
						pc.wire_idx = PACKED_WIRE_CONST;
						pc.offset = 0;
						pc.width = static_cast<uint16_t>(take);
						pc.const_or_meta = PACKED_FLAG_CONST_BIG | static_cast<uint64_t>(bidx);
						chunks.push_back(pc);
						cur += take;
					}
				}
			}
		}
	}

	RTLIL::SigSpec to_sigspec() const {
		RTLIL::SigSpec out;
		for (const auto &pc : chunks) {
			if (pc.is_wire()) {
				out.append(RTLIL::SigChunk(wire_table[pc.wire_idx], pc.offset, pc.width));
			} else if (pc.const_or_meta & PACKED_FLAG_CONST_INLINE) {
				std::vector<RTLIL::State> bits(pc.width);
				for (int k = 0; k < pc.width; ++k) {
					uint64_t enc = (pc.const_or_meta >> (k * 2)) & 0x3ULL;
					bits[k] = (enc == 0) ? RTLIL::S0 : (enc == 1) ? RTLIL::S1 : (enc == 2) ? RTLIL::Sx : RTLIL::Sz;
				}
				out.append(RTLIL::Const(bits));
			} else if (pc.const_or_meta & PACKED_FLAG_CONST_BIG) {
				uint32_t bidx = static_cast<uint32_t>(pc.const_or_meta & 0xFFFFFFFFULL);
				out.append(big_consts[bidx]);
			} else {
				RTLIL::State fill = static_cast<RTLIL::State>(pc.const_or_meta & 0xFFULL);
				out.append(RTLIL::Const(fill, pc.width));
			}
		}
		return out;
	}

	size_t chunk_bytes() const { return chunks.size() * sizeof(PackedSigChunk); }
};

// O(1) conn_epoch_-tracked incremental SigMap avoiding redundant per-pass rebuilds
class EpochSigMap {
public:
	EpochSigMap() = default;

	// Syncs only if module pointer changed or module->conn_epoch_ advanced since last sync.
	// Returns true if a rebuild occurred, false on O(1) epoch cache hit.
	bool sync(RTLIL::Module *mod) {
		if (mod == nullptr) {
			mod_ = nullptr;
			cached_epoch_ = 0;
			sigmap_.clear();
			return false;
		}
		if (mod_ == mod && cached_epoch_ == mod->conn_epoch_) {
			++cache_hits_;
			return false;
		}
		mod_ = mod;
		cached_epoch_ = mod->conn_epoch_;
		sigmap_.set(mod);
		++rebuilds_;
		return true;
	}

	RTLIL::SigBit lookup(const RTLIL::SigBit &bit) const { return sigmap_(bit); }
	RTLIL::SigSpec lookup(const RTLIL::SigSpec &sig) const { return sigmap_(sig); }
	const SigMap &raw() const { return sigmap_; }
	uint64_t cached_epoch() const { return cached_epoch_; }
	uint64_t cache_hits() const { return cache_hits_; }
	uint64_t rebuilds() const { return rebuilds_; }

private:
	RTLIL::Module *mod_ = nullptr;
	uint64_t cached_epoch_ = 0;
	uint64_t cache_hits_ = 0;
	uint64_t rebuilds_ = 0;
	SigMap sigmap_;
};

} // namespace Phoenix

YOSYS_NAMESPACE_END

#endif // PHOENIX_PACKED_SIG_H
