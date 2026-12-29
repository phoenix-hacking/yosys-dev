/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y1: Revision-Tracked Analysis Manager & Order-Independent Structural Digests
 *  (LiveHD/LiveSynth Renau IEEE Micro 2020; phoenix-hacking/yosys-dev Roadmap P3).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/celltypes.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <queue>
#include <sstream>
#ifndef _WIN32
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

// Self-contained FIPS 180-4 SHA-256 implementation
class Sha256 {
public:
	Sha256() { reset(); }

	void reset() {
		state_ = {
			0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
			0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
		};
		bitlen_ = 0;
		buflen_ = 0;
	}

	void update(const uint8_t *data, size_t len) {
		for (size_t i = 0; i < len; ++i) {
			buf_[buflen_++] = data[i];
			if (buflen_ == 64) {
				transform();
				bitlen_ += 512;
				buflen_ = 0;
			}
		}
	}

	std::string finish() {
		size_t i = buflen_;
		buf_[i++] = 0x80;
		if (buflen_ < 56) {
			while (i < 56) buf_[i++] = 0;
		} else {
			while (i < 64) buf_[i++] = 0;
			transform();
			std::memset(buf_.data(), 0, 56);
		}
		bitlen_ += static_cast<uint64_t>(buflen_) * 8;
		for (int k = 7; k >= 0; --k)
			buf_[56 + (7 - k)] = static_cast<uint8_t>((bitlen_ >> (k * 8)) & 0xffu);
		transform();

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

	void transform() {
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
			m[i] = (uint32_t(buf_[4 * i]) << 24) | (uint32_t(buf_[4 * i + 1]) << 16) |
			       (uint32_t(buf_[4 * i + 2]) << 8) | uint32_t(buf_[4 * i + 3]);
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
			uint32_t temp1 = h + S1 + ch + k[i] + m[i];
			uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t temp2 = S0 + maj;
			h = g; g = f; f = e; e = d + temp1;
			d = c; c = b; b = a; a = temp1 + temp2;
		}
		state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
		state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
	}

	std::array<uint32_t, 8> state_{};
	std::array<uint8_t, 64> buf_{};
	uint64_t bitlen_ = 0;
	size_t buflen_ = 0;
};

struct DesignStateBundle {
	std::unique_ptr<PhoenixDesignMonitor> monitor;
	PhoenixAnalysisCache cache;
	PhoenixTelemetry telemetry;
};

// Keyed by Design* pointer (cleaned up gracefully when re-seen after delete/new if needed)
dict<RTLIL::Design*, std::unique_ptr<DesignStateBundle>> &state_map() {
	static dict<RTLIL::Design*, std::unique_ptr<DesignStateBundle>> map;
	return map;
}

DesignStateBundle &bundle_for(RTLIL::Design *design) {
	auto &m = state_map();
	auto it = m.find(design);
	if (it == m.end()) {
		auto b = std::make_unique<DesignStateBundle>();
		b->monitor = std::make_unique<PhoenixDesignMonitor>();
		auto &ref = *b;
		m[design] = std::move(b);
		return ref;
	}
	return *it->second;
}

std::string canonical_sig_bit(const RTLIL::SigBit &b, const dict<const RTLIL::Wire*, std::string> &wire_label) {
	if (b.wire == nullptr) {
		switch (b.data) {
			case RTLIL::State::S0: return "0";
			case RTLIL::State::S1: return "1";
			case RTLIL::State::Sx: return "x";
			case RTLIL::State::Sz: return "z";
			default: return "?";
		}
	}
	auto it = wire_label.find(b.wire);
	const std::string &lbl = (it != wire_label.end()) ? it->second : b.wire->name.str();
	return lbl + "[" + std::to_string(b.offset) + "]";
}

std::string canonical_sig(const SigMap &sigmap, const RTLIL::SigSpec &sig,
                          const dict<const RTLIL::Wire*, std::string> &wire_label) {
	RTLIL::SigSpec s = sigmap(sig);
	std::string out;
	out.reserve(s.size() * 6);
	for (int i = 0; i < s.size(); ++i) {
		if (i > 0) out.push_back(',');
		out += canonical_sig_bit(s[i], wire_label);
	}
	return out;
}

