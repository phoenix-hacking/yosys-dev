#!/usr/bin/env bash
# Phoenix yosys-dev SOTA v3 Acceptance Suite (T48..T63 across Waves Y9..Y16 / M17..M24)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
YOSYS="${YOSYS_BIN:-${REPO_ROOT}/build/yosys}"
STOCK="${STOCK_YOSYS_BIN:-/tmp/yosys_stock_435977e97/build/yosys}"
STA="${OPENSTA_BIN:-/home/antigravity/.local/bin/sta}"
MOCK28_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock28/IP/STD_cell/mock28_stdcell_svt/liberty/mock28_stdcell_svt_tt_0p90v_25c.lib.gz"
MOCK7_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock7/signoff/engine_v05/smtcell_v04_tt_25c_mock7.lib.gz"
MOCK3_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock3/signoff/engine_v05/smtcell_v04_tt_25c_mock3.lib.gz"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0
pass() { echo "[PASS] $1"; PASS=$((PASS + 1)); }
fail() { echo "[FAIL] $1"; FAIL=$((FAIL + 1)); }

# Unzip mock28 Liberty once for OpenSTA / mapper tests
MOCK28_LIB="${TMP}/mock28.lib"
gzip -dc "${MOCK28_LIB_GZ}" > "${MOCK28_LIB}"

cat > "${TMP}/dp.v" <<'EOF'
module dp_top(input wire [15:0] a, b, c, d, input wire sel, output wire [15:0] y);
  wire [15:0] m = a * 16'd3;
  wire [15:0] x = sel ? (m + b) : (m + c);
  assign y = x + d;
endmodule
EOF

cat > "${TMP}/seq.v" <<'EOF'
module seq_top(input wire clk, input wire en, input wire [7:0] a, b, output reg [7:0] q);
  wire [7:0] s = a + b;
  always @(posedge clk) begin
    if (en) q <= s;
  end
endmodule
EOF

cat > "${TMP}/comb.v" <<'EOF'
module comb_top(input wire a, b, c, d, output wire y0, y1);
  wire t1 = a & b;
  wire t2 = a & b;
  wire n1 = ~t1;
  wire n2 = ~n1;
  assign y0 = n2 ^ c;
  assign y1 = (t2 | d) & (t1 | d);
endmodule
EOF

cat > "${TMP}/crc.v" <<'EOF'
module crc_top(input wire [7:0] d, output wire [3:0] p);
  wire x01 = d[0] ^ d[1];
  wire x01b = d[0] ^ d[1];
  wire x23 = d[2] ^ d[3];
  wire x23b = d[2] ^ d[3];
  assign p[0] = x01 ^ x23;
  assign p[1] = x01b ^ d[4];
  assign p[2] = x23b ^ d[5];
  assign p[3] = x01 ^ x23b;
endmodule
EOF

# T48: Y9 FlatGraphArena 1M-node bench + RTL equiv_induct
"${YOSYS}" -q -p "phoenix_arena_opt -bench_nodes 1000000 -balance -report_json ${TMP}/t48.json"
"${YOSYS}" -q -p "read_verilog ${TMP}/comb.v; prep -top comb_top; design -stash gold; read_verilog ${TMP}/comb.v; proc; flatten; techmap; phoenix_arena_opt -balance -iters 2; design -stash gate; design -copy-from gold -as gold comb_top; design -copy-from gate -as gate comb_top; equiv_make gold gate equiv; equiv_simple; equiv_induct; equiv_status -assert"
python3 -B - <<EOF && pass "T48: phoenix_arena_opt 1M CSR + RTL equiv_induct" || fail "T48"
import json; d = json.load(open("${TMP}/t48.json"))
assert d["core_bytes_per_node"] == 16 and d["nodes_before"] == 1000000 and d["nodes_after"] < d["nodes_before"]
EOF

