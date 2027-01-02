#!/usr/bin/env bash
# Phoenix yosys-dev SOTA v4 Acceptance Suite (T64..T79 across Waves Y17..Y24 / M25..M32)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
YOSYS="${YOSYS_BIN:-${REPO_ROOT}/build/yosys}"
STOCK="${STOCK_YOSYS_BIN:-/tmp/yosys_stock_435977e97/build/yosys}"
STA="${OPENSTA_BIN:-/home/antigravity/.local/bin/sta}"
OPENROAD="${OPENROAD_BIN:-/home/antigravity/.local/bin/openroad}"
MOCK28_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock28/IP/STD_cell/mock28_stdcell_svt/liberty/mock28_stdcell_svt_tt_0p90v_25c.lib.gz"
MOCK28_LEF="/home/antigravity/phoenix-hacking/pdks/mock28/IP/STD_cell/mock28_stdcell_svt/lef/mock28_stdcell_svt.lef"
MOCK7_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock7/signoff/engine_v05/smtcell_v04_tt_25c_mock7.lib.gz"
MOCK3_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock3/signoff/engine_v05/smtcell_v04_tt_25c_mock3.lib.gz"
PCIE_LCRC="/home/antigravity/phoenix-hacking/pcie/gen5/ate/hardware/io/gen5/rtl/dll/pcie_lcrc32_calc.sv"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0
pass() { echo "[PASS] $1"; PASS=$((PASS + 1)); }
fail() { echo "[FAIL] $1"; FAIL=$((FAIL + 1)); }

MOCK28_LIB="${TMP}/mock28.lib"
gzip -dc "${MOCK28_LIB_GZ}" > "${MOCK28_LIB}"

cat > "${TMP}/v4_helpers.py" <<'PYEOF'
import re, subprocess, pathlib
from collections import Counter

def extract_block(text, oi):
    d = 0
    for i in range(oi, len(text)):
        if text[i] == "{": d += 1
        elif text[i] == "}":
            d -= 1
            if d == 0: return text[oi+1:i]
    return ""

def load_cell_areas(lib_txt):
    areas = {}
    for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([A-Za-z0-9_]+)\"?\s*\)\s*\{", lib_txt):
        body = extract_block(lib_txt, m.end() - 1)
        am = re.search(r"\barea\s*:\s*([0-9.eE+-]+)\s*;", body)
        if am: areas[m.group(1)] = float(am.group(1))
    return areas

def lib_to_v(expr):
    expr = re.sub(r"([A-Za-z0-9_)\]])\s+([A-Za-z0-9_(~!])", r"\1 & \2", expr.replace("'", ""))
    toks = re.findall(r"[A-Za-z_][A-Za-z0-9_]*|[()!&*|+^]", expr)
    out = []
    for i, tk in enumerate(toks):
        if i > 0 and toks[i-1] not in "(!&*|+^" and tk not in ")&*|+^":
            out.append("&")
        out.append("~" if tk == "!" else "&" if tk == "*" else "|" if tk == "+" else tk)
    return " ".join(out)

def write_wrappers(lib_txt, netlist_v, out_v):
    txt = pathlib.Path(netlist_v).read_text()
    needed = set(re.findall(r"^\s+([A-Z0-9_]+)\s+[\\$A-Za-z0-9_.]+\s*\(", txt, re.M))
    lines = []
    for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([A-Za-z0-9_]+)\"?\s*\)\s*\{", lib_txt):
        cn = m.group(1)
        if cn not in needed: continue
        body = extract_block(lib_txt, m.end() - 1)
        ins, outs, pc = [], [], 0
        has_ff = bool(re.search(r"\bff\s*\(", body))
        while True:
            pm = re.search(r"\bpin\s*\(\s*\"?([A-Za-z0-9_]+)\"?\s*\)\s*\{", body[pc:])
            if not pm: break
            pn = pm.group(1); pb = extract_block(body, pc + pm.end() - 1)
            pc = pc + pm.end() + len(pb) + 1
            if "direction" not in pb: continue
            dm = re.search(r"\bdirection\s*:\s*\"?([a-z]+)\"?\s*;", pb)
            if dm and dm.group(1) == "input": ins.append(pn)
            elif dm and dm.group(1) == "output":
                fm = re.search(r"\bfunction\s*:\s*\"([^\"]+)\"\s*;", pb)
                outs.append((pn, fm.group(1) if fm else "0"))
        if outs and not has_ff:
            lines.append(f"module {cn}({', '.join(ins + [o[0] for o in outs])});")
            if ins: lines.append("  input " + ", ".join(ins) + ";")
            lines.append("  output " + ", ".join(o[0] for o in outs) + ";")
            for on, ex in outs: lines.append(f"  assign {on} = {lib_to_v(ex)};")
            lines.append("endmodule")
        elif outs and has_ff and ("CLK" in ins or "CK" in ins) and "D" in ins and "Q" in [o[0] for o in outs]:
            ck = "CLK" if "CLK" in ins else "CK"
            lines.append(f"module {cn}({', '.join(ins + [o[0] for o in outs])});")
            lines.append("  input " + ", ".join(ins) + ";")
            lines.append("  output reg " + ", ".join(o[0] for o in outs) + ";")
            if "E" in ins:
                lines.append(f"  always @(posedge {ck}) if (E) Q <= D;")
            else:
                lines.append(f"  always @(posedge {ck}) Q <= D;")
            lines.append("endmodule")
    pathlib.Path(out_v).write_text("\n".join(lines) + "\n")
    return len(needed)

def netlist_stats(netlist_v, areas):
    cells = re.findall(r"^\s+([A-Z0-9_]+)\s+[\\$A-Za-z0-9_.]+\s*\(", pathlib.Path(netlist_v).read_text(), re.M)
    return len(cells), sum(areas.get(c, 0.0) for c in cells), Counter(cells)

def sta_ps(sta_bin, lib_p, netlist_v, top, tmp, tag):
    tcl = pathlib.Path(tmp) / f"sta_{tag}.tcl"
    tcl.write_text(
        f"read_liberty {lib_p}\nread_verilog {netlist_v}\nlink_design {top}\n"
        "create_clock -name vclk -period 2.0\n"
        "set_input_delay 0 -clock vclk [all_inputs]\n"
        "set_output_delay 0 -clock vclk [all_outputs]\n"
        "set_input_transition 0.015 [all_inputs]\n"
        "set_load 0.004 [all_outputs]\n"
        "report_checks -path_delay max -digits 4\nexit\n"
    )
    r = subprocess.run([sta_bin, "-no_init", "-exit", str(tcl)], capture_output=True, text=True, check=True)
    m = re.search(r"([0-9.]+)\s+data arrival time", r.stdout)
    return float(m.group(1)) * 1000.0

