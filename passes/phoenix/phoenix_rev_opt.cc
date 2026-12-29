/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Milestone M2 Workstreams W07 (REV-01..12) & W08 (OPT-01..12):
 *    Fine-Grained Revision Domains, Exception-Safe Mutation Scopes, Typed Lazy Analysis
 *    Registry (Connectivity, Split-Safe CanonicalSigMap, Hierarchy, Rename-Invariant
 *    Structural Fingerprint, Liveness), Seeded Differential Mutation Fuzzer, Pass-Effects
 *    Shadow Validator & Dirty-Module / Bounded-Worklist Optimizer
 *    (`phoenix_rev_audit`, `phoenix_dirty_opt`).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/celltypes.h"
#include "kernel/sigtools.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <queue>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace {

double rev_elapsed_ms(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string strip_q(std::string s) {
	if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
		return s.substr(1, s.size() - 2);
	return s;
}

// ============================================================================
// REV-01: Fine-Grained Change Domains & Analysis Dependency Bitmasks
// ============================================================================
enum ChangeDomain : uint32_t {
	CD_NONE             = 0u,
	CD_NAMES            = 1u << 0, // Internal private wire/cell renames
	CD_ATTRS            = 1u << 1, // Semantic attributes (keep, init, src, dont_touch)
	CD_CONNECTIVITY     = 1u << 2, // Wire/port/cell SigSpec connections & aliases
	CD_FUNC_PARAMS      = 1u << 3, // Combinational cell types / parameters
	CD_SEQUENTIAL       = 1u << 4, // FF/latch clock, reset, enable, init semantics
	CD_INTERFACES       = 1u << 5, // Module ports (width, dir, port_id, signedness)
	CD_HIERARCHY        = 1u << 6, // Submodule cell add/remove/rebind or module add/del
	CD_MEM_PROCESS      = 1u << 7, // RTLIL::Memory / RTLIL::Process blocks
	CD_UNKNOWN_BLACKOUT = 1u << 8, // Unclassified / exception / monitor blackout
	CD_ALL              = 0x1FFu
};

enum AnalysisKind : uint32_t {
	AK_CONNECTIVITY = 0,
	AK_CANON_SIGMAP = 1,
	AK_HIERARCHY    = 2,
	AK_STRUCT_FP    = 3,
	AK_LIVENESS     = 4,
	AK_COUNT        = 5
};

uint32_t invalidating_domains_for(AnalysisKind k) {
	switch (k) {
		case AK_CONNECTIVITY:
			return CD_NAMES | CD_CONNECTIVITY | CD_FUNC_PARAMS | CD_SEQUENTIAL |
			       CD_INTERFACES | CD_HIERARCHY | CD_MEM_PROCESS | CD_UNKNOWN_BLACKOUT;
		case AK_CANON_SIGMAP:
			return CD_NAMES | CD_CONNECTIVITY | CD_INTERFACES | CD_UNKNOWN_BLACKOUT;
		case AK_HIERARCHY:
			return CD_HIERARCHY | CD_UNKNOWN_BLACKOUT;
		case AK_STRUCT_FP:
			// REV-08: Private internal renames (CD_NAMES) do NOT invalidate structural fingerprint!
			return CD_ATTRS | CD_CONNECTIVITY | CD_FUNC_PARAMS | CD_SEQUENTIAL |
			       CD_INTERFACES | CD_HIERARCHY | CD_MEM_PROCESS | CD_UNKNOWN_BLACKOUT;
		case AK_LIVENESS:
			return CD_ATTRS | CD_CONNECTIVITY | CD_FUNC_PARAMS | CD_SEQUENTIAL |
			       CD_INTERFACES | CD_HIERARCHY | CD_MEM_PROCESS | CD_UNKNOWN_BLACKOUT;
		default:
			return CD_ALL;
	}
}

// ============================================================================
// REV-06..08: Maintained Analysis Snapshots & Fresh Reference Builders
// ============================================================================
struct ConnectivitySnapshot {
	size_t driver_bits = 0;
	size_t user_edges = 0;
	size_t alias_pairs = 0;
	size_t const_driven_bits = 0;
	size_t inout_port_bits = 0;
	size_t multi_driver_bits = 0;
	std::string digest;
	size_t approx_bytes = 0;

	bool operator==(const ConnectivitySnapshot &o) const {
		return driver_bits == o.driver_bits &&
		       user_edges == o.user_edges &&
		       alias_pairs == o.alias_pairs &&
		       const_driven_bits == o.const_driven_bits &&
		       inout_port_bits == o.inout_port_bits &&
		       multi_driver_bits == o.multi_driver_bits &&
		       digest == o.digest;
	}
};

ConnectivitySnapshot build_fresh_connectivity(RTLIL::Module *mod) {
	ConnectivitySnapshot cs;
	for (auto *w : mod->wires()) {
		if (w->port_input && w->port_output)
			cs.inout_port_bits += static_cast<size_t>(w->width);
	}
	for (const auto &ss : mod->connections()) {
		for (int i = 0; i < ss.first.size() && i < ss.second.size(); ++i) {
			if (ss.first[i].wire != nullptr && ss.second[i].wire != nullptr)
				cs.alias_pairs++;
			else if (ss.first[i].wire != nullptr && ss.second[i].wire == nullptr)
				cs.const_driven_bits++;
		}
	}

	SigMap sm(mod);
	std::map<std::string, int> drv_count;
	std::vector<std::string> edge_recs;

	auto bit_key = [&](const RTLIL::SigBit &b) -> std::string {
		RTLIL::SigBit cb = sm(b);
		if (cb.wire == nullptr) {
			if (cb.data == RTLIL::State::S0) return "C0";
			if (cb.data == RTLIL::State::S1) return "C1";
			if (cb.data == RTLIL::State::Sx) return "CX";
			return "CZ";
		}
		return cb.wire->name.str() + "[" + std::to_string(cb.offset) + "]";
	};

	for (auto *w : mod->wires()) {
		if (w->port_input) {
			for (int i = 0; i < w->width; ++i)
				drv_count[bit_key(RTLIL::SigBit(w, i))]++;
		}
	}

	for (auto *c : mod->cells()) {
		for (const auto &conn : c->connections()) {
			bool is_in = !c->known() || c->input(conn.first);
			bool is_out = !c->known() || c->output(conn.first);
			std::string p_str = mod->twines().str(conn.first);
			for (int i = 0; i < conn.second.size(); ++i) {
				const RTLIL::SigBit &raw_b = conn.second[i];
				std::string bk = bit_key(raw_b);
				if (is_out && raw_b.wire != nullptr)
					drv_count[bk]++;
				if (is_in) {
					cs.user_edges++;
					edge_recs.push_back(c->type.str() + ":" + p_str + "[" + std::to_string(i) + "]<-" + bk);
				}
			}
		}
	}

	std::sort(edge_recs.begin(), edge_recs.end());
	std::ostringstream oss;
	for (const auto &kv : drv_count) {
		cs.driver_bits++;
		if (kv.second > 1)
			cs.multi_driver_bits++;
		oss << "D:" << kv.first << "=" << kv.second << ";";
	}
	for (const auto &e : edge_recs)
		oss << "U:" << e << ";";
	oss << "ALIAS=" << cs.alias_pairs << ";CONST=" << cs.const_driven_bits << ";INOUT=" << cs.inout_port_bits;
	cs.digest = sha256_hex(oss.str());
	cs.approx_bytes = sizeof(ConnectivitySnapshot) + drv_count.size() * 48 + edge_recs.size() * 40;
	return cs;
}

// REV-07: Canonical Signal Mapping with conservative rebuild on potentially-splitting deletion/reconnection
struct CanonSigMapSnapshot {
	size_t total_wire_bits = 0;
	size_t equivalence_classes = 0;
	size_t const_mapped_bits = 0;
	uint64_t split_rebuilds = 0;
	std::string digest;
	size_t approx_bytes = 0;

	bool same_mapping(const CanonSigMapSnapshot &o) const {
		return total_wire_bits == o.total_wire_bits &&
		       equivalence_classes == o.equivalence_classes &&
		       const_mapped_bits == o.const_mapped_bits &&
		       digest == o.digest;
	}
};

CanonSigMapSnapshot build_fresh_canon_sigmap(RTLIL::Module *mod, uint64_t split_rebuilds = 0) {
	CanonSigMapSnapshot snap;
	snap.split_rebuilds = split_rebuilds;
	SigMap sm(mod);

	std::vector<RTLIL::Wire*> wires(mod->wires().begin(), mod->wires().end());
	std::sort(wires.begin(), wires.end(), [](const RTLIL::Wire *a, const RTLIL::Wire *b) {
		return a->name.str() < b->name.str();
	});

	// Assign rename-stable canonical representative per equivalence class by lowest sorted wire bit
	std::map<RTLIL::SigBit, std::string> rep_first_name;
	std::set<RTLIL::SigBit> unique_reps;
	std::ostringstream oss;

	for (auto *w : wires) {
		for (int i = 0; i < w->width; ++i) {
			snap.total_wire_bits++;
			RTLIL::SigBit rep = sm(RTLIL::SigBit(w, i));
			std::string cur_lbl = w->name.str() + "[" + std::to_string(i) + "]";
			if (rep.wire == nullptr) {
				snap.const_mapped_bits++;
				char c = (rep.data == RTLIL::State::S1) ? '1' : ((rep.data == RTLIL::State::S0) ? '0' : 'X');
				oss << cur_lbl << "->CONST:" << c << ";";
			} else {
				unique_reps.insert(rep);
				auto it = rep_first_name.find(rep);
				if (it == rep_first_name.end()) {
					rep_first_name[rep] = cur_lbl;
					oss << cur_lbl << "->REP:" << cur_lbl << ";";
				} else {
					oss << cur_lbl << "->REP:" << it->second << ";";
				}
			}
		}
	}
	snap.equivalence_classes = unique_reps.size();
	snap.digest = sha256_hex(oss.str());
	snap.approx_bytes = sizeof(CanonSigMapSnapshot) + snap.total_wire_bits * 32;
	return snap;
}

struct HierarchySnapshot {
	std::vector<std::pair<std::string, size_t>> child_type_counts;
	std::string digest;
	size_t approx_bytes = 0;

	bool operator==(const HierarchySnapshot &o) const {
		return child_type_counts == o.child_type_counts && digest == o.digest;
	}
};

HierarchySnapshot build_fresh_hierarchy(RTLIL::Module *mod) {
	HierarchySnapshot hs;
	std::map<std::string, size_t> counts;
	for (auto *c : mod->cells()) {
		if (!c->type.begins_with("$"))
			counts[c->type.str()]++;
	}
	std::ostringstream oss;
	for (const auto &kv : counts) {
		hs.child_type_counts.push_back(kv);
		oss << kv.first << ":" << kv.second << ";";
	}
	hs.digest = sha256_hex(oss.str());
	hs.approx_bytes = sizeof(HierarchySnapshot) + counts.size() * 48;
	return hs;
}

// REV-08: Rename-invariant Structural Fingerprint (internal wire/cell renames do NOT alter digest,
// while semantic attributes `keep`/`init`, port interfaces, parameters, and connectivity DO alter it!).
struct StructFpSnapshot {
	size_t num_ports = 0;
	size_t num_cells = 0;
	size_t semantic_attrs = 0;
	std::string digest;
	size_t approx_bytes = 0;

	bool operator==(const StructFpSnapshot &o) const {
		return num_ports == o.num_ports &&
		       num_cells == o.num_cells &&
		       semantic_attrs == o.semantic_attrs &&
		       digest == o.digest;
	}
};

StructFpSnapshot build_fresh_struct_fp(RTLIL::Module *mod) {
	StructFpSnapshot fp;
	SigMap sm(mod);

	// Label public PORT wires by exact port name, and ALL non-port wires purely by structural signature
	std::map<RTLIL::SigBit, std::string> bit_role;
	std::vector<RTLIL::Wire*> ports;
	for (auto *w : mod->wires()) {
		if (w->port_id > 0)
			ports.push_back(w);
		if (w->get_bool_attribute(ID::keep))
			fp.semantic_attrs++;
		if (w->attributes.count(ID::init))
			fp.semantic_attrs++;
	}
	std::sort(ports.begin(), ports.end(), [](const RTLIL::Wire *a, const RTLIL::Wire *b) {
		if (a->port_id != b->port_id) return a->port_id < b->port_id;
		return a->name.str() < b->name.str();
	});
	fp.num_ports = ports.size();

	std::ostringstream oss;
	for (auto *w : ports) {
		oss << "PORT:" << w->port_id << ":" << w->name.str()
		    << ":" << (w->port_input ? "I" : "") << (w->port_output ? "O" : "")
		    << ":" << w->width << ":" << (w->is_signed ? 1 : 0) << ";";
		RTLIL::SigSpec cs = sm(RTLIL::SigSpec(w));
		for (int i = 0; i < cs.size(); ++i) {
			if (cs[i].wire != nullptr)
				bit_role[cs[i]] = "P:" + w->name.str() + "[" + std::to_string(i) + "]";
		}
	}

	// Degree signature for internal non-port canonical bits (100% invariant to private OR public internal wire renames!)
	std::map<RTLIL::SigBit, std::vector<std::string>> internal_uses;
	for (auto *c : mod->cells()) {
		fp.num_cells++;
		if (c->get_bool_attribute(ID::keep))
			fp.semantic_attrs++;
		for (const auto &conn : c->connections()) {
			RTLIL::SigSpec cs = sm(conn.second);
			std::string p_str = mod->twines().str(conn.first);
			for (int i = 0; i < cs.size(); ++i) {
				if (cs[i].wire != nullptr && !bit_role.count(cs[i])) {
					internal_uses[cs[i]].push_back(c->type.str() + "." + p_str + "[" + std::to_string(i) + "]");
				}
			}
		}
	}
	for (auto &kv : internal_uses) {
		std::sort(kv.second.begin(), kv.second.end());
		std::ostringstream bss;
		for (const auto &u : kv.second) bss << u << ",";
		std::string init_tag;
		if (kv.first.wire->attributes.count(ID::init)) {
			const auto &ic = kv.first.wire->attributes.at(ID::init);
			if (kv.first.offset < ic.size())
				init_tag = ":init=" + std::to_string(static_cast<int>(ic[kv.first.offset]));
		}
		if (kv.first.wire->get_bool_attribute(ID::keep))
			init_tag += ":keep=1";
		bit_role[kv.first] = "I:" + sha256_hex(bss.str() + init_tag).substr(0, 16);
	}

	auto fmt_sig = [&](const RTLIL::SigSpec &raw) {
		RTLIL::SigSpec cs = sm(raw);
		std::ostringstream s;
		for (int i = 0; i < cs.size(); ++i) {
			if (i > 0) s << ",";
			if (cs[i].wire == nullptr) {
				s << (cs[i].data == RTLIL::State::S1 ? "1" : (cs[i].data == RTLIL::State::S0 ? "0" : "X"));
			} else {
				auto it = bit_role.find(cs[i]);
				s << (it != bit_role.end() ? it->second : "UNCONN");
			}
		}
		return s.str();
	};

	std::vector<std::string> cell_sigs;
	cell_sigs.reserve(mod->cells_.size());
	for (auto *c : mod->cells()) {
		std::ostringstream cs;
		cs << c->type.str();
		if (c->get_bool_attribute(ID::keep)) cs << "[keep]";
		std::vector<std::pair<std::string, std::string>> params;
		for (const auto &pkv : c->parameters)
			params.emplace_back(mod->twines().str(pkv.first), pkv.second.as_string());
		std::sort(params.begin(), params.end());
		for (const auto &pkv : params)
			cs << "<" << pkv.first << "=" << pkv.second << ">";

		std::vector<std::pair<std::string, std::string>> conns;
		for (const auto &ckv : c->connections())
			conns.emplace_back(mod->twines().str(ckv.first), fmt_sig(ckv.second));
		std::sort(conns.begin(), conns.end());
		for (const auto &ckv : conns)
			cs << "(" << ckv.first << ":" << ckv.second << ")";
		cell_sigs.push_back(cs.str());
	}
	std::sort(cell_sigs.begin(), cell_sigs.end());
	for (const auto &cs : cell_sigs)
		oss << "CELL:" << cs << ";";

	// Also include port-to-port / constant direct output ties
	for (auto *w : ports) {
		if (w->port_output)
			oss << "OUTTIE:" << w->name.str() << "=" << fmt_sig(RTLIL::SigSpec(w)) << ";";
	}
	oss << "SEM_ATTRS=" << fp.semantic_attrs << ";PROCS=" << mod->processes.size() << ";MEMS=" << mod->memories.size();
	fp.digest = sha256_hex(oss.str());
	fp.approx_bytes = sizeof(StructFpSnapshot) + cell_sigs.size() * 64 + bit_role.size() * 32;
	return fp;
}

struct LivenessSnapshot {
	size_t live_cells = 0;
	size_t dead_cells = 0;
	size_t live_wire_bits = 0;
	size_t dead_wire_bits = 0;
	size_t approx_bytes = 0;

	bool operator==(const LivenessSnapshot &o) const {
		return live_cells == o.live_cells &&
		       dead_cells == o.dead_cells &&
		       live_wire_bits == o.live_wire_bits &&
		       dead_wire_bits == o.dead_wire_bits;
	}
};

LivenessSnapshot build_fresh_liveness(RTLIL::Module *mod) {
	LivenessSnapshot ls;
	SigMap sm(mod);
	dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> drivers;
	pool<RTLIL::SigBit> live_bits;
	pool<RTLIL::Cell*> live_cells_set;
	std::queue<RTLIL::SigBit> q;

	auto mark_sig = [&](const RTLIL::SigSpec &s) {
		for (const auto &b : sm(s)) {
			if (b.wire != nullptr && !live_bits.count(b)) {
				live_bits.insert(b);
				q.push(b);
			}
		}
	};

	for (auto *c : mod->cells()) {
		for (const auto &conn : c->connections()) {
			if (!c->known() || c->output(conn.first)) {
				for (const auto &b : sm(conn.second))
					if (b.wire != nullptr) drivers[b].push_back(c);
			}
		}
	}

	for (auto *w : mod->wires()) {
		if (w->port_output || w->get_bool_attribute(ID::keep))
			mark_sig(RTLIL::SigSpec(w));
	}
	for (auto *c : mod->cells()) {
		bool anchor = c->get_bool_attribute(ID::keep) || is_ff_cell(c) || !c->type.begins_with("$") ||
		              c->type.in(ID($mem_v2), ID($memwr_v2), ID($mem), ID($assert), ID($assume), ID($cover));
		if (anchor) {
			live_cells_set.insert(c);
			for (const auto &conn : c->connections())
				if (!c->known() || c->input(conn.first))
					mark_sig(conn.second);
		}
	}

	while (!q.empty()) {
		RTLIL::SigBit b = q.front();
		q.pop();
		auto it = drivers.find(b);
		if (it == drivers.end()) continue;
		for (auto *drv : it->second) {
			if (!live_cells_set.count(drv)) {
				live_cells_set.insert(drv);
				for (const auto &conn : drv->connections())
					if (!drv->known() || drv->input(conn.first))
						mark_sig(conn.second);
			}
		}
	}

	ls.live_cells = live_cells_set.size();
	ls.dead_cells = mod->cells_.size() - ls.live_cells;
	for (auto *w : mod->wires()) {
		RTLIL::SigSpec cs = sm(RTLIL::SigSpec(w));
		for (int i = 0; i < cs.size(); ++i) {
			if (cs[i].wire != nullptr && live_bits.count(cs[i]))
				ls.live_wire_bits++;
			else
				ls.dead_wire_bits++;
		}
	}
	ls.approx_bytes = sizeof(LivenessSnapshot) + live_bits.size() * 16 + live_cells_set.size() * 16;
	return ls;
}

// ============================================================================
// REV-03..05 & REV-11: Per-Design Lazy Typed Analysis Registry with
// Generation Lifetimes, RAII Exception-Safe MutationScope & LRU Memory Budget
// ============================================================================
struct ModuleAnalysisSlot {
	uint64_t generation_id = 0;
	RTLIL::Module *mod_ptr = nullptr;
	uint64_t domain_rev[9]{};

	bool valid[AK_COUNT]{};
	uint64_t built_at_tick[AK_COUNT]{};
	size_t slot_bytes[AK_COUNT]{};

	ConnectivitySnapshot conn;
	CanonSigMapSnapshot sigmap;
	HierarchySnapshot hier;
	StructFpSnapshot struct_fp;
	LivenessSnapshot liveness;
	uint64_t split_rebuilds = 0;
};

struct RevRegistryMonitor : public RTLIL::Monitor {
	RTLIL::Design *design = nullptr;
	uint64_t global_tick = 1;
	uint64_t next_generation_id = 1;
	int active_scope_depth = 0;
	uint32_t current_scope_observed_domains = CD_NONE;

	size_t max_budget_bytes = 64ull * 1024ull * 1024ull; // Default 64 MiB analysis cache budget
	size_t current_cached_bytes = 0;
	uint64_t hits = 0;
	uint64_t builds = 0;
	uint64_t invalidations = 0;
	uint64_t evictions = 0;
	uint64_t blackout_fallbacks = 0;

	std::map<RTLIL::IdString, ModuleAnalysisSlot> slots;
	pool<RTLIL::Module*> attached;

	// LRU list of (mod_name, AnalysisKind)
	std::list<std::pair<RTLIL::IdString, AnalysisKind>> lru;

	void attach(RTLIL::Design *d) {
		if (design != d) {
			detach_all();
			design = d;
		}
		if (!design) return;
		design->monitors.insert(this);

		// Purge dead/replaced modules
		std::vector<RTLIL::IdString> dead;
		for (const auto &kv : slots) {
			RTLIL::Module *cur = design->module(kv.first);
			if (cur == nullptr || cur != kv.second.mod_ptr)
				dead.push_back(kv.first);
		}
		for (const auto &id : dead)
			drop_module_slot(id);

		for (auto *m : design->modules()) {
			if (!attached.count(m)) {
				m->monitors.insert(this);
				attached.insert(m);
			}
			ensure_slot(m);
		}
	}

	void detach_all() {
		if (design)
			design->monitors.erase(this);
		for (auto *m : attached)
			m->monitors.erase(this);
		attached.clear();
		slots.clear();
		lru.clear();
		current_cached_bytes = 0;
		design = nullptr;
	}

	~RevRegistryMonitor() override {
		// Explicit detachment while Design is alive is performed by release_rev_registry() / on_shutdown().
	}

	ModuleAnalysisSlot &ensure_slot(RTLIL::Module *m) {
		auto it = slots.find(m->name);
		if (it == slots.end() || it->second.mod_ptr != m) {
			if (it != slots.end())
				drop_module_slot(m->name);
			ModuleAnalysisSlot s;
			s.generation_id = next_generation_id++;
			s.mod_ptr = m;
			slots[m->name] = s;
			return slots[m->name];
		}
		return it->second;
	}

	void drop_module_slot(RTLIL::IdString mname) {
		auto it = slots.find(mname);
		if (it == slots.end()) return;
		for (uint32_t k = 0; k < AK_COUNT; ++k) {
			if (it->second.valid[k]) {
				if (current_cached_bytes >= it->second.slot_bytes[k])
					current_cached_bytes -= it->second.slot_bytes[k];
				else
					current_cached_bytes = 0;
			}
		}
		lru.remove_if([&](const auto &p) { return p.first == mname; });
		slots.erase(it);
	}

	void record_mutation(RTLIL::Module *m, uint32_t domains, bool potentially_splitting_sigmap = false) {
		++global_tick;
		current_scope_observed_domains |= domains;
		if (m == nullptr) {
			// Design-wide invalidation
			for (auto &kv : slots)
				invalidate_slot(kv.first, kv.second, domains, potentially_splitting_sigmap);
			return;
		}
		auto &slot = ensure_slot(m);
		invalidate_slot(m->name, slot, domains, potentially_splitting_sigmap);
	}

	void invalidate_slot(RTLIL::IdString mname, ModuleAnalysisSlot &slot, uint32_t domains, bool split_sig) {
		for (int b = 0; b < 9; ++b) {
			if (domains & (1u << b))
				slot.domain_rev[b] = global_tick;
		}
		if (split_sig)
			slot.split_rebuilds++;

		for (uint32_t k = 0; k < AK_COUNT; ++k) {
			AnalysisKind ak = static_cast<AnalysisKind>(k);
			if (slot.valid[k] && (invalidating_domains_for(ak) & domains) != 0) {
				slot.valid[k] = false;
				invalidations++;
				if (current_cached_bytes >= slot.slot_bytes[k])
					current_cached_bytes -= slot.slot_bytes[k];
				else
					current_cached_bytes = 0;
				slot.slot_bytes[k] = 0;
				lru.remove(std::make_pair(mname, ak));
			}
		}
	}

	void touch_lru(RTLIL::IdString mname, AnalysisKind ak) {
		auto key = std::make_pair(mname, ak);
		lru.remove(key);
		lru.push_back(key);
		evict_to_budget();
	}

	void evict_to_budget() {
		while (current_cached_bytes > max_budget_bytes && !lru.empty()) {
			auto victim = lru.front();
			lru.pop_front();
			auto it = slots.find(victim.first);
			if (it == slots.end()) continue;
			uint32_t k = static_cast<uint32_t>(victim.second);
			if (it->second.valid[k]) {
				it->second.valid[k] = false;
				if (current_cached_bytes >= it->second.slot_bytes[k])
					current_cached_bytes -= it->second.slot_bytes[k];
				else
					current_cached_bytes = 0;
				it->second.slot_bytes[k] = 0;
				evictions++;
			}
		}
	}

	const ConnectivitySnapshot &get_connectivity(RTLIL::Module *m) {
		auto &s = ensure_slot(m);
		if (s.valid[AK_CONNECTIVITY]) {
			hits++;
			touch_lru(m->name, AK_CONNECTIVITY);
			return s.conn;
		}
		builds++;
		s.conn = build_fresh_connectivity(m);
		s.valid[AK_CONNECTIVITY] = true;
		s.built_at_tick[AK_CONNECTIVITY] = global_tick;
		s.slot_bytes[AK_CONNECTIVITY] = s.conn.approx_bytes;
		current_cached_bytes += s.conn.approx_bytes;
		touch_lru(m->name, AK_CONNECTIVITY);
		return s.conn;
	}

	const CanonSigMapSnapshot &get_canon_sigmap(RTLIL::Module *m) {
		auto &s = ensure_slot(m);
		if (s.valid[AK_CANON_SIGMAP]) {
			hits++;
			touch_lru(m->name, AK_CANON_SIGMAP);
			return s.sigmap;
		}
		builds++;
		s.sigmap = build_fresh_canon_sigmap(m, s.split_rebuilds);
		s.valid[AK_CANON_SIGMAP] = true;
		s.built_at_tick[AK_CANON_SIGMAP] = global_tick;
		s.slot_bytes[AK_CANON_SIGMAP] = s.sigmap.approx_bytes;
		current_cached_bytes += s.sigmap.approx_bytes;
		touch_lru(m->name, AK_CANON_SIGMAP);
		return s.sigmap;
	}

	const HierarchySnapshot &get_hierarchy(RTLIL::Module *m) {
		auto &s = ensure_slot(m);
		if (s.valid[AK_HIERARCHY]) {
			hits++;
			touch_lru(m->name, AK_HIERARCHY);
			return s.hier;
		}
		builds++;
		s.hier = build_fresh_hierarchy(m);
		s.valid[AK_HIERARCHY] = true;
		s.built_at_tick[AK_HIERARCHY] = global_tick;
		s.slot_bytes[AK_HIERARCHY] = s.hier.approx_bytes;
		current_cached_bytes += s.hier.approx_bytes;
		touch_lru(m->name, AK_HIERARCHY);
		return s.hier;
	}

	const StructFpSnapshot &get_struct_fp(RTLIL::Module *m) {
		auto &s = ensure_slot(m);
		if (s.valid[AK_STRUCT_FP]) {
			hits++;
			touch_lru(m->name, AK_STRUCT_FP);
			return s.struct_fp;
		}
		builds++;
		s.struct_fp = build_fresh_struct_fp(m);
		s.valid[AK_STRUCT_FP] = true;
		s.built_at_tick[AK_STRUCT_FP] = global_tick;
		s.slot_bytes[AK_STRUCT_FP] = s.struct_fp.approx_bytes;
		current_cached_bytes += s.struct_fp.approx_bytes;
		touch_lru(m->name, AK_STRUCT_FP);
		return s.struct_fp;
	}

	const LivenessSnapshot &get_liveness(RTLIL::Module *m) {
		auto &s = ensure_slot(m);
		if (s.valid[AK_LIVENESS]) {
			hits++;
			touch_lru(m->name, AK_LIVENESS);
			return s.liveness;
		}
		builds++;
		s.liveness = build_fresh_liveness(m);
		s.valid[AK_LIVENESS] = true;
		s.built_at_tick[AK_LIVENESS] = global_tick;
		s.slot_bytes[AK_LIVENESS] = s.liveness.approx_bytes;
		current_cached_bytes += s.liveness.approx_bytes;
		touch_lru(m->name, AK_LIVENESS);
		return s.liveness;
	}

	// RTLIL::Monitor callbacks (REV-03)
	void notify_module_add(RTLIL::Module *m) override {
		if (m) {
			m->monitors.insert(this);
			attached.insert(m);
			ensure_slot(m);
		}
		record_mutation(nullptr, CD_HIERARCHY);
	}
	void notify_module_del(RTLIL::Module *m) override {
		if (m) {
			attached.erase(m);
			m->monitors.erase(this);
			drop_module_slot(m->name);
		}
		record_mutation(nullptr, CD_HIERARCHY);
	}
	void notify_connect(RTLIL::Cell *cell, RTLIL::IdString, const RTLIL::SigSpec &old_sig, const RTLIL::SigSpec &) override {
		uint32_t dom = CD_CONNECTIVITY;
		if (cell && is_ff_cell(cell)) dom |= CD_SEQUENTIAL;
		if (cell && !cell->type.begins_with("$")) dom |= CD_HIERARCHY;
		record_mutation(cell ? cell->module : nullptr, dom, old_sig.size() > 0);
	}
	void notify_connect(RTLIL::Module *m, const RTLIL::SigSig &) override {
		record_mutation(m, CD_CONNECTIVITY, true);
	}
	void notify_connect(RTLIL::Module *m, const std::vector<RTLIL::SigSig> &) override {
		record_mutation(m, CD_CONNECTIVITY, true);
	}
	void notify_blackout(RTLIL::Module *m) override {
		blackout_fallbacks++;
		record_mutation(m, CD_UNKNOWN_BLACKOUT, true);
	}
};

std::map<RTLIL::Design*, std::unique_ptr<RevRegistryMonitor>> &rev_registry_map() {
	static std::map<RTLIL::Design*, std::unique_ptr<RevRegistryMonitor>> reg_map;
	return reg_map;
}

RevRegistryMonitor &get_rev_registry(RTLIL::Design *design) {
	auto &reg_map = rev_registry_map();
	auto it = reg_map.find(design);
	if (it == reg_map.end()) {
		auto ptr = std::make_unique<RevRegistryMonitor>();
		ptr->attach(design);
		auto &ref = *ptr;
		reg_map[design] = std::move(ptr);
		return ref;
	}
	it->second->attach(design);
	return *it->second;
}

void release_rev_registry(RTLIL::Design *design) {
	auto &reg_map = rev_registry_map();
	auto it = reg_map.find(design);
	if (it != reg_map.end()) {
		it->second->detach_all();
		reg_map.erase(it);
	}
}

struct ScopedDesignRegistryCleanup {
	RTLIL::Design *d = nullptr;
	explicit ScopedDesignRegistryCleanup(RTLIL::Design *design) : d(design) {}
	~ScopedDesignRegistryCleanup() {
		if (d)
			release_rev_registry(d);
	}
};

// REV-04 / OPT-02: Exception-Safe RAII MutationScope
class MutationScope {
public:
	MutationScope(RevRegistryMonitor &reg, RTLIL::Module *target_mod, uint32_t declared_potential_domains)
		: reg_(reg),
		  target_mod_(target_mod),
		  declared_domains_(declared_potential_domains),
		  saved_scope_domains_(reg.current_scope_observed_domains),
		  uncaught_on_entry_(std::uncaught_exceptions())
	{
		reg_.active_scope_depth++;
		reg_.current_scope_observed_domains = CD_NONE;
	}

	void commit(uint32_t explicit_unmonitored_domains = CD_NONE) {
		if (committed_) return;
		if (explicit_unmonitored_domains != CD_NONE)
			reg_.record_mutation(target_mod_, explicit_unmonitored_domains, (explicit_unmonitored_domains & CD_CONNECTIVITY) != 0);
		observed_domains_ = reg_.current_scope_observed_domains;
		committed_ = true;
	}

	uint32_t observed_domains() const { return observed_domains_; }
	uint32_t declared_domains() const { return declared_domains_; }

	~MutationScope() {
		reg_.active_scope_depth--;
		bool unwinding = (std::uncaught_exceptions() > uncaught_on_entry_);
		if (unwinding || !committed_) {
			// Early return or thrown exception -> conservative blackout invalidation!
			reg_.blackout_fallbacks++;
			reg_.record_mutation(target_mod_, CD_UNKNOWN_BLACKOUT | declared_domains_, true);
		}
		reg_.current_scope_observed_domains |= saved_scope_domains_;
	}

private:
	RevRegistryMonitor &reg_;
	RTLIL::Module *target_mod_ = nullptr;
	uint32_t declared_domains_ = CD_UNKNOWN_BLACKOUT;
	uint32_t saved_scope_domains_ = CD_NONE;
	uint32_t observed_domains_ = CD_NONE;
	int uncaught_on_entry_ = 0;
	bool committed_ = false;
};

// Verify ALL 5 maintained analyses in `reg` against fresh builds on `mod`
bool verify_all_analyses_on_module(RevRegistryMonitor &reg, RTLIL::Module *mod, std::string &mismatch_detail) {
	const auto &c_conn = reg.get_connectivity(mod);
	const auto &c_sig  = reg.get_canon_sigmap(mod);
	const auto &c_hier = reg.get_hierarchy(mod);
	const auto &c_fp   = reg.get_struct_fp(mod);
	const auto &c_live = reg.get_liveness(mod);

	auto f_conn = build_fresh_connectivity(mod);
	auto f_sig  = build_fresh_canon_sigmap(mod);
	auto f_hier = build_fresh_hierarchy(mod);
	auto f_fp   = build_fresh_struct_fp(mod);
	auto f_live = build_fresh_liveness(mod);

	if (!(c_conn == f_conn)) { mismatch_detail = "ConnectivitySnapshot mismatch on " + mod->name.str(); return false; }
	if (!c_sig.same_mapping(f_sig)) { mismatch_detail = "CanonSigMapSnapshot mismatch on " + mod->name.str(); return false; }
	if (!(c_hier == f_hier)) { mismatch_detail = "HierarchySnapshot mismatch on " + mod->name.str(); return false; }
	if (!(c_fp == f_fp)) { mismatch_detail = "StructFpSnapshot mismatch on " + mod->name.str(); return false; }
	if (!(c_live == f_live)) { mismatch_detail = "LivenessSnapshot mismatch on " + mod->name.str(); return false; }
	return true;
}

// ============================================================================
// OPT-01..07: Audited Pass-Effects & Preservation Metadata Table
// ============================================================================
struct PassEffectContract {
	std::string pass_name;
	bool audited = false;
	uint32_t potential_effects = CD_UNKNOWN_BLACKOUT;
	uint32_t unmonitored_direct_writes = CD_UNKNOWN_BLACKOUT; // Direct writes Yosys RTLIL::Monitor does not observe
	const char *notes = "";
};

PassEffectContract lookup_pass_effect_contract(const std::string &cmd_name) {
	// OPT-05..07: Only audited passes get non-blackout preservation; everything else defaults conservatively to CD_UNKNOWN_BLACKOUT!
	if (cmd_name == "opt_clean") {
		return {"opt_clean", true,
		        CD_NAMES | CD_CONNECTIVITY,
		        CD_CONNECTIVITY, // Module::remove(wires/cells) mutates wires_/cells_ directly without notify_connect
		        "Prunes unused wires/cells without altering port interfaces, hierarchy, or sequential semantics when keep/public ports preserved"};
	}
	if (cmd_name == "opt_expr") {
		return {"opt_expr", true,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS,
		        "Folds constants/identities in combinational cells; preserves module ports (CD_INTERFACES) and submodule hierarchy (CD_HIERARCHY)"};
	}
	if (cmd_name == "opt_merge" || cmd_name == "opt_muxtree" || cmd_name == "opt_reduce" || cmd_name == "wreduce") {
		return {cmd_name, true,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS,
		        "Merges isomorphic cells / prunes unreachable mux branches / narrows word widths; preserves CD_INTERFACES and CD_HIERARCHY"};
	}
	if (cmd_name == "opt_dff") {
		return {"opt_dff", true,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS | CD_SEQUENTIAL | CD_ATTRS,
		        CD_CONNECTIVITY | CD_FUNC_PARAMS | CD_SEQUENTIAL | CD_ATTRS,
		        "Modifies FF enables/resets/constant-Q folding; explicitly invalidates CD_SEQUENTIAL while preserving CD_INTERFACES and CD_HIERARCHY"};
	}
	return {cmd_name, false, CD_UNKNOWN_BLACKOUT, CD_UNKNOWN_BLACKOUT, "Unaudited pass: conservative blackout invalidation"};
}

// Execute a pass under MutationScope + optional shadow differential validation (OPT-02 & OPT-03)
bool run_pass_with_effects_and_shadow(
	RTLIL::Design *design,
	RTLIL::Module *mod,
	const std::string &pass_cmd,
	const PassEffectContract &contract,
	bool shadow_check,
	std::string &err_detail)
{
	auto &reg = get_rev_registry(design);
	// Warm all 5 analyses prior to pass execution so false preservation claims are caught!
	if (shadow_check) {
		(void)reg.get_connectivity(mod);
		(void)reg.get_canon_sigmap(mod);
		(void)reg.get_hierarchy(mod);
		(void)reg.get_struct_fp(mod);
		(void)reg.get_liveness(mod);
	}

	{
		MutationScope scope(reg, mod, contract.potential_effects);
		Pass::call_on_module(design, mod, pass_cmd);
		scope.commit(contract.unmonitored_direct_writes);
	}

	if (shadow_check) {
		if (!verify_all_analyses_on_module(reg, mod, err_detail))
			return false;
	}
	return true;
}

// ============================================================================
// OPT-09: Bounded Within-Module Cone Worklist Simplifier
//   Simplifies local constant/identity 1-bit & word-level gates (`$_NOT_`, `$_BUF_`,
//   `$_AND_`, `$_OR_`, `$_XOR_`, `$_MUX_`) and prunes newly dead upstream drivers
//   using a bounded FIFO worklist instead of scanning all cells in the module!
// ============================================================================
struct BoundedWorklistStats {
	size_t total_module_cells = 0;
	size_t worklist_pops = 0;
	size_t simplified_cells = 0;
	size_t dead_cells_pruned = 0;
	bool budget_reached = false;
};

BoundedWorklistStats run_bounded_cone_worklist(RTLIL::Module *mod, size_t max_pops_budget) {
	BoundedWorklistStats st;
	st.total_module_cells = mod->cells_.size();
	SigMap sm(mod);

	dict<RTLIL::SigBit, std::vector<RTLIL::Cell*>> bit_users;
	dict<RTLIL::SigBit, RTLIL::Cell*> bit_single_drv;
	dict<RTLIL::SigBit, int> bit_refcount;

	for (auto *w : mod->wires()) {
		if (w->port_output || w->get_bool_attribute(ID::keep)) {
			for (auto b : sm(RTLIL::SigSpec(w)))
				if (b.wire) bit_refcount[b] += 2;
		}
	}

	std::queue<RTLIL::Cell*> wl;
	pool<RTLIL::Cell*> in_wl;

	auto is_const_or_alias_candidate = [&](RTLIL::Cell *c) -> bool {
		if (c->type.in(ID($_BUF_), ID($_NOT_), ID($_AND_), ID($_OR_), ID($_XOR_), ID($_MUX_))) {
			for (const auto &conn : c->connections()) {
				if (c->input(conn.first)) {
					RTLIL::SigSpec s = sm(conn.second);
					if (!s.empty() && s[0].wire == nullptr)
						return true;
				}
			}
			if (c->type == ID($_MUX_)) {
				if (sm(c->getPort(ID::A)) == sm(c->getPort(ID::B)))
					return true;
			}
			if (c->type.in(ID($_AND_), ID($_OR_), ID($_XOR_))) {
				if (sm(c->getPort(ID::A)) == sm(c->getPort(ID::B)))
					return true;
			}
		}
		return false;
	};

	for (auto *c : mod->cells()) {
		for (const auto &conn : c->connections()) {
			RTLIL::SigSpec cs = sm(conn.second);
			if (!c->known() || c->input(conn.first)) {
				for (auto b : cs) {
					if (b.wire) {
						bit_users[b].push_back(c);
						bit_refcount[b]++;
					}
				}
			}
			if (c->known() && c->output(conn.first)) {
				for (auto b : cs) {
					if (b.wire)
						bit_single_drv[b] = c;
				}
			}
		}
		if (is_const_or_alias_candidate(c)) {
			wl.push(c);
			in_wl.insert(c);
		}
	}

	pool<RTLIL::Cell*> removed;
	while (!wl.empty()) {
		if (st.worklist_pops >= max_pops_budget) {
			st.budget_reached = true;
			break;
		}
		RTLIL::Cell *c = wl.front();
		wl.pop();
		in_wl.erase(c);
		if (removed.count(c))
			continue;
		st.worklist_pops++;

		bool replace_y = false;
		RTLIL::SigBit new_y;
		if (c->type == ID($_BUF_)) {
			replace_y = true;
			new_y = sm(c->getPort(ID::A))[0];
		} else if (c->type == ID($_NOT_)) {
			RTLIL::SigBit a = sm(c->getPort(ID::A))[0];
			if (a.wire == nullptr && (a.data == RTLIL::State::S0 || a.data == RTLIL::State::S1)) {
				replace_y = true;
				new_y = RTLIL::SigBit(a.data == RTLIL::State::S0 ? RTLIL::State::S1 : RTLIL::State::S0);
			}
		} else if (c->type == ID($_AND_)) {
			RTLIL::SigBit a = sm(c->getPort(ID::A))[0];
			RTLIL::SigBit b = sm(c->getPort(ID::B))[0];
			if (a == RTLIL::SigBit(RTLIL::State::S0) || b == RTLIL::SigBit(RTLIL::State::S0)) {
				replace_y = true; new_y = RTLIL::SigBit(RTLIL::State::S0);
			} else if (a == RTLIL::SigBit(RTLIL::State::S1)) {
				replace_y = true; new_y = b;
			} else if (b == RTLIL::SigBit(RTLIL::State::S1) || a == b) {
				replace_y = true; new_y = a;
			}
		} else if (c->type == ID($_OR_)) {
			RTLIL::SigBit a = sm(c->getPort(ID::A))[0];
			RTLIL::SigBit b = sm(c->getPort(ID::B))[0];
			if (a == RTLIL::SigBit(RTLIL::State::S1) || b == RTLIL::SigBit(RTLIL::State::S1)) {
				replace_y = true; new_y = RTLIL::SigBit(RTLIL::State::S1);
			} else if (a == RTLIL::SigBit(RTLIL::State::S0)) {
				replace_y = true; new_y = b;
			} else if (b == RTLIL::SigBit(RTLIL::State::S0) || a == b) {
				replace_y = true; new_y = a;
			}
		} else if (c->type == ID($_XOR_)) {
			RTLIL::SigBit a = sm(c->getPort(ID::A))[0];
			RTLIL::SigBit b = sm(c->getPort(ID::B))[0];
			if (a == b) {
				replace_y = true; new_y = RTLIL::SigBit(RTLIL::State::S0);
			} else if (a == RTLIL::SigBit(RTLIL::State::S0)) {
				replace_y = true; new_y = b;
			} else if (b == RTLIL::SigBit(RTLIL::State::S0)) {
				replace_y = true; new_y = a;
			}
		} else if (c->type == ID($_MUX_)) {
			RTLIL::SigBit a = sm(c->getPort(ID::A))[0];
			RTLIL::SigBit b = sm(c->getPort(ID::B))[0];
			RTLIL::SigBit s = sm(c->getPort(ID::S))[0];
			if (s == RTLIL::SigBit(RTLIL::State::S0) || a == b) {
				replace_y = true; new_y = a;
			} else if (s == RTLIL::SigBit(RTLIL::State::S1)) {
				replace_y = true; new_y = b;
			}
		}

		if (replace_y) {
			RTLIL::SigBit y_raw = c->getPort(ID::Y)[0];
			RTLIL::SigBit y_can = sm(y_raw);
			// Decrement input refcounts & enqueue upstream dead-driver candidates
			std::vector<RTLIL::SigBit> old_ins;
			for (const auto &conn : c->connections()) {
				if (c->input(conn.first))
					for (auto ib : sm(conn.second))
						if (ib.wire) old_ins.push_back(ib);
			}

			mod->connect(y_raw, new_y);
			sm.add(y_raw, new_y);
			removed.insert(c);
			st.simplified_cells++;

			// Enqueue downstream users of `y_can`
			auto it_u = bit_users.find(y_can);
			if (it_u != bit_users.end()) {
				for (auto *usr : it_u->second) {
					if (!removed.count(usr) && !in_wl.count(usr)) {
						wl.push(usr);
						in_wl.insert(usr);
					}
				}
			}

			// Upstream dead-cone propagation
			for (auto ib : old_ins) {
				if (--bit_refcount[ib] <= 0) {
					auto it_d = bit_single_drv.find(ib);
					if (it_d != bit_single_drv.end() && !removed.count(it_d->second) &&
					    !it_d->second->get_bool_attribute(ID::keep) && !is_ff_cell(it_d->second) &&
					    it_d->second->type.begins_with("$_")) {
						wl.push(it_d->second);
						in_wl.insert(it_d->second);
					}
				}
			}
			mod->remove(c);
			continue;
		}

		// Check if cell's output bit has zero live users -> prune upstream dead cell!
		if (c->type.begins_with("$_") && !c->get_bool_attribute(ID::keep) && !is_ff_cell(c) && c->hasPort(ID::Y)) {
			RTLIL::SigBit y_can = sm(c->getPort(ID::Y)[0]);
			if (y_can.wire != nullptr && bit_refcount[y_can] <= 0) {
				std::vector<RTLIL::SigBit> old_ins;
				for (const auto &conn : c->connections()) {
					if (c->input(conn.first))
						for (auto ib : sm(conn.second))
							if (ib.wire) old_ins.push_back(ib);
				}
				removed.insert(c);
				st.dead_cells_pruned++;
				for (auto ib : old_ins) {
					if (--bit_refcount[ib] <= 0) {
						auto it_d = bit_single_drv.find(ib);
						if (it_d != bit_single_drv.end() && !removed.count(it_d->second) && !in_wl.count(it_d->second)) {
							wl.push(it_d->second);
							in_wl.insert(it_d->second);
						}
					}
				}
				mod->remove(c);
			}
		}
	}
	return st;
}

void shutdown_all_rev_registries() {
	auto &reg_map = rev_registry_map();
	RTLIL::Design *live_d = yosys_get_design();
	if (live_d != nullptr) {
		auto it = reg_map.find(live_d);
		if (it != reg_map.end() && it->second)
			it->second->detach_all();
	}
	reg_map.clear();
}

} // namespace