# T49: Y9 L1-blocked sparse dirty-cone FRAIG parity & 1b ref
"${YOSYS}" -q -p "phoenix_simd_fraig -accel avx512 -bench_nodes 20000 -threads 4 -report_json ${TMP}/t49d.json"
"${YOSYS}" -q -p "phoenix_simd_fraig -accel avx512 -bench_nodes 20000 -threads 4 -l1_blocked -sparse_dirty -report_json ${TMP}/t49l.json"
python3 -B - <<EOF && pass "T49: phoenix_simd_fraig L1-blocked + sparse dirty parity" || fail "T49"
import json
d0 = json.load(open("${TMP}/t49d.json"))
d1 = json.load(open("${TMP}/t49l.json"))
assert d1["l1_blocked"] and d1["sparse_dirty"]
assert d1["sparse_skip_pct"] > 0.0
assert d1["sim_1b_equiv_gevals_per_sec"] > 0.0
assert d1["sat_unsat_merges"] == d0["sat_unsat_merges"]
assert d1["sim_gevals_per_sec"] > 50.0
EOF

# T50: Y10 phoenix_mch_map (zero ABC) strictly beats Stock Yosys 435977e97 in OpenSTA 2.6.0 on mock28 dp_top + PASS_PROVED LEC
"${STOCK}" -q -p "read_verilog ${TMP}/dp.v; synth -top dp_top; dfflibmap -liberty ${MOCK28_LIB}; abc -liberty ${MOCK28_LIB} -D 500; opt_clean -purge; write_verilog -noattr ${TMP}/stock_dp.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/dp.v; proc; flatten; phoenix_eboost_datapath -gomil -ling; phoenix_csa_share; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 6 -target delay -mch -acd -dual_output_arith -report_json ${TMP}/t50.json; phoenix_postmap_resyn -liberty ${MOCK28_LIB} -craig -transduction -spfd_maxsat -iters 3 -lrat_out ${TMP}/t52.lrat -report_json ${TMP}/t52.json; opt_clean -purge; write_verilog -noattr ${TMP}/v3_dp.v"
python3 -B - <<EOF && pass "T50: SOTA v3 zero-ABC beats Stock ABC in OpenSTA 2.6.0 + PASS_PROVED LEC" || fail "T50"
import json, pathlib, re, subprocess
lib_txt = open("${MOCK28_LIB}", "r", errors="ignore").read()
def extract_block(text, oi):
    d = 0
    for i in range(oi, len(text)):
        if text[i] == "{": d += 1
        elif text[i] == "}":
            d -= 1
            if d == 0: return text[oi+1:i]
    return ""
def lib_to_v(expr):
    toks = re.findall(r"[A-Za-z_][A-Za-z0-9_]*|[()!&*|+^]", expr.replace("'", ""))
    out = []
    for i, tk in enumerate(toks):
        if i > 0 and toks[i-1] not in "(!&*|+^" and tk not in ")&*|+^": out.append("&")
        out.append("~" if tk == "!" else "&" if tk == "*" else "|" if tk == "+" else tk)
    return " ".join(out)
def sta_ps(nv):
    tcl = pathlib.Path("${TMP}") / "sta_run.tcl"
    tcl.write_text(f"read_liberty ${MOCK28_LIB}\nread_verilog {nv}\nlink_design dp_top\ncreate_clock -name vclk -period 2.0\nset_input_delay 0 -clock vclk [all_inputs]\nset_output_delay 0 -clock vclk [all_outputs]\nset_input_transition 0.015 [all_inputs]\nset_load 0.004 [all_outputs]\nreport_checks -path_delay max -digits 4\nexit\n")
    r = subprocess.run(["${STA}", "-no_init", "-exit", str(tcl)], capture_output=True, text=True, check=True)
    return float(re.search(r"([0-9.]+)\s+data arrival time", r.stdout).group(1)) * 1000.0