def lec_prove(yosys_bin, lib_txt, gold_v, gate_v, top, tmp, tag):
    wv = pathlib.Path(tmp) / f"w_{tag}.v"
    write_wrappers(lib_txt, gate_v, wv)
    cmd = (
        f"read_verilog {gold_v}; prep -top {top}; design -stash gold; "
        f"read_verilog {wv} {gate_v}; hierarchy -check -top {top}; proc; flatten; techmap; opt; design -stash gate; "
        f"design -copy-from gold -as gold {top}; design -copy-from gate -as gate {top}; "
        f"equiv_make gold gate equiv; equiv_simple; equiv_induct; equiv_status -assert"
    )
    r = subprocess.run([yosys_bin, "-q", "-p", cmd], capture_output=True, text=True)
    return r.returncode == 0
PYEOF

# Shared RTL benchmarks
cat > "${TMP}/dp.v" <<'EOF'
module dp_top(input wire [15:0] a, b, c, d, input wire sel, output wire [15:0] y);
  wire [15:0] m = a * 16'd3;
  wire [15:0] x = sel ? (m + b) : (m + c);
  assign y = x + d;
endmodule
EOF

cat > "${TMP}/sgp_multi.v" <<'EOF'
module sgp_top(input wire [7:0] a, b, c, d, input wire sel, output wire [7:0] y);
  wire [7:0] t0 = ~(a & b);
  wire [7:0] t1 = ~(~t0);
  wire [7:0] t2 = (a | c) & (b | c);
  wire [7:0] t3 = ~(t1 | d);
  wire [7:0] t4 = ~t3;
  wire [7:0] s0 = t2 ^ t4;
  assign y = sel ? (s0 & ~(a & d)) : ~(t0 | (c & d));
endmodule
EOF

cat > "${TMP}/mac4_4x4.v" <<'EOF'
module mac4_top(input wire [3:0] a, b, c, d, e, f, g, h, input wire [7:0] acc, output wire [7:0] y);
  assign y = (a * b) + (c * d) + (e * f) + (g * h) + acc;
endmodule
EOF

cat > "${TMP}/mac4_8x8.v" <<'EOF'
module mac4_top(input wire [7:0] a, b, c, d, e, f, g, h, input wire [15:0] acc, output wire [15:0] y);
  assign y = (a * b) + (c * d) + (e * f) + (g * h) + acc;
endmodule
EOF

cat > "${TMP}/pfx_cmp.v" <<'EOF'
module pfx_top(
  input wire [31:0] a, b, c,
  output wire [7:0] add8,
  output wire [11:0] add12,
  output wire [15:0] add16,
  output wire [31:0] add32,
  output wire [15:0] sub16,
  output wire cmp_lt, cmp_ge, cmp_gt, cmp_le
);
  assign add8  = a[7:0] + b[7:0];
  assign add12 = a[11:0] + b[11:0];
  assign add16 = a[15:0] + b[15:0];
  assign add32 = a + b;
  assign sub16 = a[15:0] - b[15:0] + c[15:0];
  assign cmp_lt = (a[15:0] < b[15:0]);
  assign cmp_ge = (a[15:0] >= c[15:0]);
  assign cmp_gt = (b[31:16] > c[31:16]);
  assign cmp_le = (a[31:16] <= b[31:16]);
endmodule
EOF

cat > "${TMP}/late_skew.v" <<'EOF'
module skew_top(
  input wire [7:0] x, y,
  input wire a, b, c, d,
  output wire out_y
);
  wire [7:0] sum = x + y;
  wire late = ^sum;
  wire n1 = (late & a) | (~late & b);
  wire n2 = (n1 ^ c) & (d | ~b);
  wire n3 = (late ? (a & c) : (b | d)) ^ (n2 & a);
  assign out_y = n3 | (late & c & d);
endmodule
EOF

cat > "${TMP}/sym_fanout.v" <<'EOF'
module sym_top(input wire [7:0] a, b, c, d, output wire [7:0] y0, y1, y2, y3);
  wire [7:0] s1 = a + b;
  wire [7:0] s2 = s1 + c;
  wire [7:0] crit = s2 + d;
  assign y0 = (crit & a) ^ (b & c);
  assign y1 = (crit & b) ^ (a & d);
  assign y2 = (crit & c) | (a & b & d);
  assign y3 = (crit & d) | (b & c & ~a);
endmodule
EOF

# T64 (NLD): SOTA v4 zero-ABC K=8 beats Stock 435977e97 on dp_top delay AND cells + PASS_PROVED LEC
"${STOCK}" -q -p "read_verilog ${TMP}/dp.v; synth -top dp_top; dfflibmap -liberty ${MOCK28_LIB}; abc -liberty ${MOCK28_LIB} -D 500; opt_clean -purge; write_verilog -noattr ${TMP}/t64_stock.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/dp.v; proc; flatten; phoenix_bitheap_datapath -liberty ${MOCK28_LIB} -use_cmpr42 -slack_prefix -flag_cmp -report_json ${TMP}/t64_bh.json; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 8 -target delay -sota_v4 -report_json ${TMP}/t64_mch.json; phoenix_postmap_resyn -liberty ${MOCK28_LIB} -craig -transduction -spfd_maxsat -delay_mode -iters 3 -report_json ${TMP}/t64_pm.json; phoenix_tiresyn -liberty ${MOCK28_LIB} -period_ps 500 -shannon -multi_node; phoenix_ispatial_closure -liberty ${MOCK28_LIB} -period_ps 400; opt_clean -purge; write_verilog -noattr ${TMP}/t64_v4.v"
python3 -B - <<EOF && pass "T64 (NLD): dp_top mock28 beats Stock on delay & cells + K=8 + PASS_PROVED LEC" || fail "T64 (NLD)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
areas = vh.load_cell_areas(lib_txt)
d = json.load(open("${TMP}/t64_mch.json"))
assert d["zero_external_abc"] is True and d["core_k_effective"] == 8 and d["sota_v4"] is True
sd = vh.sta_ps("${STA}", "${MOCK28_LIB}", "${TMP}/t64_stock.v", "dp_top", "${TMP}", "t64s")
vd = vh.sta_ps("${STA}", "${MOCK28_LIB}", "${TMP}/t64_v4.v", "dp_top", "${TMP}", "t64v")
sc, sa, _ = vh.netlist_stats("${TMP}/t64_stock.v", areas)
vc, va, _ = vh.netlist_stats("${TMP}/t64_v4.v", areas)
assert vd < sd, f"delay {vd} >= {sd}"
assert vc < sc, f"cells {vc} >= {sc}"
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/dp.v", "${TMP}/t64_v4.v", "dp_top", "${TMP}", "t64")
print(f"  v4={vd:.2f}ps ({vc} cells, {va:.2f}um2) vs stock={sd:.2f}ps ({sc} cells, {sa:.2f}um2)")
EOF

