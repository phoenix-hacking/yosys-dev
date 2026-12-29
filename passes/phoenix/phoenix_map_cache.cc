/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Solver Y3 (M1 CAS-01..12 & MAP-01..12 Hardened):
 *    Content-Addressed Persistent RTLIL Mapping Cache (`phoenix_map_cache`)
 *    & Hierarchical Leaf-to-Root Synthesis Engine (`phoenix_hier_synth`)
 *
 *  Implements:
 *    - CAS-01..03: FIPS 180-4 SHA-256, CanonicalKeyEncoder (length-delimited big-endian
 *                  field tags + domain/schema version separation `phoenix.cas.manifest.v1`),
 *                  producer binary SHA-256, mapper executable SHA-256, timestamp-invariant
 *                  content digests.
 *    - CAS-04..06: Strict manifest schema/field/version validation, explicit miss/reject/bypass
 *                  reason codes, RTLIL pre-parse & boundary-correspondence validation before
 *                  design mutation, safe path handling (`..` traversal, symlink `O_NOFOLLOW`/
 *                  `lstat`, UID ownership & world-writable directory rejection).
 *    - CAS-07..09: Per-key `flock` lockfile with stale-PID recovery + post-lock second lookup,
 *                  unique `.tmp.<pid>.<nonce>` writes + `fsync` + atomic `rename()` publication
 *                  (content first, manifest last), fault-injection modes, read-only fallback.
 *    - CAS-10..12: Opt-in `-cache_mode <readwrite|readonly|off>` / `-disable_cache` with
 *                  `cache_fs_inspections == 0` proof, fine-grained hash/lookup/load/mapper/store/gc
 *                  timers, and active-lock-safe LRU quota garbage collection.
 *    - MAP-01..12: Multi-backend isolated mapping (`abc`, `cut_map`, `abc_new` with scratchpad
 *                  isolation), full effective job descriptor, deterministic mapper-skip counter
 *                  (`mapper_executions` / `-assert_zero_mapper_execs`), declared-deterministic
 *                  ABC script gate (`BYPASS_UNDECLARED_SCRIPT_SIDE_EFFECT`), and machine-readable
 *                  `yosys-asic-change-v1` incremental change manifest emission.
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/attributes/import_export.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace fs = std::filesystem;

namespace {

constexpr const char *kCasKeyDomain = "phoenix.cas.key.v1";
constexpr const char *kCasManifestSchema = "phoenix.cas.manifest.v1";
constexpr const char *kMapStageAbi = "phoenix.map_stage.abi.v1";

double elapsed_ms_since(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string default_cache_dir() {
	const char *env = std::getenv("PHOENIX_YOSYS_CACHE_DIR");
	if (env && env[0] != '\0') return std::string(env);
	return "/tmp/phoenix-yosys-map-cache";
}

uint64_t next_temp_nonce() {
	static std::atomic<uint64_t> ctr{1};
	return ctr.fetch_add(1, std::memory_order_relaxed);
}

std::string unescape_rtlil_id(const std::string &id) {
	if (!id.empty() && id[0] == '\\') return id.substr(1);
	return id;
}

bool is_hex64(const std::string &s) {
	if (s.size() != 64) return false;
	for (unsigned char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return false;
	}
	return true;
}

enum class CacheMode { ReadWrite, ReadOnly, Off };

struct MapCacheConfig {
	std::vector<std::string> liberty_paths;
	std::string liberty_combined_sha;
	std::vector<std::string> liberty_shas;
	std::vector<std::string> dont_use_sorted;
	double delay_ps = 0.0;
	double load_ff = 0.0;
	std::string driver_cell;
	std::string constr_path;
	std::string constr_sha;
	std::string sdc_path;
	std::string sdc_sha;
	std::string mapper_backend = "abc"; // abc | cut_map | abc_new
	std::string abc_exe;
	std::string mapper_exe_sha;
	std::string abc_script_arg;
	std::string abc_script_resolved;
	std::string abc_script_sha;
	bool script_has_undeclared_side_effects = false;
	bool run_egraph = false;
	CacheMode cache_mode = CacheMode::ReadWrite;
	std::string cache_dir;
	uint64_t max_cache_bytes = 0;
	uint64_t max_cache_entries = 0;
	int stale_lock_ms = 5000;
	int hold_lock_ms = 0;
	bool assert_zero_mapper_execs = false;
	std::string fault_inject = "none";
	std::string stats_json;
	std::string change_manifest_json;
	std::string prev_state_json;
};

// MAP-08: Allow only declared deterministic optimization/mapping ABC commands for caching.
// Reject external file reads/writes, shell escapes, source commands, or env expansions.
bool check_script_has_side_effects(const std::string &script_txt) {
	if (script_txt.empty()) return false;
	std::string low;
	low.reserve(script_txt.size());
	for (unsigned char c : script_txt)
		low.push_back(static_cast<char>(std::tolower(c)));

	if (low.find('!') != std::string::npos || low.find('$') != std::string::npos)
		return true;

	// Tokenize on ';' and whitespace
	std::string norm = low;
	for (char &c : norm) {
		if (c == ';' || c == '\n' || c == '\r' || c == '\t') c = ' ';
	}
	std::istringstream iss(norm);
	std::string tok;
	while (iss >> tok) {
		if (!tok.empty() && tok[0] == '+') tok.erase(0, 1);
		if (tok == "source" || tok == "read" || tok == "read_lib" || tok == "read_liberty" ||
		    tok == "read_blif" || tok == "read_verilog" || tok == "read_aiger" ||
		    tok == "write" || tok == "write_blif" || tok == "write_verilog" ||
		    tok == "write_aiger" || tok == "load_plugin") {
			return true;
		}
	}
	return false;
}

// CAS-06: Validate cache directory path for traversal, symlinks, UID ownership, and permissions.
bool validate_safe_cache_dir(const std::string &raw_dir,
                             bool create_if_missing,
                             bool read_only,
                             uint64_t &fs_inspections,
                             std::string &reason_out) {
	if (raw_dir.empty() || raw_dir.find('\0') != std::string::npos) {
		reason_out = "REJECT_PATH_UNSAFE";
		return false;
	}
	fs::path p(raw_dir);
	for (const auto &part : p) {
		if (part == "..") {
			reason_out = "REJECT_PATH_TRAVERSAL";
			return false;
		}
	}

#ifndef _WIN32
	// Check every existing ancestor prefix for symlinks
	fs::path accum;
	if (p.is_absolute()) accum = "/";
	for (const auto &part : p) {
		if (part == "/" || part.empty()) continue;
		accum /= part;
		struct stat st{};
		++fs_inspections;
		if (::lstat(accum.c_str(), &st) == 0) {
			if (S_ISLNK(st.st_mode)) {
				reason_out = "REJECT_SYMLINK_UNTRUSTED";
				return false;
			}
		}
	}

	struct stat dir_st{};
	++fs_inspections;
	if (::lstat(raw_dir.c_str(), &dir_st) != 0) {
		if (read_only || !create_if_missing) {
			reason_out = "MISS_CACHE_DIR_ABSENT";
			return false;
		}
		std::error_code ec;
		++fs_inspections;
		fs::create_directories(p, ec);
		if (ec) {
			reason_out = "REJECT_CACHE_DIR_CREATE_FAILED";
			return false;
		}
		::chmod(raw_dir.c_str(), 0700);
		++fs_inspections;
		if (::lstat(raw_dir.c_str(), &dir_st) != 0) {
			reason_out = "REJECT_CACHE_DIR_STAT_FAILED";
			return false;
		}
	}
	if (S_ISLNK(dir_st.st_mode)) {
		reason_out = "REJECT_SYMLINK_UNTRUSTED";
		return false;
	}
	if (!S_ISDIR(dir_st.st_mode)) {
		reason_out = "REJECT_PATH_NOT_DIRECTORY";
		return false;
	}
	if (dir_st.st_uid != ::geteuid()) {
		reason_out = "REJECT_UNTRUSTED_OWNER";
		return false;
	}
	if ((dir_st.st_mode & S_IWOTH) != 0) {
		reason_out = "REJECT_WORLD_WRITABLE";
		return false;
	}
#else
	std::error_code ec;
	++fs_inspections;
	if (!fs::exists(p, ec)) {
		if (read_only || !create_if_missing) {
			reason_out = "MISS_CACHE_DIR_ABSENT";
			return false;
		}
		fs::create_directories(p, ec);
		if (ec) {
			reason_out = "REJECT_CACHE_DIR_CREATE_FAILED";
			return false;
		}
	}
#endif
	return true;
}

bool is_regular_nonsymlink_file(const fs::path &p, uint64_t &fs_inspections, uint64_t *size_out = nullptr) {
	++fs_inspections;
#ifndef _WIN32
	struct stat st{};
	if (::lstat(p.c_str(), &st) != 0) return false;
	if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) return false;
	if (st.st_uid != ::geteuid()) return false;
	if (size_out) *size_out = static_cast<uint64_t>(st.st_size);
	return true;
#else
	std::error_code ec;
	if (fs::is_symlink(p, ec) || !fs::is_regular_file(p, ec)) return false;
	if (size_out) *size_out = static_cast<uint64_t>(fs::file_size(p, ec));
	return !ec;
#endif
}

// CAS-07: Per-key POSIX flock with stale-PID break & RAII unlock
class ScopedKeyLock {
public:
	ScopedKeyLock() = default;
	ScopedKeyLock(const ScopedKeyLock &) = delete;
	ScopedKeyLock &operator=(const ScopedKeyLock &) = delete;

	bool acquire(const fs::path &lock_path, int stale_timeout_ms, uint64_t &fs_inspections, std::string &err_reason) {
#ifndef _WIN32
		++fs_inspections;
		fd_ = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd_ < 0) {
			if (errno == ELOOP) {
				err_reason = "REJECT_SYMLINK_UNTRUSTED";
				return false;
			}
			err_reason = "LOCK_UNAVAILABLE_READONLY";
			return false;
		}
		auto t0 = std::chrono::steady_clock::now();
		while (true) {
			if (::flock(fd_, LOCK_EX | LOCK_NB) == 0) {
				locked_ = true;
				break;
			}
			if (errno != EWOULDBLOCK && errno != EAGAIN) {
				err_reason = "LOCK_FLOCK_ERROR";
				::close(fd_);
				fd_ = -1;
				return false;
			}
			if (elapsed_ms_since(t0) >= static_cast<double>(stale_timeout_ms)) {
				// Check whether lock holder PID is dead (stale lockfile left on unusual FS)
				char pid_buf[64] = {0};
				::lseek(fd_, 0, SEEK_SET);
				ssize_t rn = ::read(fd_, pid_buf, sizeof(pid_buf) - 1);
				int holder_pid = (rn > 0) ? std::atoi(pid_buf) : 0;
				if (holder_pid > 0 && ::kill(holder_pid, 0) != 0 && errno == ESRCH) {
					std::error_code ec;
					fs::remove(lock_path, ec);
					::close(fd_);
					++fs_inspections;
					fd_ = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
					if (fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) == 0) {
						locked_ = true;
						stale_recovered_ = true;
						break;
					}
				}
				err_reason = "LOCK_TIMEOUT";
				if (fd_ >= 0) ::close(fd_);
				fd_ = -1;
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		if (locked_ && fd_ >= 0) {
			std::string ptxt = std::to_string(static_cast<int>(::getpid())) + "\n";
			if (::ftruncate(fd_, 0) == 0) {
				::lseek(fd_, 0, SEEK_SET);
				ssize_t wn = ::write(fd_, ptxt.data(), ptxt.size());
				(void)wn;
			}
		}
		return locked_;
#else
		(void)lock_path;
		(void)stale_timeout_ms;
		(void)fs_inspections;
		(void)err_reason;
		locked_ = true;
		return true;
#endif
	}

