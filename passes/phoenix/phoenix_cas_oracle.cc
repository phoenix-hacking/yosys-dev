/*
 *  yosys-dev -- Phoenix ASIC Synthesis & Analysis Extensions
 *
 *  Content-Addressed Cache Integrity Auditor (`phoenix_cas_audit`) &
 *  VAL-08 Formal-Equivalence Fault-Injection Mutant Generator (`phoenix_mutate_fault`).
 */

#include "passes/phoenix/phoenix_analysis_mgr.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

namespace fs = std::filesystem;

namespace {

std::string json_str_field(const std::string &json, const std::string &key) {
	std::string pat = "\"" + key + "\"";
	auto pos = json.find(pat);
	if (pos == std::string::npos) return "";
	pos = json.find(':', pos + pat.size());
	if (pos == std::string::npos) return "";
	++pos;
	while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
	if (pos >= json.size() || json[pos] != '"') return "";
	auto s = pos + 1;
	auto e = json.find('"', s);
	if (e == std::string::npos) return "";
	return json.substr(s, e - s);
}

uint64_t json_u64_field(const std::string &json, const std::string &key, bool *found = nullptr) {
	if (found) *found = false;
	std::string pat = "\"" + key + "\"";
	auto pos = json.find(pat);
	if (pos == std::string::npos) return 0;
	pos = json.find(':', pos + pat.size());
	if (pos == std::string::npos) return 0;
	++pos;
	while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
	if (pos >= json.size() || !std::isdigit(static_cast<unsigned char>(json[pos]))) return 0;
	char *endp = nullptr;
	unsigned long long v = std::strtoull(json.c_str() + pos, &endp, 10);
	if (!endp || endp == json.c_str() + pos) return 0;
	if (found) *found = true;
	return static_cast<uint64_t>(v);
}

struct PhoenixCasAuditPass : public Pass {
	PhoenixCasAuditPass() : Pass("phoenix_cas_audit", "audit SHA-256, schema, and RTLIL integrity of phoenix_map_cache entries") {}

	void help() override {
		log("\n");
		log("    phoenix_cas_audit [-cache_dir <dir>] [-selftest] [-inject_corrupt] [-evict_bad] [-report_json <file>]\n");
		log("\n");
		log("Validate all *.il/*.meta.json (`phoenix.cas.manifest.v1`) entries produced by phoenix_map_cache\n");
		log("using FIPS 180-4 SHA-256 verification, byte-length checks, and isolated read_rtlil parsing.\n");
		log("With -selftest, runs NIST FIPS 180-4 SHA-256 KAT, streaming, 1MB, and CanonicalKeyEncoder checks.\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_CAS_AUDIT pass.\n");

		std::string cache_dir;
		bool run_selftest = false;
		bool inject_corrupt = false;
		bool evict_bad = false;
		std::string report_json;

		auto unquote = [](const std::string &s) -> std::string {
			if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
				return s.substr(1, s.size() - 2);
			return s;
		};
		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-cache_dir" && argidx + 1 < args.size()) { cache_dir = unquote(args[++argidx]); continue; }
			if (args[argidx] == "-selftest") { run_selftest = true; continue; }
			if (args[argidx] == "-inject_corrupt") { inject_corrupt = true; continue; }
			if (args[argidx] == "-evict_bad") { evict_bad = true; continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = unquote(args[++argidx]); continue; }
			break;
		}
		extra_args(args, argidx, design);

		if (cache_dir.empty() && !run_selftest)
			log_cmd_error("Missing required -cache_dir <dir> (or -selftest).\n");

		std::string selftest_json = "null";
		bool selftest_ok = true;
		if (run_selftest) {
			selftest_ok = sha256_kat_selftest(&selftest_json);
			if (!selftest_ok)
				log_error("phoenix_cas_audit -selftest FAILED: %s\n", selftest_json.c_str());
			log("phoenix_cas_audit -selftest PASS: %s\n", selftest_json.c_str());
		}

		int checked = 0, valid = 0, corrupt = 0, evicted = 0;
		std::string injected_file;
		std::vector<std::string> bad_keys;