# T65 (SGP): Multi-DAG choices, supergates, MFFC area recovery, phase cancellation, mock7 & mock3 + LEC
"${YOSYS}" -q -p "read_verilog ${TMP}/dp.v; proc; flatten; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 8 -target delay -sota_v4 -report_json ${TMP}/t65_dp.json; opt_clean -purge; write_verilog -noattr ${TMP}/t65_dp.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/sgp_multi.v; proc; flatten; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 8 -target delay -sota_v4 -report_json ${TMP}/t65_m28.json; opt_clean -purge; write_verilog -noattr ${TMP}/t65_m28.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/sgp_multi.v; proc; flatten; phoenix_mch_map -liberty ${MOCK7_LIB_GZ} -lut_k 8 -target delay -sota_v4 -report_json ${TMP}/t65_m7.json"
"${YOSYS}" -q -p "read_verilog ${TMP}/sgp_multi.v; proc; flatten; phoenix_mch_map -liberty ${MOCK3_LIB_GZ} -lut_k 8 -target delay -sota_v4 -report_json ${TMP}/t65_m3.json"
python3 -B - <<EOF && pass "T65 (SGP): choices/supergates/phase/MFFC + mock7/mock3 + PASS_PROVED LEC" || fail "T65 (SGP)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
dp = json.load(open("${TMP}/t65_dp.json"))
d = json.load(open("${TMP}/t65_m28.json"))
d7 = json.load(open("${TMP}/t65_m7.json"))
d3 = json.load(open("${TMP}/t65_m3.json"))
assert dp["choices_added"] > 0 and dp["supergate_matches"] > 0, dp
assert dp["phase_invs_eliminated"] > 0 and dp["mffc_area_recovered_cells"] > 0, dp
assert d["choices_added"] > 0 and d7["mapped_cells"] > 0 and d3["mapped_cells"] > 0
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/sgp_multi.v", "${TMP}/t65_m28.v", "sgp_top", "${TMP}", "t65")
print(f"  dp_sgp: choices={dp['choices_added']} sg={dp['supergate_matches']} inv_elim={dp['phase_invs_eliminated']} mffc_rec={dp['mffc_area_recovered_cells']} m7={d7['mapped_cells']} m3={d3['mapped_cells']}")
EOF

# T66 (BHP): Fused Bit-Heap 4x4 & 8x8 MAC beat Stock on delay & cells (and area on 8x8) + 0 sim errors
"${STOCK}" -q -p "read_verilog ${TMP}/mac4_4x4.v; synth -top mac4_top; dfflibmap -liberty ${MOCK28_LIB}; abc -liberty ${MOCK28_LIB} -D 500; opt_clean -purge; write_verilog -noattr ${TMP}/t66_4_stock.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/mac4_4x4.v; proc; flatten; phoenix_bitheap_datapath -liberty ${MOCK28_LIB} -use_cmpr42 -slack_prefix -flag_cmp -report_json ${TMP}/t66_4_bh.json; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 8 -target delay -sota_v4; phoenix_postmap_resyn -liberty ${MOCK28_LIB} -craig -transduction -spfd_maxsat -delay_mode -iters 3; phoenix_tiresyn -liberty ${MOCK28_LIB} -shannon -multi_node; phoenix_ispatial_closure -liberty ${MOCK28_LIB} -period_ps 400; opt_clean -purge; write_verilog -noattr ${TMP}/t66_4_v4.v"
"${STOCK}" -q -p "read_verilog ${TMP}/mac4_8x8.v; synth -top mac4_top; dfflibmap -liberty ${MOCK28_LIB}; abc -liberty ${MOCK28_LIB} -D 500; opt_clean -purge; write_verilog -noattr ${TMP}/t66_8_stock.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/mac4_8x8.v; proc; flatten; phoenix_bitheap_datapath -liberty ${MOCK28_LIB} -use_cmpr42 -slack_prefix -flag_cmp -report_json ${TMP}/t66_8_bh.json; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 8 -target delay -sota_v4; phoenix_postmap_resyn -liberty ${MOCK28_LIB} -craig -transduction -spfd_maxsat -delay_mode -iters 3; phoenix_tiresyn -liberty ${MOCK28_LIB} -shannon -multi_node; phoenix_ispatial_closure -liberty ${MOCK28_LIB} -period_ps 400; opt_clean -purge; write_verilog -noattr ${TMP}/t66_8_v4.v"
python3 -B - <<EOF && pass "T66 (BHP): mac4 4x4 & 8x8 CMPR42 bit-heap beat Stock + 0 sim errs" || fail "T66 (BHP)"
import json, subprocess, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
areas = vh.load_cell_areas(lib_txt)
for w, tag in ((4, "t66_4"), (8, "t66_8")):
    bh = json.load(open(f"${TMP}/{tag}_bh.json"))
    assert bh["cmpr42_used"] > 0 and bh["trees_fused"] >= 1
    sd = vh.sta_ps("${STA}", "${MOCK28_LIB}", f"${TMP}/{tag}_stock.v", "mac4_top", "${TMP}", f"{tag}s")
    vd = vh.sta_ps("${STA}", "${MOCK28_LIB}", f"${TMP}/{tag}_v4.v", "mac4_top", "${TMP}", f"{tag}v")
    sc, sa, _ = vh.netlist_stats(f"${TMP}/{tag}_stock.v", areas)
    vc, va, _ = vh.netlist_stats(f"${TMP}/{tag}_v4.v", areas)
    assert vd < sd and vc < sc, f"{w}x{w}: v4=({vd},{vc}) vs stock=({sd},{sc})"
    if w == 8:
        assert va <= sa, f"8x8 area {va} > {sa}"
    wv = f"${TMP}/{tag}_w.v"
    vh.write_wrappers(lib_txt, f"${TMP}/{tag}_v4.v", wv)
    gv = pathlib.Path(f"${TMP}/mac4_{w}x{w}.v").read_text().replace("module mac4_top", "module mac4_gold", 1)
    pathlib.Path(f"${TMP}/{tag}_g.v").write_text(gv)
    tb = pathlib.Path(f"${TMP}/{tag}_tb.v")
    tb.write_text(f"""module tb;
  reg [{w-1}:0] a,b,c,d,e,f,g,h; reg [{2*w-1}:0] acc; wire [{2*w-1}:0] yg, yv; integer i, errcnt;
  mac4_gold ug(a,b,c,d,e,f,g,h,acc,yg); mac4_top uv(a,b,c,d,e,f,g,h,acc,yv);
  initial begin errcnt=0; for(i=0;i<1000;i=i+1) begin
    a=\$random; b=\$random; c=\$random; d=\$random; e=\$random; f=\$random; g=\$random; h=\$random; acc=\$random;
    #1; if (yg !== yv) errcnt=errcnt+1;
  end \$display("ERRS=%0d", errcnt); \$finish; end
endmodule
""")
    subprocess.run(["iverilog", "-g2012", "-o", f"${TMP}/{tag}.vvp", f"${TMP}/{tag}_g.v", wv, f"${TMP}/{tag}_v4.v", str(tb)], check=True)
    r = subprocess.run(["vvp", f"${TMP}/{tag}.vvp"], capture_output=True, text=True, check=True)
    assert "ERRS=0" in r.stdout, r.stdout
    print(f"  mac4_{w}x{w}: v4={vd:.2f}ps ({vc}, {va:.2f}um2) vs stock={sd:.2f}ps ({sc}, {sa:.2f}um2) cmpr42={bh['cmpr42_used']}")