	bool is_locked() const { return locked_; }
	bool stale_recovered() const { return stale_recovered_; }

	void release() {
#ifndef _WIN32
		if (fd_ >= 0) {
			if (locked_) ::flock(fd_, LOCK_UN);
			::close(fd_);
			fd_ = -1;
		}
#endif
		locked_ = false;
	}

	~ScopedKeyLock() { release(); }

private:
#ifndef _WIN32
	int fd_ = -1;
#endif
	bool locked_ = false;
	bool stale_recovered_ = false;
};

bool atomic_write_bytes(const fs::path &dst, const std::string &content, uint64_t &fs_inspections) {
	std::error_code ec;
	fs::path tmp = dst;
	tmp += stringf(".tmp.%d.%llu", static_cast<int>(getpid()),
	               static_cast<unsigned long long>(next_temp_nonce()));
	++fs_inspections;
#ifndef _WIN32
	int fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) return false;
	size_t off = 0;
	while (off < content.size()) {
		ssize_t wn = ::write(fd, content.data() + off, content.size() - off);
		if (wn <= 0) {
			::close(fd);
			fs::remove(tmp, ec);
			return false;
		}
		off += static_cast<size_t>(wn);
	}
	::fsync(fd);
	::close(fd);
#else
	{
		std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
		if (!ofs) return false;
		ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
		ofs.flush();
		if (!ofs) {
			fs::remove(tmp, ec);
			return false;
		}
	}
#endif
	++fs_inspections;
	fs::rename(tmp, dst, ec);
	if (ec) {
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

// Strict flat JSON object parser for `phoenix.cas.manifest.v1` (CAS-04)
bool parse_flat_manifest_json(const std::string &txt, dict<std::string, std::string> &out) {
	out.clear();
	size_t i = 0, n = txt.size();
	auto skip_ws = [&]() {
		while (i < n && std::isspace(static_cast<unsigned char>(txt[i]))) ++i;
	};
	auto parse_str = [&](std::string &s) -> bool {
		if (i >= n || txt[i] != '"') return false;
		++i;
		s.clear();
		while (i < n) {
			char c = txt[i++];
			if (c == '"') return true;
			if (c == '\\') {
				if (i >= n) return false;
				char esc = txt[i++];
				switch (esc) {
					case '"': s.push_back('"'); break;
					case '\\': s.push_back('\\'); break;
					case '/': s.push_back('/'); break;
					case 'b': s.push_back('\b'); break;
					case 'f': s.push_back('\f'); break;
					case 'n': s.push_back('\n'); break;
					case 'r': s.push_back('\r'); break;
					case 't': s.push_back('\t'); break;
					default: return false;
				}
			} else if (static_cast<unsigned char>(c) < 0x20) {
				return false;
			} else {
				s.push_back(c);
			}
		}
		return false;
	};

	skip_ws();
	if (i >= n || txt[i] != '{') return false;
	++i;
	skip_ws();
	if (i < n && txt[i] == '}') {
		++i;
		skip_ws();
		return i == n;
	}
	while (i < n) {
		skip_ws();
		std::string key;
		if (!parse_str(key)) return false;
		skip_ws();
		if (i >= n || txt[i] != ':') return false;
		++i;
		skip_ws();
		if (i >= n) return false;
		std::string val;
		if (txt[i] == '"') {
			if (!parse_str(val)) return false;
		} else {
			size_t start = i;
			while (i < n && txt[i] != ',' && txt[i] != '}' && !std::isspace(static_cast<unsigned char>(txt[i])))
				++i;
			if (i == start) return false;
			val = txt.substr(start, i - start);
			// Verify valid JSON primitive (number or boolean or null)
			if (val != "true" && val != "false" && val != "null") {
				char *endp = nullptr;
				errno = 0;
				(void)std::strtod(val.c_str(), &endp);
				if (errno != 0 || !endp || *endp != '\0') return false;
				if (val.find("NaN") != std::string::npos || val.find("nan") != std::string::npos ||
				    val.find("Inf") != std::string::npos || val.find("inf") != std::string::npos)
					return false;
			}
		}
		if (out.count(key)) return false; // duplicate key
		out[key] = val;
		skip_ws();
		if (i < n && txt[i] == ',') {
			++i;
			continue;
		}
		if (i < n && txt[i] == '}') {
			++i;
			skip_ws();
			return i == n;
		}
		return false;
	}
	return false;
}

const pool<std::string> &allowed_manifest_v1_fields() {
	static const pool<std::string> fields = {
		"schema",
		"key",
		"module",
		"producer_version",
		"producer_exe_sha256",
		"mapper_backend",
		"mapper_exe_sha256",
		"liberty_sha256",
		"script_sha256",
		"constraints_sha256",
		"correspondence_sha256",
		"network_sha256",
		"il_sha256",
		"il_bytes",
		"cells",
		"cells_after",
		"ports_count",
		"cold_ms",
	};
	return fields;
}

// Pre-validate RTLIL syntax structure before invoking `read_rtlil` so tampered/corrupted `.il`
// files never trigger fatal `log_error` (`_Exit(1)`) inside Yosys's lexer/parser (CAS-05 / MAP-09).
bool prevalidate_rtlil_file(const fs::path &il_path, std::string &err_reason) {
	std::ifstream ifs(il_path, std::ios::binary);
	if (!ifs) {
		err_reason = "REJECT_MISSING_ARTIFACT";
		return false;
	}
	std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
	if (content.empty() || content.find('\0') != std::string::npos) {
		err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
		return false;
	}

	static const std::set<std::string> valid_kw = {
		"autoidx", "attribute", "metadata", "twines", "srcs", "root", "suffix", "set",
		"module", "parameter", "signed", "real", "unsized",
		"wire", "memory", "cell", "connect", "process", "assign",
		"switch", "case", "sync", "update", "memrd", "memwr", "end"
	};

	std::istringstream iss(content);
	std::string line;
	int block_depth = 0;
	int module_count = 0;
	bool in_metadata = false;
	while (std::getline(iss, line)) {
		size_t p = 0;
		while (p < line.size() && std::isspace(static_cast<unsigned char>(line[p]))) ++p;
		if (p >= line.size() || line[p] == '#') continue;
		size_t e = p;
		while (e < line.size() && !std::isspace(static_cast<unsigned char>(line[e]))) ++e;
		std::string kw = line.substr(p, e - p);
		if (!valid_kw.count(kw)) {
			err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
			return false;
		}
		if (kw == "metadata") {
			if (block_depth != 0 || in_metadata) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			in_metadata = true;
			++block_depth;
		} else if (kw == "twines" || kw == "srcs") {
			if (!in_metadata || block_depth != 1) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			++block_depth;
		} else if (kw == "root" || kw == "suffix" || kw == "set") {
			if (!in_metadata || block_depth != 2) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
		} else if (kw == "module") {
			if (block_depth != 0 || in_metadata) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			// Require valid RTLIL identifier or twine handle ($pub@N / \name / $name) after `module`
			while (e < line.size() && std::isspace(static_cast<unsigned char>(line[e]))) ++e;
			if (e >= line.size() || (line[e] != '\\' && line[e] != '$')) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			++block_depth;
			++module_count;
		} else if (kw == "cell" || kw == "process" || kw == "switch") {
			if (in_metadata || block_depth <= 0) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			++block_depth;
		} else if (kw == "end") {
			--block_depth;
			if (block_depth < 0) {
				err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
				return false;
			}
			if (block_depth == 0)
				in_metadata = false;
		} else if (in_metadata || (kw != "autoidx" && kw != "attribute" && block_depth == 0)) {
			err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
			return false;
		}
	}
	if (block_depth != 0 || in_metadata || module_count != 1) {
		err_reason = "REJECT_RTLIL_PARSE_OR_EMPTY";
		return false;
	}
	return true;
}

std::string compute_port_correspondence_string(RTLIL::Module *mod) {
	struct PortDesc {
		std::string name;
		int width;
		int start_offset;
		int upto;
		int in_flag;
		int out_flag;
		int port_id;
	};
	std::vector<PortDesc> ports;
	for (auto *w : mod->wires()) {
		if (w->port_input || w->port_output) {
			ports.push_back({
				w->name.str(),
				w->width,
				w->start_offset,
				int(w->upto),
				int(w->port_input),
				int(w->port_output),
				w->port_id,
			});
		}
	}
	std::sort(ports.begin(), ports.end(), [](const PortDesc &a, const PortDesc &b) {
		if (a.name != b.name) return a.name < b.name;
		return a.port_id < b.port_id;
	});
	std::ostringstream oss;
	for (const auto &p : ports) {
		oss << p.name << ":" << p.width << ":" << p.start_offset << ":" << p.upto
		    << ":" << p.in_flag << ":" << p.out_flag << ":" << p.port_id << ";";
	}
	return oss.str();
}

std::string compute_boxes_descriptor_sha(RTLIL::Design *design,
                                         RTLIL::Module *mod,
                                         const dict<RTLIL::IdString, std::string> *child_bounds) {
	std::vector<std::string> box_sigs;
	pool<RTLIL::IdString> referenced;
	for (auto *c : mod->cells())
		referenced.insert(c->type);

	for (auto *m : design->modules()) {
		if (m == mod || !referenced.count(m->name)) continue;
		std::string mname = m->name.str();
		std::string bnd;
		if (child_bounds && child_bounds->count(m->name))
			bnd = child_bounds->at(m->name);
		else
			bnd = sha256_hex(compute_port_correspondence_string(m));
		box_sigs.push_back(mname + "=" + bnd + ":bb=" + (m->get_blackbox_attribute() ? "1" : "0"));
	}
	std::sort(box_sigs.begin(), box_sigs.end());
	CanonicalKeyEncoder enc("phoenix.cas.boxes.v1", kCasManifestSchema);
	enc.add_list("boxes", box_sigs);
	return enc.digest_hex();
}

struct EffectiveJobDescriptor {
	std::string key;
	std::string producer_sha;
	std::string mapper_backend;
	std::string mapper_exe_sha;
	std::string module_name;
	std::string network_sha;
	std::string boxes_sha;
	std::string correspondence_str;
	std::string correspondence_sha;
	std::string liberty_sha;
	std::string script_sha;
	std::string constraints_sha;
	bool script_side_effect = false;
};

EffectiveJobDescriptor build_effective_job_descriptor(
    RTLIL::Design *design,
    RTLIL::Module *mod,
    const ModuleAnalysisSummary &sum,
    const MapCacheConfig &cfg,
    const dict<RTLIL::IdString, std::string> *child_bounds) {
	EffectiveJobDescriptor jd;
	jd.producer_sha = producer_binary_sha256();
	jd.mapper_backend = cfg.mapper_backend;
	jd.mapper_exe_sha = cfg.mapper_exe_sha;
	jd.module_name = mod->name.str();
	jd.network_sha = sum.sha256_digest;
	jd.boxes_sha = compute_boxes_descriptor_sha(design, mod, child_bounds);
	jd.correspondence_str = compute_port_correspondence_string(mod);
	jd.correspondence_sha = sha256_hex(jd.correspondence_str);
	jd.liberty_sha = cfg.liberty_combined_sha;

	// Module-level script override check (MAP-02 / MAP-07)
	std::string mod_script_override;
	if (RTLIL::IdString ms_id = mod->twines().find("\\phoenix_abc_script"); ms_id != RTLIL::IdString::Null) {
		if (auto attr = export_attribute(mod, ms_id))
			mod_script_override = attr->decode_string();
	}
	jd.script_side_effect = cfg.script_has_undeclared_side_effects ||
	                        check_script_has_side_effects(mod_script_override);

	CanonicalKeyEncoder script_enc("phoenix.cas.script.v1", kCasManifestSchema);
	script_enc.add_field("mapper", cfg.mapper_backend);
	script_enc.add_field("egraph", cfg.run_egraph ? "balanced" : "off");
	script_enc.add_field("global_script", cfg.abc_script_sha);
	script_enc.add_field("module_script_override", mod_script_override);
	jd.script_sha = script_enc.digest_hex();

	CanonicalKeyEncoder c_enc("phoenix.cas.constraints.v1", kCasManifestSchema);
	c_enc.add_field("delay_ps", stringf("%.4f", cfg.delay_ps));
	c_enc.add_field("load_ff", stringf("%.4f", cfg.load_ff));
	c_enc.add_field("driver_cell", cfg.driver_cell);
	c_enc.add_field("constr_file_sha", cfg.constr_sha);
	c_enc.add_field("sdc_file_sha", cfg.sdc_sha);
	c_enc.add_list("dont_use", cfg.dont_use_sorted);
	jd.constraints_sha = c_enc.digest_hex();

	// CAS-02 & MAP-03/04: Canonical length-delimited key over ALL consumed inputs
	CanonicalKeyEncoder kenc(kCasKeyDomain, kCasManifestSchema);
	kenc.add_field("stage_abi", kMapStageAbi);
	kenc.add_field("yosys_version", yosys_version_str);
	kenc.add_field("producer_exe_sha256", jd.producer_sha);
	kenc.add_field("mapper_backend", jd.mapper_backend);
	kenc.add_field("mapper_exe_sha256", jd.mapper_exe_sha);
	kenc.add_field("module_name", jd.module_name);
	kenc.add_field("network_sha256", jd.network_sha);
	kenc.add_field("boxes_sha256", jd.boxes_sha);
	kenc.add_field("correspondence_sha256", jd.correspondence_sha);
	kenc.add_list("liberty_sha256_list", cfg.liberty_shas);
	kenc.add_field("script_sha256", jd.script_sha);
	kenc.add_field("constraints_sha256", jd.constraints_sha);
	jd.key = kenc.digest_hex();
	return jd;
}

struct ModuleCellSummary {
	std::map<std::string, std::string> pub_cells; // pub_inst_name -> cell_type
	std::map<std::string, size_t> cell_type_hist;
	std::vector<std::string> ports;
};

ModuleCellSummary summarize_mapped_module(RTLIL::Module *mod) {
	ModuleCellSummary s;
	if (!mod) return s;
	for (auto *w : mod->wires()) {
		if (w->port_input || w->port_output) {
			std::string dir = (w->port_input && w->port_output) ? "inout" : (w->port_input ? "input" : "output");
			s.ports.push_back(unescape_rtlil_id(w->name.str()) + ":" + dir + ":" + std::to_string(w->width));
		}
	}
	std::sort(s.ports.begin(), s.ports.end());
	for (auto *c : mod->cells()) {
		std::string ct = unescape_rtlil_id(c->type.str());
		s.cell_type_hist[ct]++;
		if (c->name.ref().isPublic())
			s.pub_cells[unescape_rtlil_id(c->name.str())] = ct;
	}
	return s;
}

struct CacheOpResult {
	std::string module_name;
	std::string cache_key;
	bool hit = false;
	bool rejected = false;
	bool bypassed = false;
	bool mapper_executed = false;
	bool store_error = false;
	std::string reason = "MISS_NOT_FOUND";
	double elapsed_ms = 0.0;
	double hash_ms = 0.0;
	double lookup_ms = 0.0;
	double load_ms = 0.0;
	double mapper_ms = 0.0;
	double store_ms = 0.0;
	size_t cells_after = 0;
	size_t ports_count = 0;
	std::string network_sha256;
	std::string correspondence_sha256;
	std::string il_sha256;
	ModuleCellSummary cell_summary;
};

// Validate manifest + `.il` integrity AND load into isolated scratch design + verify boundary correspondence
// BEFORE touching active `design` (CAS-04, CAS-05, MAP-05, MAP-09).
bool try_lookup_and_load_cached_module(
    RTLIL::Design *design,
    RTLIL::Module *target_mod,
    const EffectiveJobDescriptor &jd,
    const fs::path &cache_dir,
    bool allow_evict,
    uint64_t &fs_inspections,
    double &lookup_ms_acc,
    double &load_ms_acc,
    std::string &il_sha_out,
    std::string &reason_out,
    bool &was_rejection) {
	auto t_lu = std::chrono::steady_clock::now();
	was_rejection = false;
	fs::path meta_path = cache_dir / (jd.key + ".meta.json");
	fs::path il_path = cache_dir / (jd.key + ".il");

	uint64_t meta_sz = 0;
	if (!is_regular_nonsymlink_file(meta_path, fs_inspections, &meta_sz)) {
		// Check if symlink was planted at meta_path
#ifndef _WIN32
		struct stat lst{};
		if (::lstat(meta_path.c_str(), &lst) == 0 && S_ISLNK(lst.st_mode)) {
			was_rejection = true;
			reason_out = "REJECT_SYMLINK_UNTRUSTED";
			lookup_ms_acc += elapsed_ms_since(t_lu);
			return false;
		}
#endif
		// If `.il` exists without `.meta.json` (e.g. crash mid-publish before manifest rename), it's a clean miss!
		reason_out = "MISS_NOT_FOUND";
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	auto evict_corrupt = [&]() {
		if (!allow_evict) return;
		std::error_code ec;
		++fs_inspections;
		fs::remove(meta_path, ec);
		++fs_inspections;
		fs::remove(il_path, ec);
	};

	if (meta_sz == 0 || meta_sz > (16ULL << 20)) {
		was_rejection = true;
		reason_out = "REJECT_MALFORMED_DESCRIPTOR";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	std::ifstream mfs(meta_path, std::ios::binary);
	std::string mtxt((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
	dict<std::string, std::string> kv;
	if (!parse_flat_manifest_json(mtxt, kv)) {
		was_rejection = true;
		reason_out = "REJECT_MALFORMED_JSON";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	const auto &allow = allowed_manifest_v1_fields();
	for (const auto &it : kv) {
		if (!allow.count(it.first)) {
			was_rejection = true;
			reason_out = "REJECT_UNKNOWN_FIELD";
			evict_corrupt();
			lookup_ms_acc += elapsed_ms_since(t_lu);
			return false;
		}
	}

	if (!kv.count("schema") || kv.at("schema") != kCasManifestSchema) {
		was_rejection = true;
		reason_out = "REJECT_SCHEMA_VERSION";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	if (!kv.count("key") || kv.at("key") != jd.key) {
		was_rejection = true;
		reason_out = "REJECT_KEY_MISMATCH";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	if (!kv.count("producer_exe_sha256") || kv.at("producer_exe_sha256") != jd.producer_sha) {
		was_rejection = true;
		reason_out = "REJECT_PRODUCER_MISMATCH";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	if (!kv.count("correspondence_sha256") || kv.at("correspondence_sha256") != jd.correspondence_sha) {
		was_rejection = true;
		reason_out = "REJECT_CORRESPONDENCE_MISMATCH";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	if (!kv.count("il_sha256") || !is_hex64(kv.at("il_sha256")) || !kv.count("il_bytes")) {
		was_rejection = true;
		reason_out = "REJECT_MALFORMED_DESCRIPTOR";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	char *endp = nullptr;
	unsigned long long exp_bytes = std::strtoull(kv.at("il_bytes").c_str(), &endp, 10);
	if (!endp || *endp != '\0' || exp_bytes == 0) {
		was_rejection = true;
		reason_out = "REJECT_MALFORMED_DESCRIPTOR";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	uint64_t act_bytes = 0;
	if (!is_regular_nonsymlink_file(il_path, fs_inspections, &act_bytes)) {
		was_rejection = true;
		reason_out = "REJECT_MISSING_ARTIFACT";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	if (act_bytes != static_cast<uint64_t>(exp_bytes)) {
		was_rejection = true;
		reason_out = "REJECT_SIZE_MISMATCH";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	++fs_inspections;
	std::string act_sha = sha256_file_hex(il_path.string());
	if (act_sha != kv.at("il_sha256")) {
		log_warning("phoenix_map_cache [%s]: SHA-256 mismatch for %.16s; evicting corrupted entry\n",
		            jd.module_name.c_str(), jd.key.c_str());
		was_rejection = true;
		reason_out = "REJECT_CONTENT_SHA256_MISMATCH";
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}

	if (!prevalidate_rtlil_file(il_path, reason_out)) {
		was_rejection = true;
		evict_corrupt();
		lookup_ms_acc += elapsed_ms_since(t_lu);
		return false;
	}
	lookup_ms_acc += elapsed_ms_since(t_lu);

	// Load into isolated scratch design & verify exact port correspondence BEFORE mutating active design
	auto t_ld = std::chrono::steady_clock::now();
	RTLIL::Design scratch;
	Pass::call(&scratch, std::vector<std::string>{"read_rtlil", il_path.string()});
	RTLIL::IdString s_mname = scratch.twines().find(jd.module_name);
	RTLIL::Module *cached_mod = s_mname.empty() ? nullptr : scratch.module(s_mname);
	if (!cached_mod || scratch.modules_.size() != 1) {
		was_rejection = true;
		reason_out = "REJECT_CORRESPONDENCE_MISMATCH";
		evict_corrupt();
		load_ms_acc += elapsed_ms_since(t_ld);
		return false;
	}
	std::string loaded_corr = compute_port_correspondence_string(cached_mod);
	if (loaded_corr != jd.correspondence_str) {
		was_rejection = true;
		reason_out = "REJECT_CORRESPONDENCE_MISMATCH";
		evict_corrupt();
		load_ms_acc += elapsed_ms_since(t_ld);
		return false;
	}

	// Validated! Now atomically replace target_mod in active design
	RTLIL::IdString mname = target_mod->name;
	design->remove(target_mod);
	RTLIL::Module *new_mod = design->addModule(mname);
	cached_mod->cloneInto(new_mod);
	auto &mon = get_or_install_monitor(design);
	mon.attached_modules.insert(new_mod);
	new_mod->monitors.insert(&mon);
	mon.bump_module(new_mod);

	il_sha_out = act_sha;
	reason_out = "HIT_VALID";
	load_ms_acc += elapsed_ms_since(t_ld);
	return true;
}

struct QuotaGcStats {
	uint64_t storage_bytes = 0;
	uint64_t storage_entries = 0;
	uint64_t evicted_entries = 0;
	uint64_t orphan_tmps_cleaned = 0;
};

// CAS-11: Safe LRU quota enforcement & orphan temp cleanup that skips actively flock-held entries
QuotaGcStats enforce_cache_quotas(const fs::path &cache_dir,
                                  uint64_t max_bytes,
                                  uint64_t max_entries,
                                  uint64_t &fs_inspections) {
	QuotaGcStats st;
	std::error_code ec;
	++fs_inspections;
	if (!fs::is_directory(cache_dir, ec)) return st;

	struct EntryRec {
		std::string key;
		fs::path il_p;
		fs::path meta_p;
		fs::path lock_p;
		uint64_t total_bytes = 0;
		fs::file_time_type mtime{};
	};
	std::vector<EntryRec> entries;
	auto now_ft = fs::file_time_type::clock::now();

	for (const auto &ent : fs::directory_iterator(cache_dir, ec)) {
		++fs_inspections;
		std::string fname = ent.path().filename().string();
		if (fname.find(".tmp.") != std::string::npos) {
			auto mt = fs::last_write_time(ent.path(), ec);
			if (!ec && (now_ft - mt) > std::chrono::seconds(60)) {
				fs::remove(ent.path(), ec);
				if (!ec) ++st.orphan_tmps_cleaned;
			}
			continue;
		}
		if (fname.size() > 10 && fname.substr(fname.size() - 10) == ".meta.json") {
			std::string key = fname.substr(0, fname.size() - 10);
			fs::path il_p = cache_dir / (key + ".il");
			uint64_t m_sz = 0, i_sz = 0;
			if (!is_regular_nonsymlink_file(ent.path(), fs_inspections, &m_sz)) continue;
			(void)is_regular_nonsymlink_file(il_p, fs_inspections, &i_sz);
			auto mt = fs::last_write_time(ent.path(), ec);
			entries.push_back({key, il_p, ent.path(), cache_dir / (key + ".lock"), m_sz + i_sz, mt});
			st.storage_bytes += (m_sz + i_sz);
			st.storage_entries++;
		}
	}

	if ((max_bytes == 0 || st.storage_bytes <= max_bytes) &&
	    (max_entries == 0 || st.storage_entries <= max_entries)) {
		return st;
	}

	std::sort(entries.begin(), entries.end(), [](const EntryRec &a, const EntryRec &b) {
		if (a.mtime != b.mtime) return a.mtime < b.mtime;
		return a.key < b.key;
	});

	for (const auto &e : entries) {
		bool over_bytes = (max_bytes > 0 && st.storage_bytes > max_bytes);
		bool over_count = (max_entries > 0 && st.storage_entries > max_entries);
		if (!over_bytes && !over_count) break;

#ifndef _WIN32
		// Non-blocking flock test: NEVER evict an actively locked key (CAS-11)!
		int lfd = ::open(e.lock_p.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (lfd < 0) continue;
		if (::flock(lfd, LOCK_EX | LOCK_NB) != 0) {
			::close(lfd);
			continue; // Active reader/writer owns this entry!
		}
#endif
		fs::remove(e.meta_p, ec);
		fs::remove(e.il_p, ec);
		++fs_inspections;
		if (st.storage_bytes >= e.total_bytes) st.storage_bytes -= e.total_bytes;
		else st.storage_bytes = 0;
		if (st.storage_entries > 0) --st.storage_entries;
		++st.evicted_entries;
#ifndef _WIN32
		::flock(lfd, LOCK_UN);
		::close(lfd);
		fs::remove(e.lock_p, ec);
#endif
	}
	return st;
}

CacheOpResult map_single_module_cached(
    RTLIL::Design *design,
    RTLIL::Module *mod,
    const MapCacheConfig &cfg,
    bool cache_dir_valid,
    const std::string &cache_dir_err_reason,
    uint64_t &fs_inspections,
    const dict<RTLIL::IdString, std::string> *child_bounds) {
	auto t0 = std::chrono::steady_clock::now();
	auto &mon = get_or_install_monitor(design);
	auto &tel = get_telemetry(design);

	CacheOpResult res;
	res.module_name = mod->name.str();

	// 1. Fingerprint / Effective Job Descriptor (CAS-02, CAS-03, MAP-03, MAP-04)
	auto t_hash = std::chrono::steady_clock::now();
	ModuleAnalysisSummary sum = compute_module_analysis(mod, mon.rev_of(mod->name), child_bounds);
	EffectiveJobDescriptor jd = build_effective_job_descriptor(design, mod, sum, cfg, child_bounds);
	res.hash_ms = elapsed_ms_since(t_hash);
	res.cache_key = jd.key;
	res.network_sha256 = jd.network_sha;
	res.correspondence_sha256 = jd.correspondence_sha;
	res.ports_count = sum.num_ports;

	const bool bypass_disabled = (cfg.cache_mode == CacheMode::Off);
	const bool bypass_script = (!bypass_disabled && jd.script_side_effect);
	const bool bypass_bad_path = (!bypass_disabled && !bypass_script && !cache_dir_valid);

	if (bypass_disabled) {
		res.bypassed = true;
		res.reason = "BYPASS_DISABLED";
		tel.map_cache_bypasses++;
	} else if (bypass_script) {
		res.bypassed = true;
		res.reason = "BYPASS_UNDECLARED_SCRIPT_SIDE_EFFECT";
		tel.map_cache_bypasses++;
		log_warning("phoenix_map_cache [%s]: bypassing cache due to undeclared side-effecting ABC script (MAP-08)\n",
		            res.module_name.c_str());
	} else if (bypass_bad_path) {
		if (cache_dir_err_reason.rfind("REJECT_", 0) == 0) {
			res.rejected = true;
			res.reason = cache_dir_err_reason;
			tel.map_cache_rejections++;
			log_warning("phoenix_map_cache [%s]: cache path rejected (%s); running clean rebuild\n",
			            res.module_name.c_str(), cache_dir_err_reason.c_str());
		} else {
			res.reason = cache_dir_err_reason;
		}
	}

	fs::path cdir(cfg.cache_dir);
	ScopedKeyLock key_lock;
	bool can_use_cache = (!bypass_disabled && !bypass_script && cache_dir_valid);
	bool can_write_cache = (can_use_cache && cfg.cache_mode == CacheMode::ReadWrite);

	// 2. Initial read lookup + per-key lock + second post-lock lookup (CAS-05, CAS-07)
	if (can_use_cache) {
		std::string lu_reason;
		bool was_rej = false;
		if (try_lookup_and_load_cached_module(design, mod, jd, cdir, can_write_cache,
		                                      fs_inspections, res.lookup_ms, res.load_ms,
		                                      res.il_sha256, lu_reason, was_rej)) {
			res.hit = true;
			res.reason = "HIT_VALID";
			res.elapsed_ms = elapsed_ms_since(t0);
			RTLIL::Module *nm = design->module(sum.name);
			res.cells_after = nm ? nm->cells_.size() : 0;
			res.cell_summary = summarize_mapped_module(nm);
			tel.map_cache_hits++;
			tel.mapper_skipped++;
			tel.map_cache_hit_ms += res.elapsed_ms;
			log("phoenix_map_cache [%s]: HIT key=%.16s (%.2f ms, cells=%zu)\n",
			    res.module_name.c_str(), jd.key.c_str(), res.elapsed_ms, res.cells_after);
			return res;
		}
		if (was_rej) {
			res.rejected = true;
			res.reason = lu_reason;
			tel.map_cache_rejections++;
		}

		// Acquire per-key lock before executing mapper on ReadWrite cache
		if (can_write_cache) {
			std::string lock_err;
			fs::path lock_path = cdir / (jd.key + ".lock");
			if (!key_lock.acquire(lock_path, cfg.stale_lock_ms, fs_inspections, lock_err)) {
				if (lock_err == "REJECT_SYMLINK_UNTRUSTED") {
					res.rejected = true;
					res.reason = lock_err;
					tel.map_cache_rejections++;
				}
				can_write_cache = false;
			} else if (!was_rej) {
				// CAS-07: Second lookup after acquiring lock in case a competing writer just published!
				std::string lu2_reason;
				bool was_rej2 = false;
				if (try_lookup_and_load_cached_module(design, mod, jd, cdir, can_write_cache,
				                                      fs_inspections, res.lookup_ms, res.load_ms,
				                                      res.il_sha256, lu2_reason, was_rej2)) {
					res.hit = true;
					res.reason = "HIT_AFTER_LOCK";
					res.elapsed_ms = elapsed_ms_since(t0);
					RTLIL::Module *nm = design->module(sum.name);
					res.cells_after = nm ? nm->cells_.size() : 0;
					res.cell_summary = summarize_mapped_module(nm);
					tel.map_cache_hits++;
					tel.mapper_skipped++;
					tel.map_cache_hit_ms += res.elapsed_ms;
					log("phoenix_map_cache [%s]: HIT_AFTER_LOCK key=%.16s (%.2f ms, cells=%zu)\n",
					    res.module_name.c_str(), jd.key.c_str(), res.elapsed_ms, res.cells_after);
					return res;
				}
				if (was_rej2) {
					res.rejected = true;
					res.reason = lu2_reason;
					tel.map_cache_rejections++;
				}
			}
		}
	}

	// 3. Cache miss / rebuild: isolate target module in scratch RTLIL::Design (MAP-02, MAP-05)
	auto t_map = std::chrono::steady_clock::now();
	if (cfg.fault_inject == "mapper_fail") {
		// CAS-09: Failed/canceled stages MUST NOT publish artifacts; record separate diagnostic if writable
		if (can_write_cache) {
			std::error_code ec;
			fs::path diag_dir = cdir / "diagnostics";
			fs::create_directories(diag_dir, ec);
			std::string diag = "{\"schema\":\"phoenix.cas.failure_diag.v1\",\"module\":\"" +
			                   json_escape(res.module_name) + "\",\"key\":\"" + jd.key +
			                   "\",\"reason\":\"SIMULATED_MAPPER_FAILURE\"}\n";
			(void)atomic_write_bytes(diag_dir / (jd.key + ".fail.json"), diag, fs_inspections);
		}
		key_lock.release();
		log_cmd_error("phoenix_map_cache [%s]: simulated mapper failure (-fault_inject mapper_fail); zero cache entry published.\n",
		              res.module_name.c_str());
	}

	RTLIL::Design scratch;
	RTLIL::IdString s_mname = scratch.twines().copy_from(design->twines(), mod->name);
	RTLIL::Module *work = scratch.addModule(s_mname);
	mod->cloneInto(work);

	// Copy blackbox declarations and stub submodule interfaces so single-module mapping is isolated
	for (auto *m : design->modules()) {
		if (m == mod) continue;
		RTLIL::IdString sm_id = scratch.twines().copy_from(design->twines(), m->name);
		if (m->get_blackbox_attribute() && !scratch.module(sm_id)) {
			RTLIL::Module *bb = scratch.addModule(sm_id);
			m->cloneInto(bb);
		} else if (!scratch.module(sm_id)) {
			bool is_inst = false;
			for (auto *c : mod->cells()) {
				if (c->type == m->name) { is_inst = true; break; }
			}
			if (is_inst) {
				RTLIL::Module *stub = scratch.addModule(sm_id);
				stub->set_bool_attribute(ID::blackbox);
				for (auto *w : m->wires()) {
					if (w->port_input || w->port_output) {
						RTLIL::IdString sw_id = scratch.twines().copy_from(design->twines(), w->name);
						RTLIL::Wire *sw = stub->addWire(sw_id, w->width);
						sw->port_input = w->port_input;
						sw->port_output = w->port_output;
						sw->port_id = w->port_id;
						sw->start_offset = w->start_offset;
						sw->upto = w->upto;
					}
				}
				stub->fixup_ports();
			}
		}
	}

	if (cfg.run_egraph)
		Pass::call(&scratch, std::vector<std::string>{"phoenix_egraph_opt", "-mode", "balanced"});

	Pass::call(&scratch, std::vector<std::string>{"opt_expr"});
	Pass::call(&scratch, std::vector<std::string>{"opt_clean"});
	Pass::call(&scratch, std::vector<std::string>{"techmap"});
	Pass::call(&scratch, std::vector<std::string>{"opt", "-fast"});

	std::vector<std::string> dff_cmd = {"dfflibmap"};
	for (const auto &lp : cfg.liberty_paths) {
		dff_cmd.push_back("-liberty");
		dff_cmd.push_back(lp);
	}
	for (const auto &du : cfg.dont_use_sorted) {
		dff_cmd.push_back("-dont_use");
		dff_cmd.push_back(du);
	}
	Pass::call(&scratch, dff_cmd);

	// MAP-06: Deterministic mapper execution counter around the actual technology mapper boundary
	res.mapper_executed = true;
	tel.mapper_executions++;

	std::string mod_script_override;
	if (RTLIL::IdString ms_id = mod->twines().find("\\phoenix_abc_script"); ms_id != RTLIL::IdString::Null) {
		if (auto attr = export_attribute(mod, ms_id))
			mod_script_override = attr->decode_string();
	}
	const std::string eff_script = !mod_script_override.empty() ? mod_script_override : cfg.abc_script_arg;

	if (cfg.mapper_backend == "cut_map") {
		std::vector<std::string> cm_cmd = {
			"phoenix_cut_map",
			"-liberty", cfg.liberty_paths.front(),
			"-lut_k", "4",
			"-target", (cfg.delay_ps > 0.0 ? "delay" : "area"),
			"-recovery_iters", "2"
		};
		Pass::call(&scratch, cm_cmd);
	} else if (cfg.mapper_backend == "abc_new") {
		// MAP-02: Fresh scratchpad isolation per invocation prevents abc_new scratchpad leakage
		scratch.scratchpad.erase("abc9.script");
		scratch.scratchpad.erase("abc9.D");
		for (const auto &lp : cfg.liberty_paths)
			Pass::call(&scratch, std::vector<std::string>{"read_liberty", "-lib", "-ignore_miss_dir", lp});
		std::vector<std::string> abcn_cmd = {"abc_new"};
		if (!cfg.abc_exe.empty()) {
			abcn_cmd.push_back("-exe");
			abcn_cmd.push_back(cfg.abc_exe);
		}
		for (const auto &lp : cfg.liberty_paths) {
			abcn_cmd.push_back("-liberty");
			abcn_cmd.push_back(lp);
		}
		if (!eff_script.empty()) {
			abcn_cmd.push_back("-script");
			abcn_cmd.push_back(eff_script);
		}
		if (cfg.delay_ps > 0.0) {
			abcn_cmd.push_back("-D");
			abcn_cmd.push_back(stringf("%.1f", cfg.delay_ps));
		}
		if (!cfg.constr_path.empty()) {
			abcn_cmd.push_back("-constr");
			abcn_cmd.push_back(cfg.constr_path);
		}
		for (const auto &du : cfg.dont_use_sorted) {
			abcn_cmd.push_back("-dont_use");
			abcn_cmd.push_back(du);
		}
		Pass::call(&scratch, abcn_cmd);
	} else {
		std::vector<std::string> abc_cmd = {"abc"};
		if (!cfg.abc_exe.empty()) {
			abc_cmd.push_back("-exe");
			abc_cmd.push_back(cfg.abc_exe);
		}
		for (const auto &lp : cfg.liberty_paths) {
			abc_cmd.push_back("-liberty");
			abc_cmd.push_back(lp);
		}
		if (!eff_script.empty()) {
			abc_cmd.push_back("-script");
			abc_cmd.push_back(eff_script);
		}
		if (cfg.delay_ps > 0.0) {
			abc_cmd.push_back("-D");
			abc_cmd.push_back(stringf("%.1f", cfg.delay_ps));
		}
		if (!cfg.constr_path.empty()) {
			abc_cmd.push_back("-constr");
			abc_cmd.push_back(cfg.constr_path);
		}
		for (const auto &du : cfg.dont_use_sorted) {
			abc_cmd.push_back("-dont_use");
			abc_cmd.push_back(du);
		}
		Pass::call(&scratch, abc_cmd);
	}
	Pass::call(&scratch, std::vector<std::string>{"opt_clean", "-purge"});
	res.mapper_ms = elapsed_ms_since(t_map);

	RTLIL::Module *mapped = scratch.module(s_mname);
	if (!mapped)
		log_error("phoenix_map_cache: mapped module %s vanished!\n", design->twines().str(sum.name).c_str());

	// Validate mapped output port correspondence BEFORE mutating active design or publishing to cache (MAP-05)
	if (compute_port_correspondence_string(mapped) != jd.correspondence_str)
		log_error("phoenix_map_cache: mapper altered port correspondence on module %s!\n", res.module_name.c_str());

	// 4. Atomic Store Publication (CAS-07, CAS-08, CAS-09):
	//    Write `.il.tmp` -> validate -> rename `.il` -> write `.meta.json.tmp` -> rename `.meta.json` LAST.
	auto t_store = std::chrono::steady_clock::now();
	if (cfg.hold_lock_ms > 0 && key_lock.is_locked()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(cfg.hold_lock_ms));
	}

	if (can_write_cache) {
		fs::path il_path = cdir / (jd.key + ".il");
		fs::path meta_path = cdir / (jd.key + ".meta.json");

		if (cfg.fault_inject == "enospc") {
			// CAS-09: Simulate disk-full on cache write; active design still receives valid mapped netlist!
			res.store_error = true;
			log_warning("phoenix_map_cache [%s]: simulated ENOSPC during cache store; continuing without publication\n",
			            res.module_name.c_str());
		} else if (cfg.fault_inject == "abort_before_il") {
			// CAS-08: Simulate crash leaving partial `.il.tmp` and NO `.il` or `.meta.json`
			fs::path orphan_tmp = il_path;
			orphan_tmp += stringf(".tmp.%d.aborted", static_cast<int>(getpid()));
			std::ofstream ofs(orphan_tmp, std::ios::binary | std::ios::trunc);
			ofs << "autoidx 1\nmodule \\incomplete\n";
			++fs_inspections;
			res.store_error = true;
		} else {
			// Isolate single mapped module without blackbox stubs for `.il` serialization
			RTLIL::Design out_d;
			RTLIL::IdString out_name = out_d.twines().copy_from(mapped->twines(), mapped->name);
			RTLIL::Module *out_copy = out_d.addModule(out_name);
			mapped->cloneInto(out_copy);

			fs::path il_tmp = il_path;
			il_tmp += stringf(".tmp.%d.%llu", static_cast<int>(getpid()),
			                  static_cast<unsigned long long>(next_temp_nonce()));
			++fs_inspections;
			Pass::call(&out_d, std::vector<std::string>{"write_rtlil", il_tmp.string()});

			uint64_t il_bytes = 0;
			std::error_code ec;
			bool tmp_ok = is_regular_nonsymlink_file(il_tmp, fs_inspections, &il_bytes) && il_bytes > 0;
			std::string il_sha = tmp_ok ? sha256_file_hex(il_tmp.string()) : "";
			if (!tmp_ok || il_sha.empty()) {
				fs::remove(il_tmp, ec);
				res.store_error = true;
			} else {
				++fs_inspections;
				fs::rename(il_tmp, il_path, ec);
				if (ec) {
					fs::remove(il_tmp, ec);
					res.store_error = true;
				} else if (cfg.fault_inject == "abort_before_manifest") {
					// CAS-08: `.il` written, crash BEFORE `.meta.json` publication
					res.store_error = true;
				} else {
					res.il_sha256 = il_sha;
					if (cfg.fault_inject == "truncate_il") {
						// CAS-08/MAP-09: Truncate `.il` post-hash so manifest `il_bytes`/`il_sha256` detect corruption
						std::ofstream tr(il_path, std::ios::binary | std::ios::trunc);
						tr << "autoidx 1\n";
					}
					double cold_total_est = elapsed_ms_since(t0);
					std::ostringstream meta;
					if (cfg.fault_inject == "corrupt_manifest") {
						meta << "{\"schema\":\"phoenix.cas.manifest.v1\",\"key\":\"" << jd.key << "\",CORRUPT_JSON";
					} else {
						meta << "{\n"
						     << "  \"schema\": \"" << kCasManifestSchema << "\",\n"
						     << "  \"key\": \"" << jd.key << "\",\n"
						     << "  \"module\": \"" << json_escape(res.module_name) << "\",\n"
						     << "  \"producer_version\": \"" << json_escape(yosys_version_str) << "\",\n"
						     << "  \"producer_exe_sha256\": \"" << jd.producer_sha << "\",\n"
						     << "  \"mapper_backend\": \"" << json_escape(jd.mapper_backend) << "\",\n"
						     << "  \"mapper_exe_sha256\": \"" << jd.mapper_exe_sha << "\",\n"
						     << "  \"liberty_sha256\": \"" << jd.liberty_sha << "\",\n"
						     << "  \"script_sha256\": \"" << jd.script_sha << "\",\n"
						     << "  \"constraints_sha256\": \"" << jd.constraints_sha << "\",\n"
						     << "  \"correspondence_sha256\": \"" << jd.correspondence_sha << "\",\n"
						     << "  \"network_sha256\": \"" << jd.network_sha << "\",\n"
						     << "  \"il_sha256\": \"" << il_sha << "\",\n"
						     << "  \"il_bytes\": " << il_bytes << ",\n"
						     << "  \"cells\": " << mapped->cells_.size() << ",\n"
						     << "  \"cells_after\": " << mapped->cells_.size() << ",\n"
						     << "  \"ports_count\": " << sum.num_ports << ",\n"
						     << "  \"cold_ms\": " << cold_total_est << "\n"
						     << "}\n";
					}
					if (!atomic_write_bytes(meta_path, meta.str(), fs_inspections)) {
						res.store_error = true;
					}
				}
			}
		}
	}
	res.store_ms = elapsed_ms_since(t_store);
	key_lock.release();

	// Replace in active design
	design->remove(mod);
	RTLIL::Module *dst = design->addModule(sum.name);
	mapped->cloneInto(dst);
	mon.attached_modules.insert(dst);
	dst->monitors.insert(&mon);
	mon.bump_module(dst);

	res.hit = false;
	res.elapsed_ms = elapsed_ms_since(t0);
	res.cells_after = dst->cells_.size();
	res.cell_summary = summarize_mapped_module(dst);
	tel.map_cache_misses++;
	tel.map_cache_cold_ms += res.elapsed_ms;

	log("phoenix_map_cache [%s]: MISS (%s) key=%.16s (%.2f ms, cells=%zu)\n",
	    res.module_name.c_str(), res.reason.c_str(), jd.key.c_str(), res.elapsed_ms, res.cells_after);
	return res;
}

std::string compute_design_logical_digest(const std::vector<CacheOpResult> &ops) {
	CanonicalKeyEncoder enc("phoenix.cas.design_logical.v1", kCasManifestSchema);
	for (const auto &o : ops) {
		enc.add_field("mod_name", o.module_name);
		enc.add_field("mod_net_sha", o.network_sha256);
		enc.add_field("mod_corr_sha", o.correspondence_sha256);
	}
	return enc.digest_hex();
}

const char *cache_mode_str(CacheMode m) {
	switch (m) {
		case CacheMode::ReadWrite: return "readwrite";
		case CacheMode::ReadOnly:  return "readonly";
		case CacheMode::Off:       return "off";
	}
	return "readwrite";
}

void write_cache_stats_json(const std::string &path,
                            const std::string &schema,
                            const MapCacheConfig &cfg,
                            const std::vector<CacheOpResult> &ops,
                            uint64_t fs_inspections,
                            const QuotaGcStats &gc,
                            double gc_ms,
                            double total_ms) {
	if (path.empty()) return;
	size_t hits = 0, misses = 0, rejections = 0, bypasses = 0;
	size_t mapper_execs = 0, mapper_skipped = 0, store_errors = 0;
	double hash_ms = 0.0, lookup_ms = 0.0, load_ms = 0.0, mapper_ms = 0.0, store_ms = 0.0;
	for (const auto &o : ops) {
		if (o.hit) ++hits;
		else ++misses;
		if (o.rejected) ++rejections;
		if (o.bypassed) ++bypasses;
		if (o.mapper_executed) ++mapper_execs;
		else ++mapper_skipped;
		if (o.store_error) ++store_errors;
		hash_ms += o.hash_ms;
		lookup_ms += o.lookup_ms;
		load_ms += o.load_ms;
		mapper_ms += o.mapper_ms;
		store_ms += o.store_ms;
	}
	std::string logical_digest = compute_design_logical_digest(ops);
	std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
	ofs << "{\n";
	ofs << "  \"schema\": \"" << schema << "\",\n";
	ofs << "  \"manifest_schema\": \"" << kCasManifestSchema << "\",\n";
	ofs << "  \"cache_mode\": \"" << cache_mode_str(cfg.cache_mode) << "\",\n";
	ofs << "  \"mapper_backend\": \"" << json_escape(cfg.mapper_backend) << "\",\n";
	ofs << "  \"producer_exe_sha256\": \"" << producer_binary_sha256() << "\",\n";
	ofs << "  \"mapper_exe_sha256\": \"" << cfg.mapper_exe_sha << "\",\n";
	ofs << "  \"liberty_sha256\": \"" << cfg.liberty_combined_sha << "\",\n";
	ofs << "  \"sdc_sha256\": \"" << cfg.sdc_sha << "\",\n";
	ofs << "  \"logical_design_digest\": \"sha256:" << logical_digest << "\",\n";
	ofs << "  \"hits\": " << hits << ",\n";
	ofs << "  \"misses\": " << misses << ",\n";
	ofs << "  \"rejections\": " << rejections << ",\n";
	ofs << "  \"bypasses\": " << bypasses << ",\n";
	ofs << "  \"mapper_executions\": " << mapper_execs << ",\n";
	ofs << "  \"mapper_skipped\": " << mapper_skipped << ",\n";
	ofs << "  \"cache_fs_inspections\": " << fs_inspections << ",\n";
	ofs << "  \"store_errors\": " << store_errors << ",\n";
	ofs << "  \"storage_bytes\": " << gc.storage_bytes << ",\n";
	ofs << "  \"storage_entries\": " << gc.storage_entries << ",\n";
	ofs << "  \"evicted_entries\": " << gc.evicted_entries << ",\n";
	ofs << "  \"orphan_tmps_cleaned\": " << gc.orphan_tmps_cleaned << ",\n";
	ofs << "  \"hash_ms\": " << hash_ms << ",\n";
	ofs << "  \"lookup_ms\": " << lookup_ms << ",\n";
	ofs << "  \"load_ms\": " << load_ms << ",\n";
	ofs << "  \"mapper_ms\": " << mapper_ms << ",\n";
	ofs << "  \"store_ms\": " << store_ms << ",\n";
	ofs << "  \"gc_ms\": " << gc_ms << ",\n";
	ofs << "  \"total_ms\": " << total_ms << ",\n";
	ofs << "  \"modules\": [\n";
	for (size_t i = 0; i < ops.size(); ++i) {
		const auto &o = ops[i];
		ofs << "    {\"module\": \"" << json_escape(o.module_name)
		    << "\", \"key\": \"" << o.cache_key
		    << "\", \"hit\": " << (o.hit ? "true" : "false")
		    << ", \"reason\": \"" << json_escape(o.reason)
		    << "\", \"mapper_executed\": " << (o.mapper_executed ? "true" : "false")
		    << ", \"elapsed_ms\": " << o.elapsed_ms
		    << ", \"hash_ms\": " << o.hash_ms
		    << ", \"lookup_ms\": " << o.lookup_ms
		    << ", \"load_ms\": " << o.load_ms
		    << ", \"mapper_ms\": " << o.mapper_ms
		    << ", \"store_ms\": " << o.store_ms
		    << ", \"cells_after\": " << o.cells_after
		    << ", \"ports_count\": " << o.ports_count
		    << ", \"network_sha256\": \"" << o.network_sha256
		    << "\", \"correspondence_sha256\": \"" << o.correspondence_sha256
		    << "\", \"il_sha256\": \"" << o.il_sha256 << "\"}"
		    << (i + 1 < ops.size() ? "," : "") << "\n";
	}
	ofs << "  ]\n}\n";
}

// Extract string field helper for reading optional `-prev_state_json`
std::string extract_json_str(const std::string &txt, const std::string &key, size_t start_pos = 0) {
	std::string pat = "\"" + key + "\"";
	size_t p = txt.find(pat, start_pos);
	if (p == std::string::npos) return "";
	p = txt.find(':', p + pat.size());
	if (p == std::string::npos) return "";
	++p;
	while (p < txt.size() && std::isspace(static_cast<unsigned char>(txt[p]))) ++p;
	if (p >= txt.size() || txt[p] != '"') return "";
	++p;
	std::string out;
	while (p < txt.size() && txt[p] != '"') {
		if (txt[p] == '\\' && p + 1 < txt.size()) {
			out.push_back(txt[++p]);
		} else {
			out.push_back(txt[p]);
		}
		++p;
	}
	return out;
}

// Emit production `yosys-asic-change-v1` manifest per ASIC_EXECUTION_PLAN.md §8 & OPENLANE_INTEGRATION_REPORT.md §3
void write_change_manifest_json(const std::string &path,
                                const MapCacheConfig &cfg,
                                const std::vector<CacheOpResult> &ops) {
	if (path.empty()) return;

	std::string old_logical_digest = "null";
	std::string old_sdc_sha;
	std::map<std::string, std::pair<std::string, std::string>> prev_mods; // mod -> (net_sha, corr_sha)
	if (!cfg.prev_state_json.empty()) {
		std::ifstream pfs(cfg.prev_state_json);
		if (pfs) {
			std::string ptxt((std::istreambuf_iterator<char>(pfs)), std::istreambuf_iterator<char>());
			std::string old_d = extract_json_str(ptxt, "logical_design_digest");
			if (old_d.empty()) old_d = extract_json_str(ptxt, "new_logical_digest");
			if (!old_d.empty()) old_logical_digest = "\"" + json_escape(old_d) + "\"";
			old_sdc_sha = extract_json_str(ptxt, "sdc_sha256");
			size_t cur = 0;
			while (true) {
				size_t mp = ptxt.find("\"module\":", cur);
				if (mp == std::string::npos) break;
				std::string mn = extract_json_str(ptxt, "module", mp);
				std::string ns = extract_json_str(ptxt, "network_sha256", mp);
				std::string cs = extract_json_str(ptxt, "correspondence_sha256", mp);
				if (!mn.empty() && !ns.empty())
					prev_mods[mn] = {ns, cs};
				cur = mp + 9;
			}
		}
	}

	std::string new_logical = "sha256:" + compute_design_logical_digest(ops);
	std::string constr_digest = "sha256:" + (cfg.sdc_sha.empty()
	                                             ? (cfg.constr_sha.empty() ? sha256_hex(stringf("D=%.4f", cfg.delay_ps)) : cfg.constr_sha)
	                                             : cfg.sdc_sha);

	std::vector<std::string> reused_units, rebuilt_units, unchanged_units;
	std::vector<std::string> changed_interfaces, changed_boundary_facts;
	std::vector<std::string> added_objs, removed_objs, replaced_objs;
	std::set<std::string> cur_mod_names;

	for (const auto &o : ops) {
		std::string clean_m = unescape_rtlil_id(o.module_name);
		cur_mod_names.insert(o.module_name);
		if (o.hit) {
			reused_units.push_back(clean_m);
			unchanged_units.push_back(clean_m);
		} else {
			rebuilt_units.push_back(clean_m);
			auto pit = prev_mods.find(o.module_name);
			if (pit == prev_mods.end()) {
				added_objs.push_back("module:" + clean_m);
			} else if (pit->second.first == o.network_sha256 && pit->second.second == o.correspondence_sha256) {
				unchanged_units.push_back(clean_m);
			} else {
				replaced_objs.push_back("module:" + clean_m);
				if (pit->second.second != o.correspondence_sha256) {
					changed_interfaces.push_back(clean_m);
					changed_boundary_facts.push_back(clean_m + ":port_correspondence_changed");
				} else {
					changed_boundary_facts.push_back(clean_m + ":internal_logic_rebuilt");
				}
			}
		}
	}
	for (const auto &kv : prev_mods) {
		if (!cur_mod_names.count(kv.first)) {
			removed_objs.push_back("module:" + unescape_rtlil_id(kv.first));
		}
	}

	std::vector<std::string> constraint_changes;
	if (!old_sdc_sha.empty() && !cfg.sdc_sha.empty() && old_sdc_sha != cfg.sdc_sha) {
		constraint_changes.push_back("sdc_content_sha256_changed");
	}

	auto emit_str_arr = [](std::ostream &os, const std::vector<std::string> &v) {
		os << "[";
		for (size_t i = 0; i < v.size(); ++i) {
			if (i) os << ", ";
			os << "\"" << json_escape(v[i]) << "\"";
		}
		os << "]";
	};

	std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
	ofs << "{\n";
	ofs << "  \"schema\": \"yosys-asic-change-v1\",\n";
	ofs << "  \"mode\": \"incremental_exact\",\n";
	ofs << "  \"old_logical_digest\": " << old_logical_digest << ",\n";
	ofs << "  \"new_logical_digest\": \"" << new_logical << "\",\n";
	ofs << "  \"physical_base_digest\": null,\n";
	ofs << "  \"producer_digest\": \"sha256:" << producer_binary_sha256() << "\",\n";
	ofs << "  \"mapper_backend\": \"" << json_escape(cfg.mapper_backend) << "\",\n";
	ofs << "  \"mapper_digest\": \"sha256:" << cfg.mapper_exe_sha << "\",\n";
	ofs << "  \"library_digest\": \"sha256:" << cfg.liberty_combined_sha << "\",\n";
	ofs << "  \"constraint_digest\": \"" << constr_digest << "\",\n";
	ofs << "  \"sdc_reference\": \"" << json_escape(cfg.sdc_path) << "\",\n";
	ofs << "  \"sdc_sha256\": \"" << cfg.sdc_sha << "\",\n";
	ofs << "  \"objects\": {\n";
	ofs << "    \"added\": "; emit_str_arr(ofs, added_objs); ofs << ",\n";
	ofs << "    \"removed\": "; emit_str_arr(ofs, removed_objs); ofs << ",\n";
	ofs << "    \"replaced\": "; emit_str_arr(ofs, replaced_objs); ofs << ",\n";
	ofs << "    \"reconnected\": []\n";
	ofs << "  },\n";
	ofs << "  \"correspondence\": [\n";
	for (size_t i = 0; i < ops.size(); ++i) {
		const auto &o = ops[i];
		ofs << "    {\"unit\": \"" << json_escape(unescape_rtlil_id(o.module_name))
		    << "\", \"generation\": 1"
		    << ", \"cache_key\": \"sha256:" << o.cache_key << "\""
		    << ", \"correspondence_digest\": \"sha256:" << o.correspondence_sha256 << "\""
		    << ", \"ports\": ";
		emit_str_arr(ofs, o.cell_summary.ports);
		ofs << ", \"cells_after\": " << o.cells_after
		    << ", \"reused\": " << (o.hit ? "true" : "false") << "}"
		    << (i + 1 < ops.size() ? "," : "") << "\n";
	}
	ofs << "  ],\n";
	ofs << "  \"changed_interfaces\": "; emit_str_arr(ofs, changed_interfaces); ofs << ",\n";
	ofs << "  \"changed_boundary_facts\": "; emit_str_arr(ofs, changed_boundary_facts); ofs << ",\n";
	ofs << "  \"reused_compilation_units\": "; emit_str_arr(ofs, reused_units); ofs << ",\n";
	ofs << "  \"rebuilt_compilation_units\": "; emit_str_arr(ofs, rebuilt_units); ofs << ",\n";
	ofs << "  \"unchanged_compilation_units\": "; emit_str_arr(ofs, unchanged_units); ofs << ",\n";
	ofs << "  \"constraint_changes\": "; emit_str_arr(ofs, constraint_changes); ofs << ",\n";
	ofs << "  \"reuse_eligibility\": {\n";
	ofs << "    \"logical\": "; emit_str_arr(ofs, reused_units); ofs << ",\n";
	ofs << "    \"placement\": [],\n";
	ofs << "    \"routing\": [],\n";
	ofs << "    \"parasitics\": [],\n";
	ofs << "    \"physical_eco_enabled\": false,\n";
	ofs << "    \"physical_eco_gate_reason\": \"OLN-12_PHYSICAL_ECO_DISABLED_UNTIL_M7_ECO_GATES_PASS\"\n";
	ofs << "  },\n";
	ofs << "  \"unsupported_changes\": [],\n";
	ofs << "  \"preconditions\": [\n";
	ofs << "    \"producer_digest == sha256:" << producer_binary_sha256() << "\",\n";
	ofs << "    \"library_digest == sha256:" << cfg.liberty_combined_sha << "\",\n";
	ofs << "    \"constraint_digest == " << constr_digest << "\"\n";
	ofs << "  ]\n";
	ofs << "}\n";
}

std::string unquote_arg(const std::string &s) {
	if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
		return s.substr(1, s.size() - 2);
	return s;
}

bool parse_common_cache_flag(const std::vector<std::string> &args, size_t &argidx, MapCacheConfig &cfg) {
	const std::string &a = args[argidx];
	if (a == "-liberty" && argidx + 1 < args.size()) {
		cfg.liberty_paths.push_back(unquote_arg(args[++argidx]));
		return true;
	}
	if (a == "-D" && argidx + 1 < args.size()) {
		cfg.delay_ps = std::atof(unquote_arg(args[++argidx]).c_str());
		return true;
	}
	if (a == "-load_ff" && argidx + 1 < args.size()) {
		cfg.load_ff = std::atof(unquote_arg(args[++argidx]).c_str());
		return true;
	}
	if (a == "-driver" && argidx + 1 < args.size()) {
		cfg.driver_cell = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-constr" && argidx + 1 < args.size()) {
		cfg.constr_path = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-sdc" && argidx + 1 < args.size()) {
		cfg.sdc_path = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-dont_use" && argidx + 1 < args.size()) {
		cfg.dont_use_sorted.push_back(unquote_arg(args[++argidx]));
		return true;
	}
	if (a == "-mapper" && argidx + 1 < args.size()) {
		cfg.mapper_backend = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-abc_exe" && argidx + 1 < args.size()) {
		cfg.abc_exe = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-abc_script" && argidx + 1 < args.size()) {
		cfg.abc_script_arg = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-cache_dir" && argidx + 1 < args.size()) {
		cfg.cache_dir = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-disable_cache") {
		cfg.cache_mode = CacheMode::Off;
		return true;
	}
	if (a == "-read_only") {
		cfg.cache_mode = CacheMode::ReadOnly;
		return true;
	}
	if (a == "-cache_mode" && argidx + 1 < args.size()) {
		std::string m = unquote_arg(args[++argidx]);
		if (m == "off" || m == "disabled") cfg.cache_mode = CacheMode::Off;
		else if (m == "readonly" || m == "ro") cfg.cache_mode = CacheMode::ReadOnly;
		else if (m == "readwrite" || m == "rw") cfg.cache_mode = CacheMode::ReadWrite;
		else log_cmd_error("Unknown -cache_mode '%s' (expected readwrite|readonly|off)!\n", m.c_str());
		return true;
	}
	if (a == "-max_cache_bytes" && argidx + 1 < args.size()) {
		cfg.max_cache_bytes = static_cast<uint64_t>(std::strtoull(unquote_arg(args[++argidx]).c_str(), nullptr, 10));
		return true;
	}
	if (a == "-max_cache_entries" && argidx + 1 < args.size()) {
		cfg.max_cache_entries = static_cast<uint64_t>(std::strtoull(unquote_arg(args[++argidx]).c_str(), nullptr, 10));
		return true;
	}
	if (a == "-stale_lock_ms" && argidx + 1 < args.size()) {
		cfg.stale_lock_ms = std::max(10, std::atoi(unquote_arg(args[++argidx]).c_str()));
		return true;
	}
	if (a == "-hold_lock_ms" && argidx + 1 < args.size()) {
		cfg.hold_lock_ms = std::max(0, std::atoi(unquote_arg(args[++argidx]).c_str()));
		return true;
	}
	if (a == "-assert_zero_mapper_execs") {
		cfg.assert_zero_mapper_execs = true;
		return true;
	}
	if (a == "-fault_inject" && argidx + 1 < args.size()) {
		cfg.fault_inject = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-egraph") {
		cfg.run_egraph = true;
		return true;
	}
	if (a == "-stats_json" && argidx + 1 < args.size()) {
		cfg.stats_json = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-change_manifest" && argidx + 1 < args.size()) {
		cfg.change_manifest_json = unquote_arg(args[++argidx]);
		return true;
	}
	if (a == "-prev_state_json" && argidx + 1 < args.size()) {
		cfg.prev_state_json = unquote_arg(args[++argidx]);
		return true;
	}
	return false;
}

void finalize_and_validate_config(MapCacheConfig &cfg) {
	if (cfg.cache_dir.empty())
		cfg.cache_dir = default_cache_dir();

	if (cfg.liberty_paths.empty())
		log_cmd_error("Missing required -liberty <file> option!\n");

	if (cfg.mapper_backend != "abc" && cfg.mapper_backend != "cut_map" && cfg.mapper_backend != "abc_new")
		log_cmd_error("Unsupported -mapper '%s' (expected abc|cut_map|abc_new)!\n", cfg.mapper_backend.c_str());

	if (cfg.fault_inject != "none" && cfg.fault_inject != "abort_before_il" &&
	    cfg.fault_inject != "abort_before_manifest" && cfg.fault_inject != "truncate_il" &&
	    cfg.fault_inject != "corrupt_manifest" && cfg.fault_inject != "mapper_fail" &&
	    cfg.fault_inject != "enospc") {
		log_cmd_error("Unknown -fault_inject mode '%s'!\n", cfg.fault_inject.c_str());
	}

	// Content-addressed Liberty hashing (CAS-03 / MAP-07: 100% timestamp-invariant!)
	cfg.liberty_shas.clear();
	for (const auto &lp : cfg.liberty_paths) {
		std::string lsha = sha256_file_hex(lp);
		if (lsha.empty())
			log_cmd_error("Cannot read liberty file '%s'!\n", lp.c_str());
		cfg.liberty_shas.push_back(lsha);
	}
	CanonicalKeyEncoder lenc("phoenix.cas.liberties.v1", kCasManifestSchema);
	lenc.add_list("libs", cfg.liberty_shas);
	cfg.liberty_combined_sha = lenc.digest_hex();

	if (!cfg.constr_path.empty()) {
		cfg.constr_sha = sha256_file_hex(cfg.constr_path);
		if (cfg.constr_sha.empty())
			log_cmd_error("Cannot read -constr file '%s'!\n", cfg.constr_path.c_str());
	}
	if (!cfg.sdc_path.empty()) {
		cfg.sdc_sha = sha256_file_hex(cfg.sdc_path);
		if (cfg.sdc_sha.empty())
			log_cmd_error("Cannot read -sdc file '%s'!\n", cfg.sdc_path.c_str());
	}

	if (cfg.mapper_backend == "cut_map") {
		cfg.mapper_exe_sha = producer_binary_sha256();
	} else {
		cfg.mapper_exe_sha = abc_binary_sha256(cfg.abc_exe);
	}

	if (!cfg.abc_script_arg.empty()) {
		if (cfg.abc_script_arg[0] == '+') {
			cfg.abc_script_resolved = cfg.abc_script_arg;
		} else {
			std::ifstream sfs(cfg.abc_script_arg, std::ios::binary);
			if (sfs) {
				cfg.abc_script_resolved.assign((std::istreambuf_iterator<char>(sfs)),
				                               std::istreambuf_iterator<char>());
			} else {
				cfg.abc_script_resolved = cfg.abc_script_arg;
			}
		}
		cfg.abc_script_sha = sha256_hex(cfg.abc_script_resolved);
		cfg.script_has_undeclared_side_effects = check_script_has_side_effects(cfg.abc_script_resolved);
	} else {
		cfg.abc_script_sha = sha256_hex("default_mapper_script:" + cfg.mapper_backend);
	}

	std::sort(cfg.dont_use_sorted.begin(), cfg.dont_use_sorted.end());
	cfg.dont_use_sorted.erase(std::unique(cfg.dont_use_sorted.begin(), cfg.dont_use_sorted.end()),
	                          cfg.dont_use_sorted.end());
}

void post_run_quotas_and_reports(RTLIL::Design *design,
                                 const std::string &stats_schema,
                                 const MapCacheConfig &cfg,
                                 const std::vector<CacheOpResult> &ops,
                                 bool cache_dir_valid,
                                 uint64_t &fs_inspections,
                                 double elapsed_total_ms) {
	get_telemetry(design).cache_fs_inspections += fs_inspections;

	if (cfg.assert_zero_mapper_execs) {
		size_t execs = 0;
		for (const auto &o : ops)
			if (o.mapper_executed) ++execs;
		if (execs != 0)
			log_cmd_error("MAP-06 assertion failed (-assert_zero_mapper_execs): expected 0 mapper executions, observed %zu!\n",
			              execs);
	}

	QuotaGcStats gc;
	double gc_ms = 0.0;
	if (cfg.cache_mode != CacheMode::Off && cache_dir_valid) {
		auto t_gc = std::chrono::steady_clock::now();
		if (cfg.cache_mode == CacheMode::ReadWrite) {
			gc = enforce_cache_quotas(fs::path(cfg.cache_dir), cfg.max_cache_bytes,
			                          cfg.max_cache_entries, fs_inspections);
		} else {
			gc = enforce_cache_quotas(fs::path(cfg.cache_dir), 0, 0, fs_inspections);
		}
		gc_ms = elapsed_ms_since(t_gc);
	}

	write_cache_stats_json(cfg.stats_json, stats_schema, cfg, ops, fs_inspections, gc, gc_ms, elapsed_total_ms);
	write_change_manifest_json(cfg.change_manifest_json, cfg, ops);
}

} // namespace

struct PhoenixMapCachePass : public Pass {
	PhoenixMapCachePass() : Pass("phoenix_map_cache", "Content-addressed persistent RTLIL technology-mapping cache (M1 CAS/MAP)") {}

	void help() override {
		log("\n");
		log("    phoenix_map_cache -liberty <lib>... [-D <ps>] [-dont_use <cell>...] [-constr <file>]\n");
		log("                      [-sdc <file>] [-load_ff <fF>] [-driver <cell>]\n");
		log("                      [-mapper <abc|cut_map|abc_new>] [-abc_exe <bin>] [-abc_script <str|file>]\n");
		log("                      [-cache_dir <dir>] [-cache_mode <readwrite|readonly|off>] [-disable_cache]\n");
		log("                      [-max_cache_bytes <N>] [-max_cache_entries <K>] [-assert_zero_mapper_execs]\n");
		log("                      [-fault_inject <mode>] [-egraph] [-stats_json <file>]\n");
		log("                      [-change_manifest <out.json>] [-prev_state_json <prev.json>]\n");
		log("\n");
		log("Caches mapped RTLIL modules using canonical length-delimited SHA-256 keys (`phoenix.cas.manifest.v1`)\n");
		log("with per-key POSIX flock, atomic temporary writes, output correspondence verification, and\n");
		log("machine-readable `yosys-asic-change-v1` manifest emission.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		MapCacheConfig cfg;
		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (!parse_common_cache_flag(args, argidx, cfg))
				break;
		}
		extra_args(args, argidx, design, true);
		finalize_and_validate_config(cfg);

		auto t_all = std::chrono::steady_clock::now();
		uint64_t fs_inspections = 0;
		std::string dir_reason;
		bool dir_valid = false;
		// CAS-10: In disabled (`off`) mode, NEVER inspect or touch cache_dir!
		if (cfg.cache_mode != CacheMode::Off) {
			dir_valid = validate_safe_cache_dir(cfg.cache_dir,
			                                    cfg.cache_mode == CacheMode::ReadWrite,
			                                    cfg.cache_mode == CacheMode::ReadOnly,
			                                    fs_inspections, dir_reason);
		}

		std::vector<RTLIL::Module*> targets;
		for (auto *m : design->selected_modules()) {
			if (!m->get_blackbox_attribute())
				targets.push_back(m);
		}
		std::sort(targets.begin(), targets.end(), [](const RTLIL::Module *a, const RTLIL::Module *b) {
			return a->name.str() < b->name.str();
		});

		std::vector<CacheOpResult> ops;
		for (auto *m : targets) {
			RTLIL::IdString mn = m->name;
			RTLIL::Module *cur = design->module(mn);
			if (cur) {
				ops.push_back(map_single_module_cached(design, cur, cfg, dir_valid, dir_reason,
				                                       fs_inspections, nullptr));
			}
		}
		post_run_quotas_and_reports(design, "phoenix.yosys.map_cache.v1", cfg, ops,
		                            dir_valid, fs_inspections, elapsed_ms_since(t_all));
	}
} PhoenixMapCachePass;

struct PhoenixHierSynthPass : public Pass {
	PhoenixHierSynthPass() : Pass("phoenix_hier_synth", "Hierarchical DAG-ordered incremental cached ASIC synthesis (M1 CAS/MAP)") {}

	void help() override {
		log("\n");
		log("    phoenix_hier_synth -top <top> -liberty <lib>... [-D <ps>] [-dont_use <cell>...]\n");
		log("                       [-constr <file>] [-sdc <file>] [-load_ff <fF>] [-driver <cell>]\n");
		log("                       [-mapper <abc|cut_map|abc_new>] [-abc_exe <bin>] [-abc_script <str|file>]\n");
		log("                       [-cache_dir <dir>] [-cache_mode <readwrite|readonly|off>] [-disable_cache]\n");
		log("                       [-max_cache_bytes <N>] [-max_cache_entries <K>] [-assert_zero_mapper_execs]\n");
		log("                       [-fault_inject <mode>] [-threads <N>] [-egraph] [-stats_json <file>]\n");
		log("                       [-change_manifest <out.json>] [-prev_state_json <prev.json>]\n");
		log("\n");
		log("Builds the module instantiation condensation DAG, performs parallel pre-analysis via\n");
		log("ParallelDispatchThreadPool, propagates leaf-to-root boundary digests, maps each module\n");
		log("through hardened phoenix_map_cache (`phoenix.cas.manifest.v1`), and optionally emits\n");
		log("a `yosys-asic-change-v1` incremental change manifest.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string top_name;
		int threads = 4;
		MapCacheConfig cfg;

		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-top" && argidx + 1 < args.size()) {
				top_name = unquote_arg(args[++argidx]);
			} else if (args[argidx] == "-threads" && argidx + 1 < args.size()) {
				threads = std::max(1, std::atoi(unquote_arg(args[++argidx]).c_str()));
			} else if (!parse_common_cache_flag(args, argidx, cfg)) {
				break;
			}
		}
		extra_args(args, argidx, design, false);
		finalize_and_validate_config(cfg);

		auto t_all = std::chrono::steady_clock::now();
		uint64_t fs_inspections = 0;
		std::string dir_reason;
		bool dir_valid = false;
		if (cfg.cache_mode != CacheMode::Off) {
			dir_valid = validate_safe_cache_dir(cfg.cache_dir,
			                                    cfg.cache_mode == CacheMode::ReadWrite,
			                                    cfg.cache_mode == CacheMode::ReadOnly,
			                                    fs_inspections, dir_reason);
		}

		refresh_design_analysis(design, threads, false);

		std::vector<RTLIL::IdString> mods;
		dict<RTLIL::IdString, pool<RTLIL::IdString>> deps;
		dict<RTLIL::IdString, pool<RTLIL::IdString>> rev_deps;
		dict<RTLIL::IdString, int> rem_deps;

		for (auto *m : design->modules()) {
			if (!m->get_blackbox_attribute()) {
				mods.push_back(m->name);
				deps[m->name];
				rev_deps[m->name];
			}
		}
		pool<RTLIL::IdString> mod_set(mods.begin(), mods.end());
		for (auto mn : mods) {
			RTLIL::Module *m = design->module(mn);
			for (auto *c : m->cells()) {
				if (mod_set.count(c->type) && c->type != mn) {
					deps[mn].insert(c->type);
					rev_deps[c->type].insert(mn);
				}
			}
			rem_deps[mn] = static_cast<int>(deps[mn].size());
		}

		std::sort(mods.begin(), mods.end(), [design](const RTLIL::IdString &a, const RTLIL::IdString &b) {
			return design->twines().str(a) < design->twines().str(b);
		});
		std::queue<RTLIL::IdString> q;
		for (auto mn : mods)
			if (rem_deps[mn] == 0)
				q.push(mn);

		std::vector<RTLIL::IdString> topo_order;
		while (!q.empty()) {
			auto u = q.front();
			q.pop();
			topo_order.push_back(u);
			for (auto parent : rev_deps[u]) {
				if (--rem_deps[parent] == 0)
					q.push(parent);
			}
		}
		pool<RTLIL::IdString> seen(topo_order.begin(), topo_order.end());
		for (auto mn : mods)
			if (!seen.count(mn))
				topo_order.push_back(mn);

		dict<RTLIL::IdString, std::string> child_bounds;
		std::vector<CacheOpResult> ops;
		for (auto mn : topo_order) {
			RTLIL::Module *m = design->module(mn);
			if (!m) continue;
			auto op = map_single_module_cached(design, m, cfg, dir_valid, dir_reason,
			                                   fs_inspections, &child_bounds);
			RTLIL::Module *after = design->module(mn);
			if (after) {
				auto sum_after = compute_module_analysis(after, get_or_install_monitor(design).rev_of(mn));
				child_bounds[mn] = sum_after.boundary_summary;
			}
			ops.push_back(std::move(op));
		}

		if (!top_name.empty()) {
			RTLIL::IdString top_id = design->twines().add(RTLIL::escape_id(top_name));
			if (design->module(top_id))
				log("phoenix_hier_synth: top=%s synthesized %zu modules in %.2f ms.\n",
				    top_name.c_str(), ops.size(), elapsed_ms_since(t_all));
		}
		post_run_quotas_and_reports(design, "phoenix.yosys.hier_synth.v1", cfg, ops,
		                            dir_valid, fs_inspections, elapsed_ms_since(t_all));
	}
} PhoenixHierSynthPass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