// ============================================================================
// Pass 1: `phoenix_rev_audit` (REV-01..12 selftests, randomized mutation fuzzer & shadow verifier)
// ============================================================================
struct PhoenixRevAuditPass : public Pass {
	PhoenixRevAuditPass() : Pass("phoenix_rev_audit", "Revision domains, split-safe SigMap, typed analysis registry & differential fuzzer (M2 REV-01..12)") {}

	void on_shutdown() override {
		shutdown_all_rev_registries();
	}

	void help() override {
		log("\n");
		log("    phoenix_rev_audit [-selftest] [-fuzz_seeds <N>] [-fuzz_steps <K>]\n");
		log("                      [-shadow_run <pass_script>] [-max_bytes <B>] [-json <out.json>]\n");
		log("\n");
		log("Audits 9-domain revision tracking, exception-safe MutationScope rollback, module\n");
		log("delete/recreate generation lifetimes, split-safe CanonicalSigMap vs naive union-find,\n");
		log("rename-invariant StructuralFingerprint, LRU byte-budget eviction, seeded randomized\n");
		log("mutation differential parity, and shadow verification across real Yosys passes.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		bool do_selftest = false;
		int fuzz_seeds = 0;
		int fuzz_steps = 24;
		std::string shadow_script, json_out;
		size_t max_bytes = 0;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-selftest") {
				do_selftest = true;
			} else if (args[argidx] == "-fuzz_seeds" && argidx + 1 < args.size()) {
				fuzz_seeds = std::max(0, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-fuzz_steps" && argidx + 1 < args.size()) {
				fuzz_steps = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-shadow_run" && argidx + 1 < args.size()) {
				shadow_script = strip_q(args[++argidx]);
			} else if (args[argidx] == "-max_bytes" && argidx + 1 < args.size()) {
				max_bytes = static_cast<size_t>(std::strtoull(args[++argidx].c_str(), nullptr, 10));
			} else if (args[argidx] == "-json" && argidx + 1 < args.size()) {
				json_out = strip_q(args[++argidx]);
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		auto &reg = get_rev_registry(design);
		if (max_bytes > 0) {
			reg.max_budget_bytes = max_bytes;
			reg.evict_to_budget();
		}

		bool selftest_ok = true;
		bool uf_split_caught = false;
		bool rename_invariance_ok = false;
		bool exception_blackout_ok = false;
		bool generation_recreate_ok = false;
		bool budget_eviction_ok = false;

		if (do_selftest) {
			// 1. REV-07: Naive persistent union-find failure vs CanonicalSigMap conservative split rebuild!
			RTLIL::Design d_uf;
			ScopedDesignRegistryCleanup d_uf_guard(&d_uf);
			RTLIL::Module *m_uf = d_uf.addModule(d_uf.twines().add("\\uf_mod"));
			RTLIL::Wire *wa = m_uf->addWire(d_uf.twines().add("\\wa"), 1);
			RTLIL::Wire *wb = m_uf->addWire(d_uf.twines().add("\\wb"), 1);
			RTLIL::Wire *wc = m_uf->addWire(d_uf.twines().add("\\wc"), 1);
			wa->port_id = 1; wa->port_input = true;
			wc->port_id = 2; wc->port_output = true;
			m_uf->fixup_ports();
			m_uf->connect(wb, wa);
			m_uf->connect(wc, wb);

			SigMap naive_persistent_uf(m_uf);
			auto &uf_reg = get_rev_registry(&d_uf);
			(void)uf_reg.get_canon_sigmap(m_uf);

			// Now split the middle bridge `wc = wb` and drive `wc = 1'b0`!
			std::vector<RTLIL::SigSig> kept_conns = {RTLIL::SigSig(wb, wa), RTLIL::SigSig(wc, RTLIL::State::S0)};
			m_uf->new_connections(kept_conns);

			// Naive union-find still equates `wc` with `wa`, whereas fresh SigMap maps `wc -> 1'b0`!
			SigMap fresh_uf(m_uf);
			bool naive_wrong = (naive_persistent_uf(RTLIL::SigBit(wc, 0)) != fresh_uf(RTLIL::SigBit(wc, 0)));
			std::string uf_err;
			bool maintained_right = verify_all_analyses_on_module(uf_reg, m_uf, uf_err) &&
			                        (uf_reg.slots[m_uf->name].split_rebuilds >= 1);
			uf_split_caught = naive_wrong && maintained_right;

			// 2. REV-08: Private wire rename preserves StructuralFingerprint (`AK_STRUCT_FP` stays cached & equal!)
			RTLIL::Wire *w_priv = m_uf->addWire(d_uf.twines().add("$priv_old"), 1);
			RTLIL::Cell *inv_c = m_uf->addNot(d_uf.twines().add("$inv0"), wa, w_priv);
			(void)inv_c;
			uf_reg.record_mutation(m_uf, CD_CONNECTIVITY | CD_FUNC_PARAMS);
			std::string fp_before = uf_reg.get_struct_fp(m_uf).digest;
			uint64_t builds_before = uf_reg.builds;
			m_uf->rename(w_priv, d_uf.twines().add("$priv_renamed"));
			uf_reg.record_mutation(m_uf, CD_NAMES); // Only CD_NAMES!
			std::string fp_cached = uf_reg.get_struct_fp(m_uf).digest;
			uint64_t builds_after = uf_reg.builds;
			std::string fp_fresh = build_fresh_struct_fp(m_uf).digest;
			rename_invariance_ok = (fp_before == fp_cached) && (fp_cached == fp_fresh) && (builds_after == builds_before);

			// 3. REV-04: Thrown exception inside MutationScope triggers automatic blackout invalidation
			try {
				MutationScope bad_scope(uf_reg, m_uf, CD_NAMES);
				RTLIL::Wire *w_extra = m_uf->addWire(d_uf.twines().add("\\w_exc"), 1);
				m_uf->addNot(d_uf.twines().add("$inv_exc"), wa, w_extra);
				throw std::runtime_error("simulated_pass_exception");
			} catch (const std::runtime_error &) {
			}
			exception_blackout_ok = !uf_reg.slots[m_uf->name].valid[AK_STRUCT_FP] &&
			                        (uf_reg.blackout_fallbacks >= 1) &&
			                        verify_all_analyses_on_module(uf_reg, m_uf, uf_err);

			// 4. REV-03 / REV-05: Delete & recreate module with identical name bumps generation_id and drops stale cache
			uint64_t gen1 = uf_reg.slots[m_uf->name].generation_id;
			d_uf.remove(m_uf);
			RTLIL::Module *m_reborn = d_uf.addModule(d_uf.twines().add("\\uf_mod"));
			RTLIL::Wire *rx = m_reborn->addWire(d_uf.twines().add("\\rx"), 1);
			rx->port_id = 1; rx->port_input = true;
			m_reborn->fixup_ports();
			uint64_t gen2 = uf_reg.ensure_slot(m_reborn).generation_id;
			generation_recreate_ok = (gen2 > gen1) && verify_all_analyses_on_module(uf_reg, m_reborn, uf_err);

			// 5. REV-11: Tight byte budget evicts LRU entries cleanly while keeping subsequent queries accurate
			uf_reg.max_budget_bytes = 128;
			(void)uf_reg.get_connectivity(m_reborn);
			(void)uf_reg.get_canon_sigmap(m_reborn);
			(void)uf_reg.get_struct_fp(m_reborn);
			(void)uf_reg.get_liveness(m_reborn);
			budget_eviction_ok = (uf_reg.evictions >= 2) && (uf_reg.current_cached_bytes <= 4096) &&
			                     verify_all_analyses_on_module(uf_reg, m_reborn, uf_err);

			selftest_ok = uf_split_caught && rename_invariance_ok && exception_blackout_ok &&
			              generation_recreate_ok && budget_eviction_ok;
			if (!selftest_ok)
				log_error("phoenix_rev_audit -selftest FAILED (uf=%d ren=%d exc=%d gen=%d ev=%d)\n",
				          uf_split_caught, rename_invariance_ok, exception_blackout_ok, generation_recreate_ok, budget_eviction_ok);
		}

		// REV-09: Seeded randomized legal mutation fuzzer with step-by-step differential verification!
		uint64_t fuzz_total_steps = 0;
		uint64_t fuzz_mismatches = 0;
		std::string first_fuzz_failure;
		for (int seed = 1; seed <= fuzz_seeds; ++seed) {
			std::mt19937 rng(static_cast<uint32_t>(0xC0FFEE00u + seed));
			RTLIL::Design fd;
			ScopedDesignRegistryCleanup fd_guard(&fd);
			RTLIL::Module *fm = fd.addModule(fd.twines().add("\\fuzz_top"));
			std::vector<RTLIL::Wire*> pool_wires;
			for (int p = 0; p < 4; ++p) {
				RTLIL::Wire *pw = fm->addWire(fd.twines().add("\\in_" + std::to_string(p)), 1);
				pw->port_id = p + 1; pw->port_input = true;
				pool_wires.push_back(pw);
			}
			RTLIL::Wire *out_w = fm->addWire(fd.twines().add("\\out_y"), 1);
			out_w->port_id = 5; out_w->port_output = true;
			fm->fixup_ports();
			fm->connect(out_w, pool_wires[0]);

			auto &freg = get_rev_registry(&fd);
			std::vector<RTLIL::Cell*> pool_cells;
			int uid = 1;

			for (int step = 0; step < fuzz_steps; ++step) {
				int act = static_cast<int>(rng() % 6);
				if (act == 0 || pool_cells.empty()) {
					// Add binary logic cell
					RTLIL::Wire *nw = fm->addWire(fd.twines().add("$fw_" + std::to_string(uid++)), 1);
					RTLIL::Wire *a = pool_wires[rng() % pool_wires.size()];
					RTLIL::Wire *b = pool_wires[rng() % pool_wires.size()];
					RTLIL::Cell *nc = (rng() % 2 == 0)
						? fm->addAndGate(fd.twines().add("$fc_" + std::to_string(uid++)), a, b, nw)
						: fm->addXorGate(fd.twines().add("$fc_" + std::to_string(uid++)), a, b, nw);
					pool_wires.push_back(nw);
					pool_cells.push_back(nc);
					freg.record_mutation(fm, CD_CONNECTIVITY | CD_FUNC_PARAMS);
				} else if (act == 1 && pool_wires.size() > 5) {
					// Private wire rename (CD_NAMES only!)
					size_t wi = 4 + (rng() % (pool_wires.size() - 4));
					fm->rename(pool_wires[wi], fd.twines().add("$fw_ren_" + std::to_string(uid++)));
					freg.record_mutation(fm, CD_NAMES);
				} else if (act == 2 && !pool_cells.empty()) {
					// Reconnect input A of an existing cell
					RTLIL::Cell *c = pool_cells[rng() % pool_cells.size()];
					RTLIL::Wire *nw_in = pool_wires[rng() % 4];
					c->setPort(ID::A, nw_in);
				} else if (act == 3 && !pool_wires.empty()) {
					// Toggle semantic `keep` attribute on a wire (CD_ATTRS)
					RTLIL::Wire *tw = pool_wires[rng() % pool_wires.size()];
					if (tw->get_bool_attribute(ID::keep))
						tw->attributes.erase(ID::keep);
					else
						tw->set_bool_attribute(ID::keep, true);
					freg.record_mutation(fm, CD_ATTRS);
				} else if (act == 4 && pool_wires.size() > 4) {
					// Rewire output connection (splitting old connection!)
					RTLIL::Wire *src = pool_wires[rng() % pool_wires.size()];
					std::vector<RTLIL::SigSig> nconns = {RTLIL::SigSig(out_w, src)};
					fm->new_connections(nconns);
				} else if (act == 5 && pool_cells.size() > 1) {
					// Remove a cell
					size_t ci = rng() % pool_cells.size();
					RTLIL::Cell *victim = pool_cells[ci];
					pool_cells.erase(pool_cells.begin() + static_cast<std::ptrdiff_t>(ci));
					fm->remove(victim);
					freg.record_mutation(fm, CD_CONNECTIVITY | CD_FUNC_PARAMS, true);
				}

				fuzz_total_steps++;
				std::string ferr;
				if (!verify_all_analyses_on_module(freg, fm, ferr)) {
					fuzz_mismatches++;
					if (first_fuzz_failure.empty())
						first_fuzz_failure = "seed=" + std::to_string(seed) + " step=" + std::to_string(step) + ": " + ferr;
				}
			}
		}
		if (fuzz_mismatches > 0)
			log_error("phoenix_rev_audit fuzzer detected %llu mismatches (%s)!\n",
			          (unsigned long long)fuzz_mismatches, first_fuzz_failure.c_str());

		// REV-10: Shadow-analysis verification across real Yosys passes on active design
		uint64_t shadow_passes_run = 0;
		bool shadow_ok = true;
		std::string shadow_err;
		if (!shadow_script.empty()) {
			std::istringstream semi_ss(shadow_script);
			std::string single_cmd;
			while (std::getline(semi_ss, single_cmd, ';')) {
				std::istringstream tss(single_cmd);
				std::string cname;
				if (!(tss >> cname)) continue;
				PassEffectContract ec = lookup_pass_effect_contract(cname);
				for (auto *m : design->selected_modules()) {
					if (m->get_blackbox_attribute()) continue;
					shadow_passes_run++;
					if (!run_pass_with_effects_and_shadow(design, m, single_cmd, ec, true, shadow_err)) {
						shadow_ok = false;
						log_error("phoenix_rev_audit shadow mismatch after '%s': %s\n", single_cmd.c_str(), shadow_err.c_str());
					}
				}
			}
		} else {
			// Verify all active design modules right now
			for (auto *m : design->selected_modules()) {
				if (m->get_blackbox_attribute()) continue;
				if (!verify_all_analyses_on_module(reg, m, shadow_err)) {
					shadow_ok = false;
					log_error("phoenix_rev_audit active module verification failed: %s\n", shadow_err.c_str());
				}
			}
		}

		double wall_ms = rev_elapsed_ms(t0);
		bool overall_ok = selftest_ok && (fuzz_mismatches == 0) && shadow_ok;
		log("phoenix_rev_audit: PASS (selftest=%d fuzz_steps=%llu mismatches=%llu shadow_runs=%llu hits=%llu builds=%llu inv=%llu evict=%llu, %.2f ms)\n",
		    selftest_ok ? 1 : 0, (unsigned long long)fuzz_total_steps, (unsigned long long)fuzz_mismatches,
		    (unsigned long long)shadow_passes_run, (unsigned long long)reg.hits, (unsigned long long)reg.builds,
		    (unsigned long long)reg.invalidations, (unsigned long long)reg.evictions, wall_ms);

		if (!json_out.empty()) {
			std::ofstream ofs(json_out);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.rev.audit_report.v1\",\n"
			    << "  \"passed\": " << (overall_ok ? "true" : "false") << ",\n"
			    << "  \"selftest_passed\": " << (selftest_ok ? "true" : "false") << ",\n"
			    << "  \"union_find_split_regression_caught\": " << (uf_split_caught ? "true" : "false") << ",\n"
			    << "  \"rename_invariance_preserved_cache_hit\": " << (rename_invariance_ok ? "true" : "false") << ",\n"
			    << "  \"exception_blackout_rollback_verified\": " << (exception_blackout_ok ? "true" : "false") << ",\n"
			    << "  \"generation_delete_recreate_verified\": " << (generation_recreate_ok ? "true" : "false") << ",\n"
			    << "  \"lru_budget_eviction_verified\": " << (budget_eviction_ok ? "true" : "false") << ",\n"
			    << "  \"fuzz_seeds\": " << fuzz_seeds << ",\n"
			    << "  \"fuzz_total_steps\": " << fuzz_total_steps << ",\n"
			    << "  \"fuzz_mismatches\": " << fuzz_mismatches << ",\n"
			    << "  \"shadow_passes_verified\": " << shadow_passes_run << ",\n"
			    << "  \"registry_hits\": " << reg.hits << ",\n"
			    << "  \"registry_builds\": " << reg.builds << ",\n"
			    << "  \"registry_invalidations\": " << reg.invalidations << ",\n"
			    << "  \"registry_evictions\": " << reg.evictions << ",\n"
			    << "  \"cached_bytes\": " << reg.current_cached_bytes << ",\n"
			    << "  \"wall_ms\": " << wall_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixRevAuditPass;

// ============================================================================
// Pass 2: `phoenix_dirty_opt` (OPT-01..12 Pass-Effects Validator, Dirty-Module Queue & Bounded Cone Worklist)
// ============================================================================
struct PhoenixDirtyOptPass : public Pass {
	PhoenixDirtyOptPass() : Pass("phoenix_dirty_opt", "Pass-effects shadow validator, dirty-module fixed-point queue & bounded cone worklist (M2 OPT-01..12)") {}

	void help() override {
		log("\n");
		log("    phoenix_dirty_opt [-max_iters <N>] [-worklist_budget <K>] [-shadow_verify]\n");
		log("                      [-selftest_misdeclare] [-stats_json <out.json>]\n");
		log("\n");
		log("Executes iterative fixed-point optimization (`opt_expr`, `opt_merge`, `opt_muxtree`,\n");
		log("`opt_dff`, `opt_clean`, plus bounded within-module gate cone worklist) using a\n");
		log("dirty-module workqueue so converged modules are skipped on subsequent outer rounds\n");
		log("while preserving deterministic fixed-point semantics and audited pass-preservation metadata.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		int max_iters = 8;
		size_t worklist_budget = 100000;
		bool shadow_verify = false;
		bool selftest_misdeclare = false;
		std::string stats_json;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-max_iters" && argidx + 1 < args.size()) {
				max_iters = std::max(1, std::atoi(args[++argidx].c_str()));
			} else if (args[argidx] == "-worklist_budget" && argidx + 1 < args.size()) {
				worklist_budget = static_cast<size_t>(std::strtoull(args[++argidx].c_str(), nullptr, 10));
			} else if (args[argidx] == "-shadow_verify") {
				shadow_verify = true;
			} else if (args[argidx] == "-selftest_misdeclare") {
				selftest_misdeclare = true;
			} else if (args[argidx] == "-stats_json" && argidx + 1 < args.size()) {
				stats_json = strip_q(args[++argidx]);
			} else {
				break;
			}
		}
		extra_args(args, argidx, design, false);

		auto t0 = std::chrono::steady_clock::now();
		bool misdeclare_detected = false;

		if (selftest_misdeclare) {
			// OPT-03: Deliberately misdeclare `setattr` as CD_NAMES-only (omitting its unmonitored
			// `Wire::attributes` direct write `CD_ATTRS` and falsely claiming it preserves
			// `StructFpSnapshot`), and verify the shadow validator catches the stale cache!
			RTLIL::Design d_mis;
			ScopedDesignRegistryCleanup d_mis_guard(&d_mis);
			std::istringstream v_ss(
				"module mis_m(input a, output y);\n"
				"  assign y = ~a;\n"
				"endmodule\n"
			);
			Frontend::frontend_call(&d_mis, &v_ss, "mis.v", "verilog");
			Pass::call(&d_mis, "hierarchy -check -top mis_m; proc -noopt");
			RTLIL::Module *mm = d_mis.module(d_mis.twines().add("\\mis_m"));
			PassEffectContract false_contract{"setattr_misdeclared", true, CD_NAMES, CD_NAMES, "DELIBERATELY_FALSE_PRESERVATION"};
			std::string det_err;
			bool ok = run_pass_with_effects_and_shadow(&d_mis, mm, "setattr -set keep 1 w:a", false_contract, true, det_err);
			misdeclare_detected = (!ok && !det_err.empty());
			if (!misdeclare_detected)
				log_error("phoenix_dirty_opt -selftest_misdeclare FAILED to detect false preservation annotation!\n");
			log("phoenix_dirty_opt: MISDECLARE SELFTEST PASS (caught '%s').\n", det_err.c_str());
		}

		auto &reg = get_rev_registry(design);
		uint64_t builds_start = reg.builds;
		uint64_t hits_start = reg.hits;

		std::vector<RTLIL::Module*> mods;
		for (auto *m : design->selected_modules()) {
			if (!m->get_blackbox_attribute())
				mods.push_back(m);
		}
		std::sort(mods.begin(), mods.end(), [](const RTLIL::Module *a, const RTLIL::Module *b) {
			return a->name.str() < b->name.str();
		});

		std::set<RTLIL::IdString> dirty;
		for (auto *m : mods)
			dirty.insert(m->name);

		uint64_t dirty_module_visits = 0;
		uint64_t naive_whole_design_visits = 0;
		uint64_t total_worklist_pops = 0;
		uint64_t total_worklist_simplified = 0;
		uint64_t total_worklist_dead_pruned = 0;
		uint64_t total_full_cell_scans_avoided = 0;
		int rounds_executed = 0;

		const std::vector<std::string> opt_pipeline = {"opt_expr", "opt_merge", "opt_muxtree", "opt_dff", "opt_clean"};

		while (!dirty.empty() && rounds_executed < max_iters) {
			rounds_executed++;
			naive_whole_design_visits += mods.size();
			std::set<RTLIL::IdString> next_dirty;

			for (auto *m : mods) {
				if (!dirty.count(m->name))
					continue;
				dirty_module_visits++;

				std::string fp_before = build_fresh_struct_fp(m).digest;
				size_t cells_before = m->cells_.size();
				size_t wires_before = m->wires_.size();

				// 1. Bounded within-module cone worklist first (OPT-09)
				auto wl_st = run_bounded_cone_worklist(m, worklist_budget);
				total_worklist_pops += wl_st.worklist_pops;
				total_worklist_simplified += wl_st.simplified_cells;
				total_worklist_dead_pruned += wl_st.dead_cells_pruned;
				if (wl_st.total_module_cells > wl_st.worklist_pops)
					total_full_cell_scans_avoided += (wl_st.total_module_cells - wl_st.worklist_pops);
				if (wl_st.simplified_cells > 0 || wl_st.dead_cells_pruned > 0)
					reg.record_mutation(m, CD_CONNECTIVITY | CD_FUNC_PARAMS, true);

				// 2. Audited optimization passes with pre/post MutationScope & optional shadow checks
				for (const auto &pcmd : opt_pipeline) {
					PassEffectContract ec = lookup_pass_effect_contract(pcmd);
					std::string serr;
					if (!run_pass_with_effects_and_shadow(design, m, pcmd, ec, shadow_verify, serr))
						log_error("phoenix_dirty_opt shadow verification failed on %s after %s: %s\n",
						          m->name.str().c_str(), pcmd.c_str(), serr.c_str());
				}

				std::string fp_after = reg.get_struct_fp(m).digest;
				if (fp_after != fp_before || m->cells_.size() != cells_before || m->wires_.size() != wires_before) {
					next_dirty.insert(m->name);
				}
			}
			dirty = std::move(next_dirty);
		}

		bool terminated_fixed_point = dirty.empty();
		uint64_t avoided_module_visits = (naive_whole_design_visits >= dirty_module_visits)
			? (naive_whole_design_visits - dirty_module_visits)
			: 0;
		uint64_t analysis_rebuilds = reg.builds - builds_start;
		uint64_t analysis_hits = reg.hits - hits_start;
		double wall_ms = rev_elapsed_ms(t0);

		log("phoenix_dirty_opt: rounds=%d fixed_point=%d visits=%llu/%llu (avoided=%llu) wl_pops=%llu simplified=%llu dead_pruned=%llu (%.2f ms)\n",
		    rounds_executed, terminated_fixed_point ? 1 : 0,
		    (unsigned long long)dirty_module_visits, (unsigned long long)naive_whole_design_visits,
		    (unsigned long long)avoided_module_visits, (unsigned long long)total_worklist_pops,
		    (unsigned long long)total_worklist_simplified, (unsigned long long)total_worklist_dead_pruned,
		    wall_ms);

		if (!stats_json.empty()) {
			std::ofstream ofs(stats_json);
			ofs << "{\n"
			    << "  \"schema\": \"phoenix.opt.dirty_queue_stats.v1\",\n"
			    << "  \"modules_selected\": " << mods.size() << ",\n"
			    << "  \"rounds_executed\": " << rounds_executed << ",\n"
			    << "  \"terminated_at_fixed_point\": " << (terminated_fixed_point ? "true" : "false") << ",\n"
			    << "  \"dirty_module_visits\": " << dirty_module_visits << ",\n"
			    << "  \"naive_whole_design_visits\": " << naive_whole_design_visits << ",\n"
			    << "  \"avoided_module_visits\": " << avoided_module_visits << ",\n"
			    << "  \"worklist_pops\": " << total_worklist_pops << ",\n"
			    << "  \"worklist_simplified_cells\": " << total_worklist_simplified << ",\n"
			    << "  \"worklist_dead_cells_pruned\": " << total_worklist_dead_pruned << ",\n"
			    << "  \"cell_scans_avoided\": " << total_full_cell_scans_avoided << ",\n"
			    << "  \"analysis_hits\": " << analysis_hits << ",\n"
			    << "  \"analysis_rebuilds\": " << analysis_rebuilds << ",\n"
			    << "  \"misdeclare_selftest_detected\": " << (misdeclare_detected ? "true" : "false") << ",\n"
			    << "  \"shadow_verify_enabled\": " << (shadow_verify ? "true" : "false") << ",\n"
			    << "  \"wall_ms\": " << wall_ms << "\n"
			    << "}\n";
		}
	}
} PhoenixDirtyOptPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