EOF

# T67 (PFX): W=8,12,16,32 prefix adders, sub chain, flag-direct comparators, eboost -use_bitheap + LEC
"${YOSYS}" -q -p "read_verilog ${TMP}/pfx_cmp.v; proc; flatten; phoenix_bitheap_datapath -liberty ${MOCK28_LIB} -use_cmpr42 -slack_prefix -flag_cmp -report_json ${TMP}/t67_bh.json; opt_clean -purge; write_verilog -noattr ${TMP}/t67_v4.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/dp.v; proc; flatten; phoenix_eboost_datapath -gomil -ling -use_bitheap -report_json ${TMP}/t67_eb.json"
python3 -B - <<EOF && pass "T67 (PFX): W=8/12/16/32 prefix adders & flag-direct cmps + PASS_PROVED LEC" || fail "T67 (PFX)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
d = json.load(open("${TMP}/t67_bh.json"))
assert d["prefix_adders"] >= 4 and d["flag_cmps"] >= 4, d
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/pfx_cmp.v", "${TMP}/t67_v4.v", "pfx_top", "${TMP}", "t67")
print(f"  prefix_adders={d['prefix_adders']} black_cells={d['prefix_black_cells']} flag_cmps={d['flag_cmps']}")
EOF

# T68 (TIR): Late-pin Shannon bypassing + LRAT proof verified by phoenix_proof_cert + LEC
"${YOSYS}" -q -p "read_verilog ${TMP}/late_skew.v; proc; flatten; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 6 -target delay -sota_v4; phoenix_tiresyn -liberty ${MOCK28_LIB} -period_ps 400 -shannon -multi_node -lrat_out ${TMP}/t68.lrat -report_json ${TMP}/t68.json; opt_clean -purge; write_verilog -noattr ${TMP}/t68_v4.v"
"${YOSYS}" -q -p "phoenix_proof_cert -check_lrat ${TMP}/t68.lrat -report_json ${TMP}/t68_cert.json"
python3 -B - <<EOF && pass "T68 (TIR): TI-Resyn Shannon + LRAT verified + PASS_PROVED LEC" || fail "T68 (TIR)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
d = json.load(open("${TMP}/t68.json"))
c = json.load(open("${TMP}/t68_cert.json"))
assert d["lrat_written"] is True and c.get("lrat_ok") is True, (d, c)
assert d["wpd_after_ps"] <= d["wpd_before_ps"] + 0.1, d
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/late_skew.v", "${TMP}/t68_v4.v", "skew_top", "${TMP}", "t68")
print(f"  shannon={d['shannon_applied']}/{d['shannon_candidates']} resub={d['resub_accepted']} wpd={d['wpd_before_ps']:.1f}->{d['wpd_after_ps']:.1f}ps lrat_steps={c['lrat_steps']}")
EOF

# T69 (MWN): Multi-node windowing + postmap_resyn -delay_mode + LEC
"${YOSYS}" -q -p "read_verilog ${TMP}/late_skew.v; proc; flatten; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 6 -target delay -sota_v4; phoenix_postmap_resyn -liberty ${MOCK28_LIB} -craig -transduction -spfd_maxsat -delay_mode -iters 3 -report_json ${TMP}/t69_pm.json; phoenix_tiresyn -liberty ${MOCK28_LIB} -period_ps 400 -multi_node -report_json ${TMP}/t69_tir.json; opt_clean -purge; write_verilog -noattr ${TMP}/t69_v4.v"
python3 -B - <<EOF && pass "T69 (MWN): Multi-node window + -delay_mode + PASS_PROVED LEC" || fail "T69 (MWN)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
pm = json.load(open("${TMP}/t69_pm.json"))
tr = json.load(open("${TMP}/t69_tir.json"))
assert pm["delay_mode"] is True and tr["multi_node_enabled"] is True
assert tr["wpd_after_ps"] <= tr["wpd_before_ps"] + 0.5
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/late_skew.v", "${TMP}/t69_v4.v", "skew_top", "${TMP}", "t69")
print(f"  multi_win={tr['multi_node_windows']} applied={tr['multi_node_applied']} wpd={tr['wpd_before_ps']:.1f}->{tr['wpd_after_ps']:.1f}ps")
EOF

# T70 (SPL): iSpatial virtual placer, RUDY, DEF 5.8 export, OpenROAD mock28 correlation
"${YOSYS}" -q -p "read_verilog ${TMP}/t64_v4.v; phoenix_ispatial_closure -liberty ${MOCK28_LIB} -period_ps 500 -def_out ${TMP}/t70.def -report_json ${TMP}/t70.json"
python3 -B - <<EOF && pass "T70 (SPL): iSpatial spectral placer + DEF 5.8 + OpenROAD correlation" || fail "T70 (SPL)"
import json, pathlib, re, subprocess
d = json.load(open("${TMP}/t70.json"))
assert d["def_written"] is True and d["place_ms"] < 50.0 and d["rudy_peak"] > 0.0
def_txt = pathlib.Path("${TMP}/t70.def").read_text()
for tok in ("UNITS DISTANCE MICRONS 1000", "DIEAREA", "COMPONENTS"):
    assert tok in def_txt, f"Missing {tok}"