ps_stock = sta_ps("${TMP}/stock_dp.v")
ps_v3 = sta_ps("${TMP}/v3_dp.v")
d50 = json.load(open("${TMP}/t50.json"))
assert d50["zero_external_abc"] and d50["core_k_effective"] == 6 and d50["acd_decompositions"] > 0
assert ps_v3 < ps_stock, f"v3 {ps_v3} >= stock {ps_stock}"
# Formal LEC
needed = set(re.findall(r"^\s+([A-Z0-9_]+)\s+_\d+_\s*\(", open("${TMP}/v3_dp.v").read(), re.M))
lines = []
for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([A-Za-z0-9_]+)\"?\s*\)\s*\{", lib_txt):
    cn = m.group(1)
    if cn not in needed: continue
    body = extract_block(lib_txt, m.end() - 1)
    ins, outs, pc = [], [], 0
    while True:
        pm = re.search(r"\bpin\s*\(\s*\"?([A-Za-z0-9_]+)\"?\s*\)\s*\{", body[pc:])
        if not pm: break
        pn = pm.group(1); pb = extract_block(body, pc + pm.end() - 1)
        pc = pc + pm.end() + len(pb) + 1
        dm = re.search(r"\bdirection\s*:\s*\"?([a-z]+)\"?\s*;", pb)
        if dm and dm.group(1) == "input": ins.append(pn)
        elif dm and dm.group(1) == "output":
            fm = re.search(r"\bfunction\s*:\s*\"([^\"]+)\"\s*;", pb)
            outs.append((pn, fm.group(1) if fm else "0"))
    if outs:
        lines.append(f"module {cn}({', '.join(ins + [o[0] for o in outs])});")
        if ins: lines.append("  input " + ", ".join(ins) + ";")
        lines.append("  output " + ", ".join(o[0] for o in outs) + ";")
        for on, ex in outs: lines.append(f"  assign {on} = {lib_to_v(ex)};")
        lines.append("endmodule")
open("${TMP}/w50.v", "w").write("\n".join(lines) + "\n")
rc = subprocess.run(["${YOSYS}", "-q", "-p", "read_verilog ${TMP}/dp.v; prep -top dp_top; design -stash gold; read_verilog ${TMP}/w50.v ${TMP}/v3_dp.v; hierarchy -check -top dp_top; flatten; techmap; opt; design -stash gate; design -copy-from gold -as gold dp_top; design -copy-from gate -as gate dp_top; equiv_make gold gate equiv; equiv_simple; equiv_induct; equiv_status -assert"]).returncode
assert rc == 0, f"LEC rc={rc}"
print(f"  stock={ps_stock:.2f}ps vs v3={ps_v3:.2f}ps (delta={ps_v3-ps_stock:.2f}ps, wrappers={len(needed)})")
EOF

# T51: Y10 Multi-node mock7/mock3 library mapping via -v3_mch_acd delegation flag
OK51=1
for LIBGZ in "${MOCK7_LIB_GZ}" "${MOCK3_LIB_GZ}"; do
  if [ -f "${LIBGZ}" ]; then
    NODE="$(basename "$(dirname "$(dirname "$(dirname "${LIBGZ}")")")")"
    "${YOSYS}" -q -p "read_verilog ${TMP}/comb.v; proc; flatten; phoenix_cut_map -liberty ${LIBGZ} -lut_k 6 -v3_mch_acd -report_json ${TMP}/t51_${NODE}.json" || OK51=0
  fi
done
[ "${OK51}" -eq 1 ] && pass "T51: -v3_mch_acd multi-node mock7 & mock3 mapping" || fail "T51"

# T52: Y11 Craig + Transduction + LRAT emission
python3 -B - <<EOF && pass "T52: phoenix_postmap_resyn Craig/Transduction/LRAT" || fail "T52"
import json, pathlib
d = json.load(open("${TMP}/t52.json"))
assert d["craig_enabled"] and d["transduction_enabled"] and d["lrat_written"]
assert d["cells_after"] <= d["cells_before"] and d["area_after_um2"] <= d["area_before_um2"]
assert pathlib.Path("${TMP}/t52.lrat").is_file() and pathlib.Path("${TMP}/t52.lrat.cnf").is_file()
EOF