		if (!cache_dir.empty()) {
			fs::path root(cache_dir);
			if (!fs::is_directory(root))
				log_error("phoenix_cas_audit: directory not found '%s'.\n", cache_dir.c_str());

			std::vector<fs::path> il_files;
			for (const auto &ent : fs::directory_iterator(root)) {
				if (ent.is_regular_file() && ent.path().extension() == ".il")
					il_files.push_back(ent.path());
			}
			std::sort(il_files.begin(), il_files.end());

			if (inject_corrupt && !il_files.empty()) {
				const fs::path &target = il_files.front();
				std::ifstream ifs(target, std::ios::binary);
				std::string data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
				ifs.close();
				if (!data.empty()) {
					size_t pos = data.size() / 2;
					data[pos] = (data[pos] == 'A') ? 'B' : 'A';
					std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
					ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
					injected_file = target.filename().string();
				}
			}

			for (const auto &il_path : il_files) {
				++checked;
				std::string key = il_path.stem().string();
				fs::path meta_path = root / (key + ".meta.json");
				bool ok = true;
				std::string reason;

				if (!fs::exists(meta_path)) {
					ok = false;
					reason = "missing_meta_json";
				} else {
					std::ifstream mfs(meta_path);
					std::string mtxt((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
					std::string schema = json_str_field(mtxt, "schema");
					if (!schema.empty() && schema != "phoenix.cas.manifest.v1") {
						ok = false;
						reason = "schema_version_mismatch";
					}
					std::string mkey = json_str_field(mtxt, "key");
					if (ok && mkey != key) {
						ok = false;
						reason = "key_mismatch";
					}
					bool has_bytes = false;
					uint64_t exp_bytes = json_u64_field(mtxt, "il_bytes", &has_bytes);
					if (ok && has_bytes) {
						std::error_code ec;
						uint64_t act_bytes = static_cast<uint64_t>(fs::file_size(il_path, ec));
						if (ec || act_bytes != exp_bytes) {
							ok = false;
							reason = "size_mismatch";
						}
					}
					std::string exp_sha = json_str_field(mtxt, "il_sha256");
					if (ok && !exp_sha.empty()) {
						std::string act_sha = sha256_file_hex(il_path.string());
						if (act_sha != exp_sha) {
							ok = false;
							reason = "sha256_mismatch";
						}
					}
				}

				if (ok) {
					RTLIL::Design scratch;
					Pass::call(&scratch, std::vector<std::string>{"read_rtlil", il_path.string()});
					if (scratch.modules_.empty()) {
						ok = false;
						reason = "empty_rtlil";
					}
				}

				if (ok) {
					++valid;
				} else {
					++corrupt;
					bad_keys.push_back(key + ":" + reason);
					if (evict_bad) {
						std::error_code ec;
						fs::remove(il_path, ec);
						fs::remove(meta_path, ec);
						++evicted;
					}
				}
			}
			log("phoenix_cas_audit: checked=%d valid=%d corrupt=%d evicted=%d\n", checked, valid, corrupt, evicted);
		}

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.cas_audit.v1\",\n"
			    << "  \"selftest_ok\": " << (selftest_ok ? "true" : "false") << ",\n"
			    << "  \"selftest\": " << selftest_json << ",\n"
			    << "  \"checked\": " << checked << ",\n"
			    << "  \"valid\": " << valid << ",\n"
			    << "  \"corrupt\": " << corrupt << ",\n"
			    << "  \"evicted\": " << evicted << ",\n"
			    << "  \"injected_file\": \"" << json_escape(injected_file) << "\",\n"
			    << "  \"corrupt_entries\": [";
			for (size_t i = 0; i < bad_keys.size(); ++i) {
				if (i) oss << ", ";
				oss << "\"" << json_escape(bad_keys[i]) << "\"";
			}
			oss << "]\n}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_cas_audit: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixCasAuditPass;

struct PhoenixMutateFaultPass : public Pass {
	PhoenixMutateFaultPass() : Pass("phoenix_mutate_fault", "inject deterministic RTLIL fault mutants for VAL-08 equivalence oracle testing") {}

	void help() override {
		log("\n");
		log("    phoenix_mutate_fault -kind <const_flip|pin_swap|width_trunc|rst_invert|drop_term> [-report_json <file>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		log_header(design, "Executing PHOENIX_MUTATE_FAULT pass (VAL-08 mutant oracle).\n");

		std::string kind = "const_flip";
		std::string report_json;

		auto unquote = [](const std::string &s) -> std::string {
			if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
				return s.substr(1, s.size() - 2);
			return s;
		};
		size_t argidx;
		for (argidx = 1; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-kind" && argidx + 1 < args.size()) { kind = unquote(args[++argidx]); continue; }
			if (args[argidx] == "-report_json" && argidx + 1 < args.size()) { report_json = unquote(args[++argidx]); continue; }
			break;
		}
		extra_args(args, argidx, design);

		bool mutated = false;
		std::string detail;

		for (auto *mod : design->selected_modules()) {
			if (mod->get_blackbox_attribute()) continue;

			std::vector<RTLIL::Wire*> all_wires(mod->wires().begin(), mod->wires().end());
			std::vector<RTLIL::Cell*> all_cells(mod->cells().begin(), mod->cells().end());

			if (kind == "const_flip") {
				// Flip LSB of first non-empty constant operand, or invert first output bit
				for (auto *c : all_cells) {
					for (auto &conn : c->connections()) {
						if (!c->input(conn.first)) continue;
						RTLIL::SigSpec s = conn.second;
						for (int i = 0; i < GetSize(s); ++i) {
							if (s[i].wire == nullptr && (s[i].data == RTLIL::S0 || s[i].data == RTLIL::S1)) {
								s[i] = (s[i].data == RTLIL::S0) ? RTLIL::S1 : RTLIL::S0;
								c->setPort(conn.first, s);
								mutated = true;
								detail = "flipped constant bit on cell " + c->name.str();
								break;
							}
						}
						if (mutated) break;
					}
					if (mutated) break;
				}
			} else if (kind == "pin_swap") {
				// Swap A <-> B on first non-commutative cell ($sub, $shl, $shr, $mux) or invert output ordering
				for (auto *c : all_cells) {
					if (c->type == ID($sub) || c->type == ID($shl) || c->type == ID($shr) || c->type == ID($mux) || c->type == ID($_MUX_)) {
						RTLIL::SigSpec a = c->getPort(ID::A);
						RTLIL::SigSpec b = c->getPort(ID::B);
						c->setPort(ID::A, b);
						c->setPort(ID::B, a);
						mutated = true;
						detail = "swapped A/B pins on " + c->type.str();
						break;
					}
				}
				if (!mutated) {
					for (auto *w : all_wires) {
						if (w->port_output && w->width >= 2) {
							RTLIL::Wire *nw = mod->addWire(NEW_ID, w->width);
							for (auto *c : all_cells) {
								for (auto &conn : c->connections()) {
									if (!c->output(conn.first)) continue;
									if (conn.second == RTLIL::SigSpec(w)) {
										c->setPort(conn.first, nw);
										for (int i = 0; i < w->width; ++i) {
											int j = (i == 0) ? 1 : (i == 1 ? 0 : i);
											mod->connect(RTLIL::SigBit(w, i), RTLIL::SigBit(nw, j));
										}
										mutated = true;
										detail = "swapped bits 0/1 on output " + w->name.str();
										break;
									}
								}
								if (mutated) break;
							}
						}
						if (mutated) break;
					}
				}
			} else if (kind == "width_trunc") {
				// Truncate MSB of first multi-bit output driver (cell output or continuous assign) by forcing it to 0
				for (auto *w : all_wires) {
					if (w->port_output && w->width >= 2) {
						int msb = w->width - 1;
						RTLIL::Wire *nw = mod->addWire(NEW_ID, w->width);
						bool redirected = false;
						for (auto *c : all_cells) {
							for (auto &conn : c->connections()) {
								if (!c->output(conn.first)) continue;
								RTLIL::SigSpec cs = conn.second;
								bool c_hit = false;
								for (int i = 0; i < GetSize(cs); ++i) {
									if (cs[i] == RTLIL::SigBit(w, msb)) {
										cs[i] = RTLIL::SigBit(nw, msb);
										c_hit = true;
										redirected = true;
									}
								}
								if (c_hit) c->setPort(conn.first, cs);
							}
						}
						for (auto &mc : mod->connections_) {
							for (int i = 0; i < GetSize(mc.first); ++i) {
								if (mc.first[i] == RTLIL::SigBit(w, msb)) {
									mc.first[i] = RTLIL::SigBit(nw, msb);
									redirected = true;
								}
							}
						}
						if (redirected) {
							mod->connect(RTLIL::SigBit(w, msb), RTLIL::S0);
							mutated = true;
							detail = "truncated MSB of output " + w->name.str();
							break;
						}
					}
				}
			} else if (kind == "rst_invert") {
				for (auto *c : all_cells) {
					if (c->type == ID($adff) || c->type == ID($aldff) || c->type == ID($adffe)) {
						bool pol = c->getParam(ID::ARST_POLARITY).as_bool();
						c->setParam(ID::ARST_POLARITY, RTLIL::Const(pol ? 0 : 1, 1));
						mutated = true;
						detail = "inverted ARST_POLARITY on " + c->name.str();
						break;
					} else if (c->type == ID($sdff) || c->type == ID($sdffe)) {
						bool pol = c->getParam(ID::SRST_POLARITY).as_bool();
						c->setParam(ID::SRST_POLARITY, RTLIL::Const(pol ? 0 : 1, 1));
						mutated = true;
						detail = "inverted SRST_POLARITY on " + c->name.str();
						break;
					} else if (c->type == ID($mux) || c->type == ID($_MUX_)) {
						RTLIL::Wire *ns = mod->addWire(NEW_ID, 1);
						mod->addNotGate(NEW_ID, c->getPort(ID::S)[0], ns);
						c->setPort(ID::S, ns);
						mutated = true;
						detail = "inverted select/reset polarity on mux " + c->name.str();
						break;
					}
				}
			} else if (kind == "drop_term") {
				for (auto *c : all_cells) {
					if (c->type == ID($add) || c->type == ID($or) || c->type == ID($xor) || c->type == ID($sub)) {
						int bw = GetSize(c->getPort(ID::B));
						c->setPort(ID::B, RTLIL::Const(0, bw));
						mutated = true;
						detail = "dropped B term (forced 0) on " + c->type.str();
						break;
					} else if (c->type == ID($and)) {
						int bw = GetSize(c->getPort(ID::B));
						c->setPort(ID::B, RTLIL::Const(RTLIL::S1, bw));
						mutated = true;
						detail = "dropped B term (forced ~0) on $and";
						break;
					}
				}
			} else {
				log_cmd_error("Unknown mutant kind '%s'.\n", kind.c_str());
			}

			// Fallback guarantee: invert LSB of first output if pattern absent
			if (!mutated) {
				for (auto *w : all_wires) {
					if (w->port_output && w->width >= 1) {
						RTLIL::Wire *nw = mod->addWire(NEW_ID, 1);
						bool hit = false;
						for (auto *c : all_cells) {
							for (auto &conn : c->connections()) {
								if (!c->output(conn.first)) continue;
								RTLIL::SigSpec cs = conn.second;
								bool c_hit = false;
								for (int i = 0; i < GetSize(cs); ++i) {
									if (cs[i] == RTLIL::SigBit(w, 0)) {
										cs[i] = RTLIL::SigBit(nw, 0);
										c_hit = true;
										hit = true;
									}
								}
								if (c_hit) c->setPort(conn.first, cs);
							}
						}
						for (auto &mc : mod->connections_) {
							for (int i = 0; i < GetSize(mc.first); ++i) {
								if (mc.first[i] == RTLIL::SigBit(w, 0)) {
									mc.first[i] = RTLIL::SigBit(nw, 0);
									hit = true;
								}
							}
						}
						if (hit) {
							mod->addNotGate(NEW_ID, nw, RTLIL::SigBit(w, 0));
							mutated = true;
							detail = "fallback inverted LSB of " + w->name.str();
							break;
						}
					}
				}
			}
			if (mutated) {
				auto &mon = get_or_install_monitor(design);
				mon.bump_module(mod);
				break;
			}
		}

		log("phoenix_mutate_fault [%s]: mutated=%s (%s)\n", kind.c_str(), mutated ? "true" : "false", detail.c_str());

		if (!report_json.empty()) {
			std::ostringstream oss;
			oss << "{\n"
			    << "  \"schema\": \"phoenix.yosys.mutate_fault.v1\",\n"
			    << "  \"kind\": \"" << json_escape(kind) << "\",\n"
			    << "  \"mutated\": " << (mutated ? "true" : "false") << ",\n"
			    << "  \"detail\": \"" << json_escape(detail) << "\"\n"
			    << "}\n";
			std::ofstream ofs(report_json, std::ios::binary | std::ios::trunc);
			if (!ofs) log_error("phoenix_mutate_fault: cannot write '%s'.\n", report_json.c_str());
			ofs << oss.str();
		}
	}
} PhoenixMutateFaultPass;

} // namespace

} // namespace Phoenix

YOSYS_NAMESPACE_END