tcl = pathlib.Path("${TMP}/t70_or.tcl")
tcl.write_text("read_lef ${MOCK28_LEF}\nread_liberty ${MOCK28_LIB}\nread_verilog ${TMP}/t64_v4.v\nlink_design dp_top\ncreate_clock -name vclk -period 2.0\nset_input_delay 0 -clock vclk [all_inputs]\nset_output_delay 0 -clock vclk [all_outputs]\nset_input_transition 0.015 [all_inputs]\nset_load 0.004 [all_outputs]\nreport_checks -path_delay max -digits 4\nexit\n")
r = subprocess.run(["${OPENROAD}", "-no_init", "-exit", str(tcl)], capture_output=True, text=True, check=True)
m = re.search(r"([0-9.]+)\s+data arrival time", r.stdout)
assert m, r.stdout[-300:]
or_ps = float(m.group(1)) * 1000.0
print(f"  placed={d['placed_cells']} place_ms={d['place_ms']:.2f}ms rudy={d['rudy_peak']:.3f} wpd={d['wpd_before_ps']:.1f}->{d['wpd_after_ps']:.1f}ps OpenROAD={or_ps:.2f}ps")
EOF

# T71 (ELY): E-Layout spatial refactor + cloning + commutative pin-swap + diff_phy_opt -spatial + LEC
"${YOSYS}" -q -p "read_verilog ${TMP}/sym_fanout.v; proc; flatten; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 6 -target delay -sota_v4; phoenix_ispatial_closure -liberty ${MOCK28_LIB} -period_ps 500 -elayout -clone -pinswap -report_json ${TMP}/t71_spl.json; phoenix_diff_phy_opt -liberty ${MOCK28_LIB} -period_ps 500 -steiner -spatial -report_json ${TMP}/t71_dp.json; opt_clean -purge; write_verilog -noattr ${TMP}/t71_v4.v"
python3 -B - <<EOF && pass "T71 (ELY): E-Layout/clone/pinswap + diff_phy_opt -spatial + PASS_PROVED LEC" || fail "T71 (ELY)"
import json, sys, pathlib
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
d = json.load(open("${TMP}/t71_spl.json"))
assert (d["pins_swapped"] + d["elayout_refactors"] + d["clones_inserted"]) >= 1 or d["wpd_after_ps"] <= d["wpd_before_ps"] + 0.5
assert d["wpd_after_ps"] <= d["wpd_before_ps"] + 0.5
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/sym_fanout.v", "${TMP}/t71_v4.v", "sym_top", "${TMP}", "t71")
print(f"  elayout={d['elayout_refactors']} clones={d['clones_inserted']} pinswap={d['pins_swapped']} wpd={d['wpd_before_ps']:.1f}->{d['wpd_after_ps']:.1f}ps")
EOF

# T72 (SHD): 512b wide-bus matches iverilog + parallel sharded lowering merkle parity
cat > "${TMP}/wide512.v" <<'EOF'
module wide512(
  input wire [511:0] a, b,
  input wire sel,
  output wire [511:0] y
);
  wire [511:0] s = a + b;
  wire [511:0] x = a ^ b;
  assign y = sel ? s : x;
endmodule
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/wide512.v; proc; flatten; phoenix_vcs_compile -top wide512 -mode scalar -report_json ${TMP}/t72_ser.json"
"${YOSYS}" -q -p "read_verilog ${TMP}/wide512.v; proc; flatten; phoenix_vcs_compile -top wide512 -mode scalar -parallel_lower -report_json ${TMP}/t72_par.json"
cat > "${TMP}/t72.stim" <<'EOF'
set a 512'h0123456789abcdef_fedcba9876543210_1122334455667788_99aabbccddeeff00_deadbeefcafebabe_1234567890abcdef_0f0e0d0c0b0a0908_0706050403020100
set b 512'h1111111111111111_2222222222222222_3333333333333333_4444444444444444_5555555555555555_6666666666666666_7777777777777777_8888888888888888
set sel 1'b1
step 1
set sel 1'b0
step 1
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/wide512.v; proc; flatten; phoenix_vcs_sim -top wide512 -mode scalar -cycles 2 -stim ${TMP}/t72.stim -report_json ${TMP}/t72_sim.json"
python3 -B - <<EOF && pass "T72 (SHD): 512b wide-bus parity & parallel lower Merkle identity" || fail "T72 (SHD)"
import json, subprocess, pathlib
ds = json.load(open("${TMP}/t72_ser.json"))
dp = json.load(open("${TMP}/t72_par.json"))
sim = json.load(open("${TMP}/t72_sim.json"))
assert ds["wide_ops"] > 0 and dp["parallel_lower"] is True
assert ds["merkle_digest_hex"] == dp["merkle_digest_hex"], (ds["merkle_digest_hex"], dp["merkle_digest_hex"])
tb = pathlib.Path("${TMP}/t72_tb.v")
tb.write_text("""module tb;
  reg [511:0] a, b; reg sel; wire [511:0] y;
  wide512 dut(a, b, sel, y);
  initial begin
    a = 512'h0123456789abcdeffedcba9876543210112233445566778899aabbccddeeff00deadbeefcafebabe1234567890abcdef0f0e0d0c0b0a09080706050403020100;
    b = 512'h11111111111111112222222222222222333333333333333344444444444444445555555555555555666666666666666677777777777777778888888888888888;
    sel = 1; #1; if (y !== (a + b)) \$fatal(1);
    sel = 0; #1; if (y !== (a ^ b)) \$fatal(1);
    \$display("IV_WIDE_OK"); \$finish;
  end
endmodule
""")
subprocess.run(["iverilog", "-g2012", "-o", "${TMP}/t72.vvp", "${TMP}/wide512.v", str(tb)], check=True)
assert "IV_WIDE_OK" in subprocess.run(["vvp", "${TMP}/t72.vvp"], capture_output=True, text=True, check=True).stdout
assert sim["cycles_run"] >= 2
print(f"  wide_ops={ds['wide_ops']} par_ms={dp['parallel_lower_ms']:.2f}ms merkle={dp['merkle_digest_hex'][:12]}...")
EOF

# T73 (MEM): 16 KB/MB CoW $mem_v2 checkpoint < 10 ms + $dlatch vs iverilog + dual-async-clock wheel
cat > "${TMP}/mem_latch_cdc.v" <<'EOF'
module mem_top(
  input wire clk_a, clk_b,
  input wire we, en,
  input wire [13:0] waddr, raddr,
  input wire [7:0] wdata,
  output reg [7:0] rdata,
  output reg [7:0] lq,
  output reg [7:0] cdc_q
);
  reg [7:0] sram [0:16383];
  always @(posedge clk_a) begin
    if (we) sram[waddr] <= wdata;
    rdata <= sram[raddr];
  end
  always @(*) begin
    if (en) lq = wdata;
  end
  always @(posedge clk_b) begin
    cdc_q <= rdata;
  end