size_t fanout_bin(size_t fo) {
	if (fo == 0) return 0;
	if (fo == 1) return 1;
	if (fo == 2) return 2;
	if (fo <= 4) return 3;
	if (fo <= 8) return 4;
	if (fo <= 16) return 5;
	return 6;
}

} // namespace

std::string sha256_hex(const std::string &data) {
	Sha256 h;
	h.update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
	return h.finish();
}

std::string sha256_file_hex(const std::string &path) {
	std::ifstream ifs(path, std::ios::binary);
	if (!ifs)
		return "";
	Sha256 h;
	std::array<char, 16384> buf{};
	while (ifs) {
		ifs.read(buf.data(), buf.size());
		std::streamsize n = ifs.gcount();
		if (n > 0)
			h.update(reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(n));
	}
	return h.finish();
}

CanonicalKeyEncoder::CanonicalKeyEncoder(const std::string &domain, const std::string &schema_version) {
	buf_.reserve(512);
	buf_.append("PHXCAS1\0", 8);
	put_u64_be(static_cast<uint64_t>(domain.size()));
	buf_.append(domain);
	put_u64_be(static_cast<uint64_t>(schema_version.size()));
	buf_.append(schema_version);
}

void CanonicalKeyEncoder::put_u16_be(uint16_t v) {
	char b[2] = {
		static_cast<char>((v >> 8) & 0xffu),
		static_cast<char>(v & 0xffu),
	};
	buf_.append(b, 2);
}

void CanonicalKeyEncoder::put_u64_be(uint64_t v) {
	char b[8];
	for (int i = 7; i >= 0; --i)
		b[7 - i] = static_cast<char>((v >> (i * 8)) & 0xffu);
	buf_.append(b, 8);
}

void CanonicalKeyEncoder::add_field(const std::string &tag, const std::string &value) {
	buf_.push_back(0x01);
	put_u16_be(static_cast<uint16_t>(tag.size()));
	buf_.append(tag);
	put_u64_be(static_cast<uint64_t>(value.size()));
	buf_.append(value);
}

void CanonicalKeyEncoder::add_u64(const std::string &tag, uint64_t value) {
	buf_.push_back(0x02);
	put_u16_be(static_cast<uint16_t>(tag.size()));
	buf_.append(tag);
	put_u64_be(value);
}

void CanonicalKeyEncoder::add_list(const std::string &tag, const std::vector<std::string> &items) {
	buf_.push_back(0x03);
	put_u16_be(static_cast<uint16_t>(tag.size()));
	buf_.append(tag);
	put_u64_be(static_cast<uint64_t>(items.size()));
	for (const auto &it : items) {
		put_u64_be(static_cast<uint64_t>(it.size()));
		buf_.append(it);
	}
}

std::string CanonicalKeyEncoder::digest_hex() const {
	return sha256_hex(buf_);
}