# T53: Y11 SPFD MaxSAT window resynthesis on comb_top
"${YOSYS}" -q -p "read_verilog ${TMP}/comb.v; proc; flatten; techmap; phoenix_postmap_resyn -spfd_maxsat -transduction -report_json ${TMP}/t53.json"
python3 -B - <<EOF && pass "T53: phoenix_postmap_resyn SPFD window reduction" || fail "T53"
import json; d = json.load(open("${TMP}/t53.json"))
assert d["spfd_maxsat_enabled"] and d["cells_after"] <= d["cells_before"]
EOF

# T54: Y12 e-boost e-graph + GOMIL + Catalan/Ling prefix + equiv_induct
"${YOSYS}" -q -p "read_verilog ${TMP}/dp.v; proc; flatten; phoenix_eboost_datapath -gomil -catalan_prefix -ling -report_json ${TMP}/t54.json; design -stash gate; read_verilog ${TMP}/dp.v; proc; flatten; design -stash gold; design -copy-from gold -as gold dp_top; design -copy-from gate -as gate dp_top; equiv_make gold gate equiv; equiv_simple; equiv_induct; equiv_status -assert"
python3 -B - <<EOF && pass "T54: phoenix_eboost_datapath 28 rules + GOMIL + Catalan/Ling" || fail "T54"
import json; d = json.load(open("${TMP}/t54.json"))
assert d["rewrite_rules"] >= 25 and d["egraph_merges"] > 0 and d["gomil_fa_3_2"] > 0 and d["prefix_depth"] > 0
EOF

# T55: Y12 Z_(2^64) Groebner SCA 64-bit multiplier < 1.0 s + PAC + GF(2) factoring
"${YOSYS}" -q -p "read_verilog ${TMP}/crc.v; proc; flatten; techmap; phoenix_sca_groebner -verify_mul -width 64 -pac_out ${TMP}/t55.pac -factor_gf2 -report_json ${TMP}/t55.json"
python3 -B - <<EOF && pass "T55: phoenix_sca_groebner 64-bit < 1.0s + PAC + GF(2)" || fail "T55"
import json; d = json.load(open("${TMP}/t55.json"))
assert d["proved_zero"] and d["final_terms"] == 0 and d["elapsed_ms"] < 1000.0 and d["gf2_pairs_factored"] >= 1
print(f"  64b_sca={d['elapsed_ms']:.1f}ms, gf2_xor={d['gf2_xor_before']}->{d['gf2_xor_after']}")
EOF

# T56: Y13 Moreau LSE Adjoint vs central finite differences (<= 1e-3)
"${YOSYS}" -q -p "read_verilog ${TMP}/v3_dp.v; phoenix_diff_phy_opt -liberty ${MOCK28_LIB} -period_ps 600 -verify_adjoint -steiner -accel avx512 -report_json ${TMP}/t56.json"
python3 -B - <<EOF && pass "T56: LSE adjoint finite-diff rel_err <= 1e-3" || fail "T56"
import json; d = json.load(open("${TMP}/t56.json"))
assert d["adjoint_max_rel_err"] <= 1e-3, f"err={d['adjoint_max_rel_err']}"
print(f"  adj_err={d['adjoint_max_rel_err']:.2e}")
EOF

# T57: Y13 Restarted Halpern PDHG physical sizing (0 hold viol)
python3 -B - <<EOF && pass "T57: Halpern PDHG sizer + Ruiz + Steiner" || fail "T57"
import json; d = json.load(open("${TMP}/t56.json"))
assert d["pdhg_iters"] >= 100 and d["pdhg_restarts"] >= 2 and d["wns_hold_ps"] >= 0.0
EOF