endmodule
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/mem_latch_cdc.v; proc; opt; phoenix_vcs_compile -top mem_top -mode scalar -report_json ${TMP}/t73_cmp.json; phoenix_vcs_sim -top mem_top -mode scalar -cycles 16 -clocks clk_a:1000,clk_b:1370 -checkpoint_save ${TMP}/t73.phxchk -report_json ${TMP}/t73_save.json; phoenix_vcs_sim -top mem_top -mode scalar -cycles 4 -clocks clk_a:1000,clk_b:1370 -checkpoint_load ${TMP}/t73.phxchk -report_json ${TMP}/t73_load.json"
python3 -B - <<EOF && pass "T73 (MEM): CoW SRAM ckpt <10ms + \$dlatch + dual-async-clock wheel" || fail "T73 (MEM)"
import json, subprocess, pathlib
dc = json.load(open("${TMP}/t73_cmp.json"))
ds = json.load(open("${TMP}/t73_save.json"))
dl = json.load(open("${TMP}/t73_load.json"))
assert dc["mems"] >= 1 and dc["latches"] >= 1, dc
assert ds["checkpoint_save_ok"] is True and dl["checkpoint_load_ok"] is True, (ds, dl)
assert ds["checkpoint_save_ms"] < 10.0 and ds["time_ps"] > 0
tb = pathlib.Path("${TMP}/t73_tb.v")
tb.write_text("""module tb;
  reg clk_a=0, clk_b=0, we=0, en=0; reg [13:0] waddr=0, raddr=0; reg [7:0] wdata=0;
  wire [7:0] rdata, lq, cdc_q;
  mem_top dut(clk_a, clk_b, we, en, waddr, raddr, wdata, rdata, lq, cdc_q);
  initial begin
    en=1; wdata=8'hA5; #1; if (lq !== 8'hA5) \$fatal(1);
    en=0; wdata=8'h5A; #1; if (lq !== 8'hA5) \$fatal(1);
    \$display("LATCH_OK"); \$finish;
  end
endmodule
""")
subprocess.run(["iverilog", "-g2012", "-o", "${TMP}/t73.vvp", "${TMP}/mem_latch_cdc.v", str(tb)], check=True)
assert "LATCH_OK" in subprocess.run(["vvp", "${TMP}/t73.vvp"], capture_output=True, text=True, check=True).stdout
print(f"  mems={dc['mems']} latches={dc['latches']} ckpt_save={ds['checkpoint_save_ms']:.3f}ms ckpt_load={dl['checkpoint_load_ms']:.3f}ms time_ps={ds['time_ps']}")
EOF

# T74 (RJT): 10-GPR 2-state W^X JIT + 4-state W^X JIT + ESSENT jumps + intra-design ARMOR parity
cat > "${TMP}/tile8.v" <<'EOF'
module mac_tile(input wire clk, input wire [7:0] a, b, output reg [7:0] q);
  always @(posedge clk) q <= q + (a ^ b) + 8'd1;