bool sha256_kat_selftest(std::string *detail_json) {
	bool ok = true;
	// 1. NIST FIPS 180-4 empty input
	const std::string h_empty = sha256_hex("");
	const bool kat_empty = (h_empty == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	// 2. NIST FIPS 180-4 "abc"
	const std::string h_abc = sha256_hex("abc");
	const bool kat_abc = (h_abc == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	// 3. NIST FIPS 180-4 448-bit two-block message
	const std::string msg_448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	const std::string h_448 = sha256_hex(msg_448);
	const bool kat_448 = (h_448 == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	// 4. Streaming multi-chunk vs single-buffer parity + NIST 1,000,000 'a' large-input vector
	Sha256 stream_h;
	std::string chunk_a(1000, 'a');
	for (int i = 0; i < 1000; ++i)
		stream_h.update(reinterpret_cast<const uint8_t*>(chunk_a.data()), chunk_a.size());
	const std::string h_1m_stream = stream_h.finish();
	const std::string h_1m_mono = sha256_hex(std::string(1000000, 'a'));
	const bool kat_1m = (h_1m_stream == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") &&
	                    (h_1m_stream == h_1m_mono);

	// 5. CAS-02 CanonicalKeyEncoder concatenation ambiguity & domain/schema/field mutation tests
	CanonicalKeyEncoder e1("phoenix.cas.key.v1", "phoenix.cas.manifest.v1");
	e1.add_field("f1", "ab");
	e1.add_field("f2", "c");
	CanonicalKeyEncoder e2("phoenix.cas.key.v1", "phoenix.cas.manifest.v1");
	e2.add_field("f1", "a");
	e2.add_field("f2", "bc");
	const bool no_concat_collision = (e1.digest_hex() != e2.digest_hex());

	CanonicalKeyEncoder l1("phoenix.cas.key.v1", "phoenix.cas.manifest.v1");
	l1.add_list("du", {"CELL_A,CELL_B"});
	CanonicalKeyEncoder l2("phoenix.cas.key.v1", "phoenix.cas.manifest.v1");
	l2.add_list("du", {"CELL_A", "CELL_B"});
	const bool no_list_collision = (l1.digest_hex() != l2.digest_hex());

	CanonicalKeyEncoder d_alt("phoenix.cas.key.v1", "phoenix.cas.manifest.v2");
	d_alt.add_field("f1", "ab");
	d_alt.add_field("f2", "c");
	const bool schema_separation = (e1.digest_hex() != d_alt.digest_hex());

	ok = kat_empty && kat_abc && kat_448 && kat_1m && no_concat_collision && no_list_collision && schema_separation;
	if (detail_json) {
		std::ostringstream oss;
		oss << "{"
		    << "\"kat_empty\":" << (kat_empty ? "true" : "false") << ","
		    << "\"kat_abc\":" << (kat_abc ? "true" : "false") << ","
		    << "\"kat_448bit\":" << (kat_448 ? "true" : "false") << ","
		    << "\"kat_1m_streaming\":" << (kat_1m ? "true" : "false") << ","
		    << "\"no_concat_collision\":" << (no_concat_collision ? "true" : "false") << ","
		    << "\"no_list_collision\":" << (no_list_collision ? "true" : "false") << ","
		    << "\"schema_separation\":" << (schema_separation ? "true" : "false") << ","
		    << "\"all_ok\":" << (ok ? "true" : "false")
		    << "}";
		*detail_json = oss.str();
	}
	return ok;
}

std::string producer_binary_sha256() {
	static std::string cached = []() -> std::string {
#ifndef _WIN32
		std::string h = sha256_file_hex("/proc/self/exe");
		if (!h.empty()) return h;
#endif
		return sha256_hex(std::string("yosys-producer:") + yosys_version_str);
	}();
	return cached;
}

std::string abc_binary_sha256(const std::string &override_exe) {
	namespace fs = std::filesystem;
	if (!override_exe.empty()) {
		std::string h = sha256_file_hex(override_exe);
		return h.empty() ? sha256_hex("abc-override:" + override_exe) : h;
	}
	static std::string cached_default = []() -> std::string {
		const char *env_abc = std::getenv("YOSYS_ABC_EXECUTABLE");
		if (env_abc && env_abc[0] != '\0') {
			std::string h = sha256_file_hex(env_abc);
			if (!h.empty()) return h;
		}
#ifndef _WIN32
		char self_buf[4096];
		ssize_t n = ::readlink("/proc/self/exe", self_buf, sizeof(self_buf) - 1);
		if (n > 0) {
			self_buf[n] = '\0';
			fs::path sibling = fs::path(self_buf).parent_path() / "yosys-abc";
			std::error_code ec;
			if (fs::is_regular_file(sibling, ec)) {
				std::string h = sha256_file_hex(sibling.string());
				if (!h.empty()) return h;
			}
		}
#endif
		return producer_binary_sha256();
	}();
	return cached_default;
}

uint64_t fnv1a64(const std::string &data) {
	uint64_t h = 14695981039346656037ULL;
	for (unsigned char c : data) {
		h ^= uint64_t(c);
		h *= 1099511628211ULL;
	}
	return h;
}

std::string json_escape(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 4);
	for (char ch : s) {
		switch (ch) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (static_cast<unsigned char>(ch) < 0x20) {
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(ch));
					out += buf;
				} else {
					out.push_back(ch);
				}
		}
	}
	return out;
}

void PhoenixDesignMonitor::ensure_attached(RTLIL::Design *design) {
	if (tracked_design != design) {
		attached_modules.clear();
		tracked_design = design;
	}
	if (!design) return;
	design->monitors.insert(this);
	for (auto *m : design->modules()) {
		if (!attached_modules.count(m)) {
			m->monitors.insert(this);
			attached_modules.insert(m);
		}
		if (!module_revision.count(m->name))
			module_revision[m->name] = design_revision;
	}
}

PhoenixDesignMonitor::~PhoenixDesignMonitor() {
	// Design owns monitor pointer cleanup only via static map exit; guard safely
}

PhoenixDesignMonitor &get_or_install_monitor(RTLIL::Design *design) {
	auto &b = bundle_for(design);
	b.monitor->ensure_attached(design);
	return *b.monitor;
}

PhoenixAnalysisCache &get_analysis_cache(RTLIL::Design *design) {
	return bundle_for(design).cache;
}

PhoenixTelemetry &get_telemetry(RTLIL::Design *design) {
	return bundle_for(design).telemetry;
}

bool is_ff_cell(const RTLIL::Cell *cell) {
	if (!cell) return false;
	if (cell->is_builtin_ff()) return true;
	std::string t = cell->type.str();
	if (t.find("DFF") != std::string::npos || t.find("SDFF") != std::string::npos ||
	    t.find("LATCH") != std::string::npos || t.find("DLATCH") != std::string::npos ||
	    t.find("ICG") != std::string::npos)
		return true;
	return false;
}

bool is_cell_comb_driver(const RTLIL::Cell *cell, RTLIL::IdString port) {
	if (!cell || is_ff_cell(cell)) return false;
	if (cell->known())
		return cell->output(port);
	std::string p = cell->module ? cell->module->twines().str(port) : std::string();
	return p == "\\Y" || p == "\\Z" || p == "\\ZN" || p == "\\Q" || p == "\\CO" || p == "\\S" || p == "\\O";
}

ModuleAnalysisSummary compute_module_analysis(RTLIL::Module *mod, uint64_t rev,
                                              const dict<RTLIL::IdString, std::string> *child_boundaries) {
	ModuleAnalysisSummary s;
	if (!mod) return s;
	s.name = mod->name;
	s.revision_at_compute = rev;
	s.fanout_hist.assign(7, 0);

	SigMap sigmap(mod);

	// 1. Canonical alpha-invariant wire labeling & boundary summary
	// Public wires (\...) keep exact names; private compiler-generated wires ($...)
	// receive $pw0, $pw1, ... ordered by local structural neighborhood so edits in
	// sibling modules (which shift global autoidx or file/line strings) never invalidate cache keys.
	std::vector<RTLIL::Wire*> pub_wires;
	std::vector<std::pair<size_t, RTLIL::Wire*>> priv_wires_orig;
	size_t pw_ord = 0;
	for (auto *w : mod->wires()) {
		if (w->name.ref().isPublic())
			pub_wires.push_back(w);
		else
			priv_wires_orig.emplace_back(pw_ord++, w);
	}
	std::sort(pub_wires.begin(), pub_wires.end(), [](const RTLIL::Wire *a, const RTLIL::Wire *b) {
		return a->name.str() < b->name.str();
	});

	// Build local neighborhood tags for private wires (connected cell type, port, bit offset)
	dict<const RTLIL::Wire*, std::vector<std::string>> priv_adj;
	for (auto *c : mod->cells()) {
		std::string ctype = c->type.str();
		for (const auto &kv : c->connections()) {
			std::string pname = mod->twines().str(kv.first);
			RTLIL::SigSpec csig = sigmap(kv.second);
			for (int bi = 0; bi < csig.size(); ++bi) {
				auto b = csig[bi];
				if (b.wire && !b.wire->name.ref().isPublic()) {
					priv_adj[b.wire].push_back(ctype + ":" + pname + ":" + std::to_string(bi) + ":" + std::to_string(b.offset));
				}
			}
		}
	}
	struct PrivWireKey {
		RTLIL::Wire *w;
		size_t orig_ord;
		std::string tag;
	};
	std::vector<PrivWireKey> priv_keys;
	priv_keys.reserve(priv_wires_orig.size());
	for (const auto &po : priv_wires_orig) {
		auto *w = po.second;
		std::ostringstream ts;
		ts << w->width << ":" << w->start_offset << ":" << int(w->upto) << "|";
		auto it = priv_adj.find(w);
		if (it != priv_adj.end()) {
			std::sort(it->second.begin(), it->second.end());
			for (const auto &tok : it->second) ts << tok << ",";
		}
		priv_keys.push_back({w, po.first, ts.str()});
	}
	std::sort(priv_keys.begin(), priv_keys.end(), [](const PrivWireKey &a, const PrivWireKey &b) {
		if (a.tag != b.tag) return a.tag < b.tag;
		return a.orig_ord < b.orig_ord;
	});

	dict<const RTLIL::Wire*, std::string> wire_label;
	std::vector<RTLIL::Wire*> ordered_wires;
	ordered_wires.reserve(pub_wires.size() + priv_keys.size());
	for (auto *w : pub_wires) {
		wire_label[w] = w->name.str();
		ordered_wires.push_back(w);
	}
	for (size_t i = 0; i < priv_keys.size(); ++i) {
		wire_label[priv_keys[i].w] = "$pw" + std::to_string(i);
		ordered_wires.push_back(priv_keys[i].w);
	}
	s.num_wires = ordered_wires.size();

	std::ostringstream canonical;
	std::ostringstream boundary;
	canonical << "MOD:" << mod->name.str() << ";";
	if (RTLIL::IdString ms_id = mod->twines().find("\\phoenix_abc_script"); ms_id != RTLIL::IdString::Null) {
		if (auto mscript = export_attribute(mod, ms_id))
			canonical << "MSCRIPT:" << mscript->decode_string() << ";";
	}
	for (auto *w : ordered_wires) {
		const std::string &lbl = wire_label.at(w);
		canonical << "W:" << lbl << ":" << w->width << ":" << w->start_offset << ":" << int(w->upto)
		          << ":" << int(w->port_input) << int(w->port_output) << ":" << w->port_id;
		if (auto winit = export_attribute(w, ID::init))
			canonical << ":INIT=" << winit->as_string();
		if (auto wkeep = export_attribute(w, ID::keep))
			canonical << ":KEEP=" << wkeep->as_string();
		canonical << ";";
		if (w->port_input || w->port_output) {
			++s.num_ports;
			boundary << "P:" << lbl << ":" << w->width << ":" << w->start_offset << ":" << int(w->upto) << ":"
			         << int(w->port_input) << int(w->port_output) << ":" << w->port_id << ";";
		}
	}

	// 2. Canonical alpha-invariant cells (type, params excluding \src, SigMap-canonicalized ports) + graph build
	struct CellCanon {
		RTLIL::Cell *cell;
		bool is_pub;
		std::string pub_name;
		std::string body;
	};
	std::vector<CellCanon> cell_entries;
	cell_entries.reserve(mod->cells_.size());
	for (auto *c : mod->cells()) {
		std::ostringstream cb;
		cb << c->type.str();
		if (child_boundaries && child_boundaries->count(c->type))
			cb << "{CB=" << child_boundaries->at(c->type) << "}";

		std::vector<RTLIL::IdString> pkeys;
		pkeys.reserve(c->parameters.size());
		for (const auto &kv : c->parameters) {
			std::string pk_s = mod->twines().str(kv.first);
			if (pk_s == "\\src") continue;
			pkeys.push_back(kv.first);
		}
		std::sort(pkeys.begin(), pkeys.end(), [mod](const RTLIL::IdString &a, const RTLIL::IdString &b) {
			return mod->twines().str(a) < mod->twines().str(b);
		});
		for (const auto &pk : pkeys)
			cb << "[P:" << mod->twines().str(pk) << "=" << c->parameters.at(pk).as_string() << "]";

		std::vector<RTLIL::IdString> ckeys;
		ckeys.reserve(c->connections().size());
		for (const auto &kv : c->connections()) ckeys.push_back(kv.first);
		std::sort(ckeys.begin(), ckeys.end(), [mod](const RTLIL::IdString &a, const RTLIL::IdString &b) {
			return mod->twines().str(a) < mod->twines().str(b);
		});
		for (const auto &ck : ckeys) {
			cb << "(" << mod->twines().str(ck) << "=" << canonical_sig(sigmap, c->getPort(ck), wire_label) << ")";
		}
		bool is_pub = c->name.ref().isPublic();
		cell_entries.push_back({c, is_pub, is_pub ? c->name.str() : std::string(), cb.str()});
	}
	std::sort(cell_entries.begin(), cell_entries.end(), [](const CellCanon &a, const CellCanon &b) {
		if (a.is_pub != b.is_pub) return a.is_pub > b.is_pub;
		if (a.is_pub) return a.pub_name < b.pub_name;
		return a.body < b.body;
	});

	std::vector<RTLIL::Cell*> cells;
	cells.reserve(cell_entries.size());
	s.num_cells = cell_entries.size();

	dict<RTLIL::SigBit, std::vector<size_t>> bit_sinks;
	dict<RTLIL::SigBit, int> bit_driver_cell;
	std::vector<std::vector<size_t>> cell_adj(cell_entries.size());
	std::vector<int> indeg(cell_entries.size(), 0);
	std::vector<bool> cell_is_seq(cell_entries.size(), false);

	size_t priv_cell_idx = 0;
	for (size_t ci = 0; ci < cell_entries.size(); ++ci) {
		auto *c = cell_entries[ci].cell;
		cells.push_back(c);
		if (is_ff_cell(c)) {
			++s.num_ffs;
			cell_is_seq[ci] = true;
		}
		std::string clbl = cell_entries[ci].is_pub ? cell_entries[ci].pub_name : ("$pc" + std::to_string(priv_cell_idx++));
		canonical << "C:" << clbl << ":" << cell_entries[ci].body << ";";

		if (!cell_is_seq[ci]) {
			for (const auto &kv : c->connections()) {
				RTLIL::SigSpec csig = sigmap(kv.second);
				bool is_out = is_cell_comb_driver(c, kv.first);
				if (is_out) {
					for (auto b : csig)
						if (b.wire) bit_driver_cell[b] = static_cast<int>(ci);
				} else {
					for (auto b : csig)
						if (b.wire) bit_sinks[b].push_back(ci);
				}
			}
		}
	}

	// 3. Canonical sorted connections
	std::vector<std::string> conn_strs;
	conn_strs.reserve(mod->connections().size());
	for (const auto &cs : mod->connections())
		conn_strs.push_back(canonical_sig(sigmap, cs.first, wire_label) + "=" + canonical_sig(sigmap, cs.second, wire_label));
	std::sort(conn_strs.begin(), conn_strs.end());
	for (const auto &cs : conn_strs)
		canonical << "A:" << cs << ";";

	// 4. Fanout histogram & topological combinational cone depth
	for (const auto &kv : bit_driver_cell) {
		auto it = bit_sinks.find(kv.first);
		size_t fo = (it == bit_sinks.end()) ? 0 : it->second.size();
		if (fo > s.max_fanout) s.max_fanout = fo;
		s.fanout_hist[fanout_bin(fo)] += 1;
		if (it != bit_sinks.end()) {
			size_t u = static_cast<size_t>(kv.second);
			for (size_t v : it->second) {
				if (v != u) {
					cell_adj[u].push_back(v);
					indeg[v]++;
				}
			}
		}
	}

	// Deduplicate adjacency for deterministic depth
	std::vector<size_t> depth(cells.size(), 0);
	std::vector<int> q_indeg(cells.size(), 0);
	for (size_t u = 0; u < cells.size(); ++u) {
		std::sort(cell_adj[u].begin(), cell_adj[u].end());
		cell_adj[u].erase(std::unique(cell_adj[u].begin(), cell_adj[u].end()), cell_adj[u].end());
		for (size_t v : cell_adj[u])
			q_indeg[v]++;
	}
	std::queue<size_t> q;
	for (size_t i = 0; i < cells.size(); ++i) {
		if (!cell_is_seq[i] && q_indeg[i] == 0) {
			depth[i] = 1;
			q.push(i);
		}
	}
	while (!q.empty()) {
		size_t u = q.front();
		q.pop();
		if (depth[u] > s.max_cone_depth) s.max_cone_depth = depth[u];
		for (size_t v : cell_adj[u]) {
			if (depth[u] + 1 > depth[v])
				depth[v] = depth[u] + 1;
			if (--q_indeg[v] == 0)
				q.push(v);
		}
	}

	const std::string cstr = canonical.str();
	s.boundary_summary = sha256_hex(boundary.str());
	s.fnv1a_digest = fnv1a64(cstr);
	s.sha256_digest = sha256_hex(cstr);
	s.valid = true;
	return s;
}

std::vector<ModuleAnalysisSummary> refresh_design_analysis(RTLIL::Design *design, int threads, bool force_recompute) {
	auto &mon = get_or_install_monitor(design);
	auto &cache = get_analysis_cache(design);

	std::vector<RTLIL::Module*> mods;
	for (auto *m : design->modules()) {
		if (!m->get_blackbox_attribute())
			mods.push_back(m);
	}
	std::sort(mods.begin(), mods.end(), [](const RTLIL::Module *a, const RTLIL::Module *b) {
		return a->name.str() < b->name.str();
	});

	std::vector<ModuleAnalysisSummary> out(mods.size());
	std::vector<size_t> to_compute;
	for (size_t i = 0; i < mods.size(); ++i) {
		auto *m = mods[i];
		uint64_t rev = mon.rev_of(m->name);
		auto it = cache.summaries.find(m->name);
		if (!force_recompute && it != cache.summaries.end() && it->second.valid &&
		    it->second.revision_at_compute == rev && it->second.num_cells == m->cells_.size() &&
		    it->second.num_wires == m->wires_.size()) {
			out[i] = it->second;
			cache.cache_hits++;
		} else {
			to_compute.push_back(i);
			cache.cache_misses++;
		}
	}

	if (!to_compute.empty()) {
		int n_workers = threads > 0 ? threads : 4;
		int pool_sz = ThreadPool::work_pool_size(1, static_cast<int>(to_compute.size()), 1);
		if (n_workers <= 1 || pool_sz == 0) {
			for (size_t idx : to_compute)
				out[idx] = compute_module_analysis(mods[idx], mon.rev_of(mods[idx]->name));
		} else {
			ParallelDispatchThreadPool pool(std::min(pool_sz, n_workers - 1));
			pool.run([&](const ParallelDispatchThreadPool::RunCtx &ctx) {
				auto range = ctx.item_range(static_cast<int>(to_compute.size()));
				for (int k : range) {
					size_t idx = to_compute[static_cast<size_t>(k)];
					out[idx] = compute_module_analysis(mods[idx], mon.rev_of(mods[idx]->name));
				}
			});
		}
		for (size_t idx : to_compute)
			cache.summaries[mods[idx]->name] = out[idx];
	}
	return out;
}

struct PhoenixAnalysisPass : public Pass {
	PhoenixAnalysisPass() : Pass("phoenix_analysis", "Phoenix revision-tracked analysis manager & canonical digest verifier") {}

	void help() override {
		log("\n");
		log("    phoenix_analysis [-install] [-status] [-verify] [-threads <N>] [-json <file>]\n");
		log("\n");
		log("Attaches RTLIL::Monitor revision tracking, computes order-independent SHA-256\n");
		log("structural digests, fanout histograms, and topological cone depths in parallel\n");
		log("using ParallelDispatchThreadPool. With -verify, recomputes fresh analyses and\n");
		log("asserts 100%% parity against cached summaries.\n");
		log("\n");
	}

	void on_shutdown() override {
		auto &m = state_map();
		RTLIL::Design *live_d = yosys_get_design();
		if (live_d != nullptr) {
			auto it = m.find(live_d);
			if (it != m.end() && it->second && it->second->monitor) {
				live_d->monitors.erase(it->second->monitor.get());
				for (auto *mod : live_d->modules())
					mod->monitors.erase(it->second->monitor.get());
			}
		}
		m.clear();
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		bool do_install = false;
		bool do_status = false;
		bool do_verify = false;
		int threads = 0;
		std::string json_out;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-install") {
				do_install = true;
			} else if (args[argidx] == "-status") {
				do_status = true;
			} else if (args[argidx] == "-verify") {
				do_verify = true;
			} else if (args[argidx] == "-threads" && argidx + 1 < args.size()) {
				threads = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-json" && argidx + 1 < args.size()) {
				std::string s = args[++argidx];
				if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
					s = s.substr(1, s.size() - 2);
				json_out = s;
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		auto &mon = get_or_install_monitor(design);
		auto &cache = get_analysis_cache(design);

		if (do_install)
			log("phoenix_analysis: monitor installed (design_rev=%llu, modules=%zu).\n",
			    (unsigned long long)mon.design_revision, mon.attached_modules.size());

		auto summaries = refresh_design_analysis(design, threads, false);

		bool verify_ok = true;
		if (do_verify) {
			for (const auto &cached : summaries) {
				RTLIL::Module *m = design->module(cached.name);
				if (!m) continue;
				ModuleAnalysisSummary fresh = compute_module_analysis(m, mon.rev_of(m->name));
				if (!cached.same_metrics(fresh)) {
					verify_ok = false;
					cache.verify_failures++;
					log_error("phoenix_analysis: cached vs fresh mismatch in module %s!\n", design->twines().str(cached.name).c_str());
				}
			}
			if (verify_ok) {
				cache.verify_passes++;
				log("phoenix_analysis: VERIFY PASS (%zu modules match fresh recomputation).\n", summaries.size());
			}
		}

		if (do_status || (!do_install && !do_verify && json_out.empty())) {
			log("phoenix_analysis: rev=%llu modules=%zu hits=%llu misses=%llu verify_pass=%llu verify_fail=%llu\n",
			    (unsigned long long)mon.design_revision, summaries.size(),
			    (unsigned long long)cache.cache_hits, (unsigned long long)cache.cache_misses,
			    (unsigned long long)cache.verify_passes, (unsigned long long)cache.verify_failures);
			for (const auto &s : summaries) {
				log("  %s: rev=%llu cells=%zu ffs=%zu wires=%zu depth=%zu max_fo=%zu sha256=%.16s...\n",
				    design->twines().str(s.name).c_str(), (unsigned long long)s.revision_at_compute,
				    s.num_cells, s.num_ffs, s.num_wires, s.max_cone_depth, s.max_fanout,
				    s.sha256_digest.c_str());
			}
		}

		if (!json_out.empty()) {
			std::ofstream ofs(json_out);
			if (!ofs) log_error("Cannot open %s for writing.\n", json_out.c_str());
			ofs << "{\n";
			ofs << "  \"schema\": \"phoenix.yosys.analysis.v1\",\n";
			ofs << "  \"design_revision\": " << mon.design_revision << ",\n";
			ofs << "  \"cache_hits\": " << cache.cache_hits << ",\n";
			ofs << "  \"cache_misses\": " << cache.cache_misses << ",\n";
			ofs << "  \"verify_ok\": " << (verify_ok ? "true" : "false") << ",\n";
			ofs << "  \"modules\": [\n";
			for (size_t i = 0; i < summaries.size(); ++i) {
				const auto &s = summaries[i];
				ofs << "    {\n";
				ofs << "      \"name\": \"" << json_escape(design->twines().str(s.name)) << "\",\n";
				ofs << "      \"revision\": " << s.revision_at_compute << ",\n";
				ofs << "      \"sha256\": \"" << s.sha256_digest << "\",\n";
				ofs << "      \"boundary_sha256\": \"" << s.boundary_summary << "\",\n";
				ofs << "      \"wires\": " << s.num_wires << ",\n";
				ofs << "      \"cells\": " << s.num_cells << ",\n";
				ofs << "      \"ports\": " << s.num_ports << ",\n";
				ofs << "      \"ffs\": " << s.num_ffs << ",\n";
				ofs << "      \"max_cone_depth\": " << s.max_cone_depth << ",\n";
				ofs << "      \"max_fanout\": " << s.max_fanout << ",\n";
				ofs << "      \"fanout_hist\": [";
				for (size_t b = 0; b < s.fanout_hist.size(); ++b) {
					if (b > 0) ofs << ", ";
					ofs << s.fanout_hist[b];
				}
				ofs << "]\n    }" << (i + 1 < summaries.size() ? "," : "") << "\n";
			}
			ofs << "  ]\n}\n";
		}
	}
} PhoenixAnalysisPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