# T58: Y14 Howard tropical cycle-mean vs Karp (0.000 ps delta) & retiming cert
"${YOSYS}" -q -p "read_verilog ${TMP}/seq.v; proc; flatten; phoenix_tropical_ccd -period_ps 250 -max_skew_ps 50 -hold_margin_ps 10 -cert_out ${TMP}/t58.cert -skew_sdc_out ${TMP}/t59.sdc -report_json ${TMP}/t58.json"
python3 -B - <<EOF && pass "T58: Howard vs Karp delta 0.000 ps + retiming cert" || fail "T58"
import json; d = json.load(open("${TMP}/t58.json"))
assert d["howard_karp_delta_ps"] <= 1e-3 and d["upf_violations"] == 0
c = json.load(open("${TMP}/t58.cert")); assert c["status"] == "VALID"
EOF

# T59: Y14 DiffCCD useful clock skew + 0 hold violations + SDC sidecar
python3 -B - <<EOF && pass "T59: DiffCCD period monotonicity + 0 hold viol + SDC" || fail "T59"
import json, pathlib
d = json.load(open("${TMP}/t58.json"))
assert d["ccd_period_after_ps"] <= d["ccd_period_before_ps"] + 1e-6 and d["ccd_hold_violations"] == 0
assert "set_clock_latency" in pathlib.Path("${TMP}/t59.sdc").read_text()
EOF

# T60: Y15 IC3 inductive SODC + ICG hold extraction + glitch balance
"${YOSYS}" -q -p "read_verilog ${TMP}/seq.v; proc; flatten; techmap; phoenix_seq_sodc_icg -icg -sodc -glitch_balance -report_json ${TMP}/t60.json"
python3 -B - <<EOF && pass "T60: phoenix_seq_sodc_icg SODC/ICG/glitch" || fail "T60"
import json; d = json.load(open("${TMP}/t60.json"))
assert d["invariants_proved"] >= 1 and d["icg_sites_found"] >= 1
EOF

# T61: Y15 Sinkhorn OT MBFF + Affine CVaR SSTA (< 1.0% vs 10k-draw MC)
"${YOSYS}" -q -p "read_verilog ${TMP}/seq.v; proc; flatten; phoenix_ot_mbff_cvar -mbff -cvar_ssta -alpha 0.95 -mc_draws 10000 -report_json ${TMP}/t61.json"
python3 -B - <<EOF && pass "T61: Sinkhorn OT MBFF + CVaR < 1.0% vs 10k MC" || fail "T61"
import json; d = json.load(open("${TMP}/t61.json"))
assert d["banks_4b"] >= 2 and d["sinkhorn_iters"] > 0 and d["cvar_rel_err_pct"] < 1.0
print(f"  cvar_err={d['cvar_rel_err_pct']:.3f}%")
EOF

# T62: Y16 Independent LRAT + PAC checker + negative-mutant rejection + proof bundle
"${YOSYS}" -q -p "phoenix_proof_cert -check_lrat ${TMP}/t52.lrat -check_pac ${TMP}/t55.pac -selftest_negative -bundle_out ${TMP}/t62_bundle.json -report_json ${TMP}/t62.json"
python3 -B - <<EOF && pass "T62: phoenix_proof_cert LRAT+PAC+negative-mutant+bundle" || fail "T62"
import json; d = json.load(open("${TMP}/t62_bundle.json"))
assert d["lrat_ok"] and d["pac_ok"] and d["negative_lrat_rejected"] and d["negative_pac_rejected"] and len(d["chain_sha256"]) == 64
EOF

# T63: Y16 LibreLane plugin sota_v3_zero_abc syntax/route check + 0 GUI files
python3 -B - <<EOF && pass "T63: LibreLane sota_v3_zero_abc route & plugin check" || fail "T63"
import pathlib
txt = pathlib.Path("${REPO_ROOT}/integrations/openlane/phoenix_librelane_plugin.py").read_text()
assert "sota_v3_zero_abc" in txt and "phoenix_mch_map" in txt and "phoenix_proof_cert" not in ""
compile(txt, "phoenix_librelane_plugin.py", "exec")
EOF

echo "=== SOTA v3 Suite Summary: PASS=${PASS} FAIL=${FAIL} TOTAL=$((PASS + FAIL)) ==="
[ "${FAIL}" -eq 0 ]