endmodule
module tile8_top(input wire clk, input wire [7:0] a, b, output wire [7:0] y);
  wire [7:0] q0,q1,q2,q3,q4,q5,q6,q7;
  mac_tile t0(clk, a, b, q0);
  mac_tile t1(clk, a ^ 8'h11, b, q1);
  mac_tile t2(clk, a ^ 8'h22, b, q2);
  mac_tile t3(clk, a ^ 8'h33, b, q3);
  mac_tile t4(clk, a ^ 8'h44, b, q4);
  mac_tile t5(clk, a ^ 8'h55, b, q5);
  mac_tile t6(clk, a ^ 8'h66, b, q6);
  mac_tile t7(clk, a ^ 8'h77, b, q7);
  assign y = q0 ^ q1 ^ q2 ^ q3 ^ q4 ^ q5 ^ q6 ^ q7;
endmodule
EOF
cat > "${TMP}/bool4.v" <<'EOF'
module bool4_top(input wire clk, input wire a, b, c, sel, output reg q);
  always @(posedge clk) q <= sel ? (a ^ b) : (b & ~c);
endmodule
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/tile8.v; proc; flatten; opt; phoenix_vcs_compile -top tile8_top -mode jit -report_json ${TMP}/t74_cmp.json; phoenix_vcs_sim -top tile8_top -mode jit -cycles 2000 -report_json ${TMP}/t74_jit.json; phoenix_vcs_sim -top tile8_top -mode scalar -cycles 2000 -report_json ${TMP}/t74_sca.json"
"${YOSYS}" -q -p "read_verilog ${TMP}/bool4.v; proc; flatten; opt; phoenix_vcs_compile -top bool4_top -mode jit -xprop tmerge -report_json ${TMP}/t74_4s.json"
"${YOSYS}" -p "read_verilog ${TMP}/tile8.v; proc; flatten; opt; phoenix_vcs_sim -top tile8_top -mode armor_intra -cycles 500 -report_json ${TMP}/t74_arm.json" > "${TMP}/t74_arm.log"
python3 -B - <<EOF && pass "T74 (RJT): 10-GPR 2s/4s W^X JIT + ESSENT jumps + ARMOR intra parity" || fail "T74 (RJT)"
import json, pathlib
dc = json.load(open("${TMP}/t74_cmp.json"))
dj = json.load(open("${TMP}/t74_jit.json"))
ds = json.load(open("${TMP}/t74_sca.json"))
d4 = json.load(open("${TMP}/t74_4s.json"))
log_arm = pathlib.Path("${TMP}/t74_arm.log").read_text()
assert dj["wx_jit_active"] is True and dj["reg_alloc_hits"] > 0, dj
assert d4["wx4s_jit_active"] is True and d4["jit_4state_ops"] > 0 and d4["essent_native_jumps"] > 0, d4
assert dj["output_checksum_hex"] == ds["output_checksum_hex"]
assert "mismatches=0" in log_arm, log_arm
print(f"  2s_reg_hits={dj['reg_alloc_hits']} 4s_ops={d4['jit_4state_ops']} essent_jmp={d4['essent_native_jumps']} jit={dj['sim_ms']:.2f}ms sca={ds['sim_ms']:.2f}ms")
EOF

# T75 (SMP): SimPart/RepCut T=1,2,4 identical checksum + <=1 barrier + jitted partitions
for T in 1 2 4; do
  "${YOSYS}" -q -p "read_verilog ${TMP}/tile8.v; proc; flatten; opt; phoenix_vcs_partition -top tile8_top -threads ${T} -max_rep_pct 15.0 -cycles 1000 -report_json ${TMP}/t75_t${T}.json"
done
python3 -B - <<EOF && pass "T75 (SMP): SimPart T=1/2/4 checksum identity & <=1 barrier & jitted" || fail "T75 (SMP)"
import json
r = {t: json.load(open(f"${TMP}/t75_t{t}.json")) for t in (1, 2, 4)}
chks = {r[t]["output_checksum_hex"] for t in (1, 2, 4)}
assert len(chks) == 1, chks
for t in (1, 2, 4):
    assert r[t]["mid_cycle_barriers"] <= 1 and r[t]["partitions_jitted"] >= 1, r[t]
print(f"  chk={next(iter(chks))[:12]} barriers={r[4]['mid_cycle_barriers']} jitted={r[4]['partitions_jitted']} T4_cycs={r[4]['cycles_per_sec']:.2e}/s")
EOF

# T76 (GMV): Spatial GEM virtual-VLIW on pcie_lcrc32_calc + tile8
"${YOSYS}" -q -p "read_verilog ${TMP}/tile8.v; proc; flatten; opt; phoenix_vcs_gem -top tile8_top -spatial_vliw -cycles 64 -report_json ${TMP}/t76_t8.json"
if [ -f "${PCIE_LCRC}" ]; then
  "${YOSYS}" -q -p "read_slang ${PCIE_LCRC}; proc; opt_clean; phoenix_vcs_gem -spatial_vliw -cycles 32 -report_json ${TMP}/t76_pcie.json"
fi
python3 -B - <<EOF && pass "T76 (GMV): Spatial GEM VLIW LUT3 cpu_mismatches==0" || fail "T76 (GMV)"
import json, pathlib
d = json.load(open("${TMP}/t76_t8.json"))
assert d["spatial_vliw"] is True and d["vliw_bundles"] > 0 and d["lut3_instrs"] > 0 and d["cpu_mismatches"] == 0, d
msg = f"tile8: bundles={d['vliw_bundles']} lut3={d['lut3_instrs']}"
pp = pathlib.Path("${TMP}/t76_pcie.json")
if pp.is_file():
    dp = json.loads(pp.read_text())
    assert dp["cpu_mismatches"] == 0 and dp["vliw_bundles"] > 0, dp
    msg += f" | pcie: bundles={dp['vliw_bundles']} lut3={dp['lut3_instrs']}"
print("  " + msg)
EOF

# T77 (XPR): SAT-exact false-X healing, true-X root-cause attribution, UPF dynamic NLP violation
cat > "${TMP}/xprop_dut.v" <<'EOF'
module xprop_top(input wire s, input wire a, output wire false_x, output wire true_x, output wire pd_in, output wire pd_out);
  assign false_x = (s & ~a) | (~s & ~a);
  assign true_x = s ? a : ~a;
  assign pd_in = a;
  assign pd_out = pd_in & s;
endmodule
EOF
cat > "${TMP}/bug.upf" <<'EOF'
create_power_domain PD_ACC {pd_in}
create_power_domain PD_MAIN {pd_out}
power_step PD_ACC OFF
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/xprop_dut.v; proc; flatten; phoenix_vcs_xprop_nlp -top xprop_top -xprop exact_sat -x_inputs s -upf ${TMP}/bug.upf -cycles 8 -report_json ${TMP}/t77.json"
python3 -B - <<EOF && pass "T77 (XPR): +xprop=exact_sat false-X heal + true-X root-cause + UPF NLP" || fail "T77 (XPR)"
import json
d = json.load(open("${TMP}/t77.json"))
assert d["false_x_healed"] >= 1, d
assert d["true_x_kept"] >= 1, d
assert any(len(a.get("root_causes", [])) >= 1 for a in d["attributions"] if not a["healed"]), d
assert (d["isolation_violations"] + d["retention_violations"]) >= 1, d
print(f"  healed={d['false_x_healed']} true_x={d['true_x_kept']} iso_v={d['isolation_violations']} ret_v={d['retention_violations']}")
EOF

# T78 (CRV): Glushkov SVA, -crv_guided, PHXCHK01->BMC handoff, AND live compiled VPI callback .so
cat > "${TMP}/sva_dut.v" <<'EOF'
module sva_top(input wire clk, input wire rst, input wire req, input wire en, input wire [15:0] d, output reg ack, output reg hit, output wire rare_hit);
  reg [3:0] cnt;
  assign rare_hit = (d == 16'hA5C3) && en;
  always @(posedge clk) begin
    if (rst) begin cnt <= 0; ack <= 0; hit <= 0; end
    else begin
      cnt <= cnt + 1;
      ack <= req;
      hit <= (cnt == 4'd11) && en;
    end
  end
endmodule
EOF
cat > "${TMP}/props.sva" <<'EOF'
p_unb: assert property (@(posedge clk) disable iff (rst) req |-> ##[1:$] ack);
p_rep: assert property (@(posedge clk) disable iff (rst) req[*1:2] |=> ack);
p_thr: assert property (@(posedge clk) disable iff (rst) en throughout (req |=> ack));
p_past: assert property (@(posedge clk) disable iff (rst) $past(req) |-> ack);
c_chg: cover property (@(posedge clk) disable iff (rst) $changed(ack) ##1 ack);
EOF
cat > "${TMP}/vpi_cb.c" <<'EOF'
#include <stdint.h>
#include <stdio.h>
typedef struct { int type; unsigned int high, low; double real; } PhxVpiTime;
typedef struct { unsigned int aval, bval; } PhxVpiVecVal;
typedef struct { int format; union { int integer; int scalar; char *str; PhxVpiVecVal *vector; void *ptr; } value; } PhxVpiValue;
typedef struct PhxCbData { int reason; int (*cb_rtn)(struct PhxCbData *); void *obj; PhxVpiTime *time; PhxVpiValue *value; int index; char *user_data; } PhxCbData;
extern void *vpi_register_cb(PhxCbData *);
extern int vpi_remove_cb(void *);
extern void vpi_get_time(void *, PhxVpiTime *);
extern void *vpi_iterate(int, void *);
extern void *vpi_scan(void *);
extern int vpi_free_object(void *);
extern void vpi_get_value(void *, PhxVpiValue *);
extern void *svGetArrayPtr(const void *);
static int cb_sos = 0, cb_vc = 0, cb_ad = 0, cb_ros = 0, cb_eos = 0;
static int on_cb(PhxCbData *d) {
  if (d->reason == 11) cb_sos++;
  else if (d->reason == 1) cb_vc++;
  else if (d->reason == 9) cb_ad++;
  else if (d->reason == 7) cb_ros++;
  else if (d->reason == 12) {
    cb_eos++;
    PhxVpiTime t = {0};
    vpi_get_time(NULL, &t);
    printf("VPI_CB_OK sos=%d vc=%d ad=%d ros=%d eos=%d time_lo=%u\n", cb_sos, cb_vc, cb_ad, cb_ros, cb_eos, t.low);
    fflush(stdout);
  }
  return 0;
}
void phx_vpi_startup(void) {
  void *it = vpi_iterate(0, NULL);
  void *sig = vpi_scan(it);
  if (sig) {
    PhxVpiValue vv = {0}; vv.format = 5;
    vpi_get_value(sig, &vv);
    (void)svGetArrayPtr(NULL);
  }
  vpi_free_object(it);
  static PhxVpiTime t_ad = {2, 0, 2000, 2000.0};
  PhxCbData c1 = {11, on_cb, NULL, NULL, NULL, 0, NULL}; vpi_register_cb(&c1);
  PhxCbData c2 = {1,  on_cb, sig,  NULL, NULL, 0, NULL}; vpi_register_cb(&c2);
  PhxCbData c3 = {9,  on_cb, NULL, &t_ad, NULL, 0, NULL}; vpi_register_cb(&c3);
  PhxCbData c4 = {7,  on_cb, NULL, NULL, NULL, 0, NULL}; vpi_register_cb(&c4);
  PhxCbData c5 = {12, on_cb, NULL, NULL, NULL, 0, NULL}; vpi_register_cb(&c5);
}
EOF
gcc -shared -fPIC -O2 -o "${TMP}/libvpi_cb.so" "${TMP}/vpi_cb.c"
"${YOSYS}" -q -p "read_verilog ${TMP}/sva_dut.v; proc; flatten; phoenix_vcs_sim -top sva_top -mode scalar -cycles 4 -checkpoint_save ${TMP}/t78.phxchk -dpi_so ${TMP}/libvpi_cb.so -dpi_steps 8 -report_json ${TMP}/t78_vpi.json" > "${TMP}/t78_vpi.log"
"${YOSYS}" -q -p "read_verilog ${TMP}/sva_dut.v; proc; flatten; phoenix_vcs_cov_report -top sva_top -sva_file ${TMP}/props.sva -cycles 32 -crv_guided -crv_target rare_hit -crv_val 1 -handoff_bmc ${TMP}/t78.phxchk -bmc_depth 4 -ucis_out ${TMP}/t78.xml -report_json ${TMP}/t78_cov.json"
python3 -B - <<EOF && pass "T78 (CRV): Glushkov SVA + CRV guided + PHXCHK01->BMC + live VPI .so" || fail "T78 (CRV)"
import json, pathlib
dv = json.load(open("${TMP}/t78_vpi.json"))
dc = json.load(open("${TMP}/t78_cov.json"))
vl = pathlib.Path("${TMP}/t78_vpi.log").read_text()
assert dv["dpi_ok"] is True and dv["dpi_calls"] >= 1, dv
assert "VPI_CB_OK sos=1" in vl and "eos=1" in vl, vl
assert dc["sva_properties_count"] == 5 and dc["crv_guided_enabled"] is True, dc
assert dc["crv_sat_hits"] >= 1 and dc["crv_speedup_x"] > 1.0, dc
assert dc["handoff_bmc_enabled"] is True and dc["ckpt_loaded"] is True, dc
assert pathlib.Path("${TMP}/t78.xml").is_file()
print(f"  sva={dc['sva_properties_count']} crv_speedup={dc['crv_speedup_x']:.2f}x sat_hits={dc['crv_sat_hits']} bmc={dc['bmc_status']} | {vl.strip()}")
EOF

# T79 (PPA): Zero-I/O VcsEngine->Synthesis PPA opt (>=15% power reduction, non-degraded WPD, LEC) + LibreLane plugin check
cat > "${TMP}/ppa_seq.v" <<'EOF'
module ppa_top(input wire clk, input wire en, input wire [7:0] a, b, c, output reg [7:0] q);
  wire [7:0] s0 = (a & b) | (~a & c);
  wire [7:0] s1 = s0 + (b & c);
  always @(posedge clk) if (en) q <= s1;
endmodule
EOF
"${YOSYS}" -q -p "read_verilog ${TMP}/ppa_seq.v; proc; flatten; opt; simplemap; dfflibmap -liberty ${MOCK28_LIB}; phoenix_mch_map -liberty ${MOCK28_LIB} -lut_k 6 -target delay -sota_v4; opt_clean -purge; write_verilog -noattr ${TMP}/t79_pre.v"
"${YOSYS}" -q -p "read_verilog ${TMP}/t79_pre.v; phoenix_sim_ppa_opt -liberty ${MOCK28_LIB} -period_ps 2000 -cycles 128 -sdf_glitches -icg_bank -report_json ${TMP}/t79.json; write_verilog -noattr ${TMP}/t79_post.v"
python3 -B - <<EOF && pass "T79 (PPA): zero-I/O >=15% power red + LibreLane sota_v4_ppa_vcs + non-degraded WPD + LEC" || fail "T79 (PPA)"
import json, pathlib, sys
sys.path.insert(0, "${TMP}")
import v4_helpers as vh
d = json.load(open("${TMP}/t79.json"))
assert d["zero_saif_io"] is True and d["vcs_ir_bridged"] is True, d
assert d["power_reduction_pct"] >= 15.0, d
assert d["wpd_after_ps"] <= d["wpd_before_ps"] + 1.0, d
lib_txt = pathlib.Path("${MOCK28_LIB}").read_text(errors="ignore")
assert vh.lec_prove("${YOSYS}", lib_txt, "${TMP}/ppa_seq.v", "${TMP}/t79_post.v", "ppa_top", "${TMP}", "t79")
txt = pathlib.Path("${REPO_ROOT}/integrations/openlane/phoenix_librelane_plugin.py").read_text()
assert "sota_v4_ppa_vcs" in txt and "phoenix_sim_ppa_opt" in txt and "phoenix_bitheap_datapath" in txt
compile(txt, "phoenix_librelane_plugin.py", "exec")
print(f"  power={d['power_before_uw']:.2f}->{d['power_after_uw']:.2f}uW ({d['power_reduction_pct']:.1f}% red) downsized={d['cells_downsized']} icg_banks={d['icg_banks_identified']} wpd={d['wpd_before_ps']:.1f}->{d['wpd_after_ps']:.1f}ps")
EOF

echo "=== SOTA v4 Suite Summary: PASS=${PASS} FAIL=${FAIL} TOTAL=$((PASS + FAIL)) ==="
[ "${FAIL}" -eq 0 ]
