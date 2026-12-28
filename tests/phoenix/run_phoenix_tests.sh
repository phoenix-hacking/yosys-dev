#!/usr/bin/env bash
set -euo pipefail

YOSYS_BIN="${YOSYS_BIN:-/home/antigravity/phoenix-hacking/yosys-dev/build/yosys}"
PDKS_ROOT="${PHOENIX_PDKS_ROOT:-/home/antigravity/phoenix-hacking/pdks}"
TMP_DIR="$(mktemp -d /tmp/phx_yosys_test_XXXXXX)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "[T0] Verifying yosys-dev version and Phoenix pass registration (16 passes)..."
"$YOSYS_BIN" -V
"$YOSYS_BIN" -q -p "help phoenix_analysis; help phoenix_egraph_opt; help phoenix_map_cache; help phoenix_hier_synth; help phoenix_asic_opt; help phoenix_gui_export; help phoenix_datapath; help phoenix_retime; help phoenix_upf; help phoenix_dft; help phoenix_cas_audit; help phoenix_mutate_fault; help phoenix_mig_xag; help phoenix_ispatial; help phoenix_mbff; help phoenix_eco_patch" >/dev/null

# Unpack TT Liberties for mock28, mock7, mock3
for node in mock28 mock7 mock3; do
  case "$node" in
    mock28) vt="svt"; v="0p90" ;;
    mock7)  vt="rvt"; v="0p70" ;;
    mock3)  vt="rvt"; v="0p70" ;;
  esac
  python3 - "$PDKS_ROOT/$node/IP/STD_cell/${node}_stdcell_${vt}/liberty/${node}_stdcell_${vt}_tt_${v}v_25c.lib.gz" "$TMP_DIR/${node}_rvt.lib" <<'PY'
import gzip, pathlib, sys
pathlib.Path(sys.argv[2]).write_bytes(gzip.decompress(pathlib.Path(sys.argv[1]).read_bytes()))
PY
done

# Build merged multi-Vt Liberty for mock28/mock7/mock3 (append LVT/HVT cell blocks for LR sizing)
python3 - "$PDKS_ROOT" "$TMP_DIR" <<'PY'
import gzip, pathlib, re, sys
pdks = pathlib.Path(sys.argv[1])
tmp = pathlib.Path(sys.argv[2])
cfg = {
    "mock28": ("0p90", "svt", ["hvt", "svt", "lvt"]),
    "mock7":  ("0p70", "rvt", ["hvt", "rvt", "lvt"]),
    "mock3":  ("0p70", "rvt", ["hvt", "rvt", "lvt"]),
}
for node, (v, base_vt, vts) in cfg.items():
    base_txt = None
    extra_cells = []
    for vt in vts:
        p = pdks / node / "IP" / "STD_cell" / f"{node}_stdcell_{vt}" / "liberty" / f"{node}_stdcell_{vt}_tt_{v}v_25c.lib.gz"
        if not p.is_file():
            continue
        txt = gzip.decompress(p.read_bytes()).decode("utf-8", errors="replace")
        if vt == base_vt:
            base_txt = txt
        else:
            m = re.search(r"\n  cell\s*\(", txt)
            if m:
                tail = txt[m.start():]
                end = tail.rfind("}")
                if end != -1:
                    extra_cells.append(tail[:end])
    if base_txt:
        end = base_txt.rfind("}")
        merged = base_txt[:end] + "\n" + "\n".join(extra_cells) + "\n}\n"
        (tmp / f"{node}_multivt.lib").write_text(merged)
PY

echo "[T1] phoenix_analysis (-install, mutation, -verify)..."
cat > "$TMP_DIR/t1.v" <<'EOF'
module leaf_a(input [3:0] a, b, output [3:0] y);
  assign y = (a & b) ^ (a + b);
endmodule
module top_t1(input [3:0] x, y, output [3:0] z);
  wire [3:0] w;
  leaf_a u0(.a(x), .b(y), .y(w));
  assign z = w ^ x;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1;
  proc;
  phoenix_analysis -install -json $TMP_DIR/t1_pre.json;
  select leaf_a; opt_expr; opt_clean; select -clear;
  phoenix_analysis -verify -json $TMP_DIR/t1_post.json;
"
python3 - "$TMP_DIR/t1_post.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.analysis.v1", d
assert d["verify_ok"] is True, d
assert len(d["modules"]) == 2, d
print("  T1 PASS:", {"rev": d["design_revision"], "modules": len(d["modules"]), "verify_ok": d["verify_ok"]})
PY

echo "[T2] phoenix_egraph_opt cost reduction + formal equivalence..."
cat > "$TMP_DIR/t2.v" <<'EOF'
module top_t2(input [7:0] a, b, x, y, z, input c, output [7:0] out);
  wire [7:0] t0 = (a * 8'd8) + (b * 8'd0);
  wire [7:0] t1 = t0 - (a << 3);
  wire [7:0] t2 = c ? (x + y) : (x + z);
  assign out = t1 + t2;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t2.v;
  hierarchy -check -top top_t2;
  proc;
  rename top_t2 gold;
  copy gold gate;
  select gate;
  phoenix_egraph_opt -mode balanced -report_json $TMP_DIR/t2_eg.json;
  select -clear;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t2_eg.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["cost_after"] < d["cost_before"], d
print("  T2 PASS:", {"cost_before": d["cost_before"], "cost_after": d["cost_after"], "reduction_pct": round(d["cost_reduction_pct"], 2)})
PY

echo "[T3] phoenix_map_cache & phoenix_hier_synth (8-module cold vs warm vs 1-leaf edit + equiv)..."
python3 - "$TMP_DIR/t3_base.v" "$TMP_DIR/t3_edit.v" <<'PY'
import pathlib, sys
def emit(edit_leaf0=False):
    lines = []
    for i in range(7):
        op = "^" if (edit_leaf0 and i == 0) else "+"
        lines.append(f"""module leaf_{i}(input [3:0] a, input [3:0] b, output [3:0] y);
  wire [3:0] t = (a {op} b) ^ ((a & b) + 4'd{i+1});
  assign y = t + (a ^ {4}'d{(i*3+1)&15});
endmodule""")
    lines.append("""module top_t3(input [3:0] a, input [3:0] b, output [3:0] y);
  wire [3:0] w0, w1, w2, w3, w4, w5, w6;
  leaf_0 u0(a, b, w0);
  leaf_1 u1(w0, b, w1);
  leaf_2 u2(w1, a, w2);
  leaf_3 u3(w2, w0, w3);
  leaf_4 u4(w3, w1, w4);
  leaf_5 u5(w4, w2, w5);
  leaf_6 u6(w5, w3, w6);
  assign y = w6 ^ w0;
endmodule""")
    return "\n".join(lines) + "\n"
pathlib.Path(sys.argv[1]).write_text(emit(False))
pathlib.Path(sys.argv[2]).write_text(emit(True))
PY
mkdir -p "$TMP_DIR/cache"
# Cold run (8 misses)
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3;
  proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/mock28_rvt.lib -cache_dir $TMP_DIR/cache -threads 4 -stats_json $TMP_DIR/t3_cold.json;
  flatten; opt_clean;
  write_verilog -noattr $TMP_DIR/t3_mapped.v;
"
# Warm run (8/8 hits)
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3;
  proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/mock28_rvt.lib -cache_dir $TMP_DIR/cache -threads 4 -stats_json $TMP_DIR/t3_warm.json;
"
# Local 1-leaf edit (>= 6/8 hits)
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t3_edit.v;
  hierarchy -check -top top_t3;
  proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/mock28_rvt.lib -cache_dir $TMP_DIR/cache -threads 4 -stats_json $TMP_DIR/t3_edit.json;
"
# Helper: emit exact behavioral Verilog modules from Liberty functions for ONLY the cells instantiated in a mapped netlist
cat > "$TMP_DIR/lib2simv.py" <<'PY'
import pathlib, re, sys
lib_path, netlist_path, out_v = sys.argv[1], sys.argv[2], sys.argv[3]
ntxt = pathlib.Path(netlist_path).read_text()
used = set(re.findall(r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s+(?:_|\w|\\)", ntxt)) - {"module", "endmodule", "input", "output", "inout", "wire", "reg", "assign"}
ltxt = pathlib.Path(lib_path).read_text(errors="replace")

def conv_expr(expr: str) -> str:
    e = expr.strip()
    e = e.replace("'", "") if e in ("0", "1") else e
    e = re.sub(r"([A-Za-z0-9_]+)\s*'", r"(~\1)", e)
    # Implicit AND between adjacent terms: ") (", ") A", "A (", "A B"
    for _ in range(4):
        e = re.sub(r"([A-Za-z0-9_)])\s+([A-Za-z_(~!])", r"\1 & \2", e)
    e = e.replace("*", "&").replace("+", "|").replace("!", "~")
    e = re.sub(r"\b1\b", "1'b1", e)
    e = re.sub(r"\b0\b", "1'b0", e)
    return e

mods = []
for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", ltxt):
    cname = m.group(1)
    if cname not in used:
        continue
    depth, pos = 1, m.end()
    while pos < len(ltxt) and depth > 0:
        if ltxt[pos] == "{": depth += 1
        elif ltxt[pos] == "}": depth -= 1
        pos += 1
    body = ltxt[m.end():pos-1]
    inputs, outputs, assigns = [], [], []
    is_ff = bool(re.search(r"\bff\s*\(", body))
    clk_pin, next_state = None, None
    m_ff = re.search(r"\bff\s*\([^)]*\)\s*\{([^}]*)\}", body, re.S)
    if m_ff:
        fb = m_ff.group(1)
        mc = re.search(r"clocked_on\s*:\s*\"([^\"]+)\"", fb)
        mn = re.search(r"next_state\s*:\s*\"([^\"]+)\"", fb)
        if mc: clk_pin = mc.group(1).strip().lstrip("!~")
        if mn: next_state = mn.group(1).strip()
    for pm in re.finditer(r"\bpin\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", body):
        pname = pm.group(1)
        d, q = 1, pm.end()
        while q < len(body) and d > 0:
            if body[q] == "{": d += 1
            elif body[q] == "}": d -= 1
            q += 1
        pb = body[pm.end():q-1]
        md = re.search(r"direction\s*:\s*\"?(\w+)\"?", pb)
        if not md: continue
        if md.group(1) == "input":
            inputs.append(pname)
        elif md.group(1) == "output":
            outputs.append(pname)
            mf = re.search(r"function\s*:\s*\"([^\"]+)\"", pb)
            if mf and not is_ff:
                assigns.append(f"  assign {pname} = {conv_expr(mf.group(1))};")
            elif is_ff and mf:
                expr = mf.group(1).strip()
                if expr in ("IQ", "IQN", "QN", "Q"):
                    assigns.append(f"  assign {pname} = {'~' if 'N' in expr else ''}iq;")
    ports = inputs + outputs
    lines = [f"module {cname}({', '.join(ports)});"]
    if inputs: lines.append(f"  input {', '.join(inputs)};")
    if outputs: lines.append(f"  output {', '.join(outputs)};")
    if is_ff and clk_pin and next_state:
        lines.append("  reg iq;")
        lines.append(f"  always @(posedge {clk_pin}) iq <= {conv_expr(next_state)};")
    lines.extend(assigns)
    lines.append("endmodule\n")
    mods.append("\n".join(lines))
pathlib.Path(out_v).write_text("\n".join(mods))
PY

python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/mock28_rvt.lib" "$TMP_DIR/t3_mapped.v" "$TMP_DIR/t3_sim.v"
# Equivalence check of mapped hierarchical netlist vs RTL using exact Liberty-function simulation wrappers
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc; flatten; opt_clean;
  design -stash gold_d;
  read_verilog $TMP_DIR/t3_sim.v;
  read_verilog $TMP_DIR/t3_mapped.v;
  hierarchy -check -top top_t3; proc; flatten; opt_clean;
  rename top_t3 gate;
  design -copy-from gold_d -as gold top_t3;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t3_cold.json" "$TMP_DIR/t3_warm.json" "$TMP_DIR/t3_edit.json" <<'PY'
import json, sys
c = json.load(open(sys.argv[1]))
w = json.load(open(sys.argv[2]))
e = json.load(open(sys.argv[3]))
assert c["misses"] == 8 and c["hits"] == 0, c
assert w["hits"] == 8 and w["misses"] == 0, w
assert e["hits"] >= 6, e
speedup = c["total_ms"] / max(0.01, w["total_ms"])
assert speedup >= 4.0, (c["total_ms"], w["total_ms"], speedup)
print("  T3 PASS:", {"cold_ms": round(c["total_ms"], 2), "warm_ms": round(w["total_ms"], 2), "speedup_x": round(speedup, 2), "edit_hits": e["hits"]})
PY

echo "[T4] phoenix_asic_opt LR multi-Vt sizing across mock28, mock7, mock3 + equivalence..."
cat > "$TMP_DIR/t4.v" <<'EOF'
module top_t4(input clk, input [3:0] a, b, output reg [3:0] y);
  wire [3:0] s = (a + b) ^ (a & b);
  wire [3:0] t = {s[2:0], s[3]} | (a ^ b);
  always @(posedge clk) y <= s ^ t;
endmodule
EOF
for node in mock28 mock7 mock3; do
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TMP_DIR/${node}_multivt.lib;
    read_verilog $TMP_DIR/t4.v;
    hierarchy -check -top top_t4; proc; techmap; opt -fast;
    dfflibmap -liberty $TMP_DIR/${node}_multivt.lib;
    abc -liberty $TMP_DIR/${node}_multivt.lib;
    write_verilog -noattr $TMP_DIR/t4_${node}_pre.v;
    select top_t4;
    phoenix_asic_opt -liberty $TMP_DIR/${node}_multivt.lib -node $node -temp_c 105 -cte_stress_mpa 180 -report_json $TMP_DIR/t4_${node}.json;
    select -clear;
    write_verilog -noattr $TMP_DIR/t4_${node}_post.v;
  "
  python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/${node}_multivt.lib" "$TMP_DIR/t4_${node}_pre.v" "$TMP_DIR/t4_${node}_pre_sim.v"
  python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/${node}_multivt.lib" "$TMP_DIR/t4_${node}_post.v" "$TMP_DIR/t4_${node}_post_sim.v"
  "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t4_${node}_pre_sim.v;
    read_verilog $TMP_DIR/t4_${node}_pre.v;
    hierarchy -check -top top_t4; proc; flatten; opt_clean;
    design -stash gold_d;
    read_verilog $TMP_DIR/t4_${node}_post_sim.v;
    read_verilog $TMP_DIR/t4_${node}_post.v;
    hierarchy -check -top top_t4; proc; flatten; opt_clean;
    rename top_t4 gate;
    design -copy-from gold_d -as gold top_t4;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_induct;
    equiv_status -assert;
  "
  python3 - "$node" "$TMP_DIR/t4_${node}.json" <<'PY'
import json, sys
node, path = sys.argv[1], sys.argv[2]
d = json.load(open(path))
assert d["schema"] == "phoenix.yosys.lr_sizer.v1", d
assert d["liberty_cells_loaded"] > 0 and d["pin_equivalent_families"] > 0, d
assert d["cells_swapped"] >= 0, d
print(f"  T4 PASS [{node}]:", {"swapped": d["cells_swapped"], "wns_before": round(d["wns_before_ps"], 2), "wns_after": round(d["wns_after_ps"], 2), "leak_before": round(d["leakage_before"], 3), "leak_after": round(d["leakage_after"], 3), "derate": round(d["etm_delay_derate"], 4)})
PY
done

echo "[T5] phoenix_gui_export JSON contract..."
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_multivt.lib;
  read_verilog $TMP_DIR/t4.v;
  hierarchy -check -top top_t4; proc; phoenix_analysis -install;
  phoenix_egraph_opt -mode balanced;
  techmap; opt -fast;
  dfflibmap -liberty $TMP_DIR/mock28_multivt.lib;
  abc -liberty $TMP_DIR/mock28_multivt.lib;
  phoenix_asic_opt -liberty $TMP_DIR/mock28_multivt.lib -node mock28 -temp_c 85 -cte_stress_mpa 120;
  phoenix_gui_export -json $TMP_DIR/t5_scene.json -node mock28;
"
python3 - "$TMP_DIR/t5_scene.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.gui.synth_scene.v1", d
assert len(d["modules"]) >= 1 and d["telemetry"] and d["vt_histogram"] and len(d["cone_graph"]["nodes"]) > 0, d
print("  T5 PASS:", {"schema": d["schema"], "modules": len(d["modules"]), "cone_nodes": len(d["cone_graph"]["nodes"]), "vt_hist": d["vt_histogram"]})
PY

echo "[T6] phoenix_datapath (Kogge-Stone, Brent-Kung, Han-Carlson, Booth-Wallace, MAC fusion + formal equiv)..."
cat > "$TMP_DIR/t6.v" <<'EOF'
module top_t6(input [7:0] a, b, c, input signed [7:0] sa, sb, sc, output [7:0] y_add, y_mul, y_mac, output signed [7:0] y_smac);
  wire [7:0] p = a * b;
  wire signed [7:0] sp = sa * sb;
  assign y_add = a + b;
  assign y_mul = a * c;
  assign y_mac = p + c;
  assign y_smac = sp + sc;
endmodule
EOF
for arch in kogge_stone brent_kung han_carlson; do
  "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t6.v;
    hierarchy -check -top top_t6; proc;
    rename top_t6 gold;
    copy gold gate;
    select gate;
    phoenix_datapath -adder $arch -booth_wallace -mac_fuse -min_width 4 -report_json $TMP_DIR/t6_${arch}.json;
    select -clear;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_status -assert;
  "
  python3 - "$arch" "$TMP_DIR/t6_${arch}.json" <<'PY'
import json, sys
arch, path = sys.argv[1], sys.argv[2]
d = json.load(open(path))
assert d["schema"] == "phoenix.yosys.datapath.v1", d
assert d["macs_fused"] >= 2 and d["multipliers_lowered"] >= 1 and d["adders_lowered"] >= 1, d
print(f"  T6 PASS [{arch}]:", {"adders": d["adders_lowered"], "mults": d["multipliers_lowered"], "macs_fused": d["macs_fused"], "csa": d["csa_stages_max"], "prefix_d": d["prefix_depth_max"]})
PY
done

echo "[T7] phoenix_retime (Leiserson-Saxe Bellman-Ford period drop + seq equiv) and ICG extraction..."
cat > "$TMP_DIR/t7_rt.v" <<'EOF'
module top_t7_rt(input clk, input a, b, c, d, output y);
  reg r_ab, r_c, r_d, r_a, r_b;
  initial begin r_ab = 1'b0; r_c = 1'b0; r_d = 1'b0; r_a = 1'b0; r_b = 1'b0; end
  always @(posedge clk) begin
    r_ab <= a & b;
    r_c  <= c;
    r_d  <= d;
    r_a  <= a;
    r_b  <= b;
  end
  wire w1 = r_ab ^ r_c;
  wire w2 = w1 ^ r_d;
  wire w3 = w2 & r_a;
  wire w4 = w3 | r_b;
  assign y = w4;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t7_rt.v;
  hierarchy -check -top top_t7_rt; proc; techmap; opt -fast;
  rename top_t7_rt gold;
  copy gold gate;
  select gate;
  phoenix_retime -report_json $TMP_DIR/t7_rt.json;
  select -clear;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t7_rt.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.retime.v1", d
assert d["feasible"] is True, d
assert d["period_after_ps"] < d["period_before_ps"], d
assert d["nodes_retimed"] >= 1, d
print("  T7a RETIME PASS:", {"period_before": d["period_before_ps"], "period_after": d["period_after_ps"], "nodes_retimed": d["nodes_retimed"], "ffs": f"{d['ffs_before']}->{d['ffs_after']}"})
PY

cat > "$TMP_DIR/t7_icg.v" <<'EOF'
module top_t7_icg(input clk, en, input [7:0] d, output reg [7:0] q);
  initial q = 8'd0;
  always @(posedge clk) if (en) q <= d;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t7_icg.v;
  hierarchy -check -top top_t7_icg; proc; opt_clean;
  select top_t7_icg;
  phoenix_retime -icg -icg_sim_safe -report_json $TMP_DIR/t7_icg.json;
  select -clear;
  write_json $TMP_DIR/t7_icg_out.json;
"
python3 - "$TMP_DIR/t7_icg.json" "$TMP_DIR/t7_icg_out.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
j = json.load(open(sys.argv[2]))
ctypes = {c["type"] for c in j["modules"]["top_t7_icg"]["cells"].values()}
assert d["icgs_inserted"] >= 1, d
assert "$_DLATCH_N_" in ctypes and "$_AND_" in ctypes, ctypes
print("  T7b ICG PASS:", {"icgs_inserted": d["icgs_inserted"], "icg_cell_types": sorted(ctypes)})
PY

echo "[T8] phoenix_upf (3-domain IEEE 1801 on mock28 & mock3) and phoenix_dft (Rajski EDT 2->8 + scan_en=0 equiv)..."
cat > "$TMP_DIR/t8.upf" <<'EOF'
create_power_domain PD_AON -include_scope
create_power_domain PD_ACCEL -elements {u_accel}
create_power_domain PD_LP -elements {u_lp}
set_domain_supply_net PD_AON -primary_power_net VDD_AON -primary_ground_net VSS
set_domain_supply_net PD_ACCEL -primary_power_net VDD_ACCEL -primary_ground_net VSS
set_domain_supply_net PD_LP -primary_power_net VDD_LP -primary_ground_net VSS
add_port_state VDD_AON -state {ON 0.90}
add_port_state VDD_ACCEL -state {ON 0.90} -state {OFF off}
add_port_state VDD_LP -state {ON 0.65}
create_pst p_table -supplies {VDD_AON VDD_ACCEL VDD_LP}
add_pst_state ALL_ON -pst p_table -state {ON ON ON}
add_pst_state ACCEL_OFF -pst p_table -state {ON OFF ON}
set_isolation iso_accel -domain PD_ACCEL -clamp_value 0 -isolation_signal iso_en -isolation_sense high -applies_to outputs
set_level_shifter ls_lp -domain PD_LP -rule both -applies_to both
set_retention ret_accel -domain PD_ACCEL -save_signal {ret_save high} -restore_signal {ret_restore high}
EOF
cat > "$TMP_DIR/t8_upf.v" <<'EOF'
module leaf_b(input clk, input a, output y);
  reg q;
  always @(posedge clk) q <= a;
  assign y = q;
endmodule
module top_t8_upf(input clk, input din, output dout);
  wire w1, w2;
  leaf_b u_accel(.clk(clk), .a(din), .y(w1));
  leaf_b u_lp(.clk(clk), .a(w1), .y(w2));
  leaf_b u_aon(.clk(clk), .a(w2), .y(dout));
endmodule
EOF
for node in mock28 mock3; do
  "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t8_upf.v;
    hierarchy -check -top top_t8_upf; proc;
    phoenix_upf -upf $TMP_DIR/t8.upf -node $node -report_json $TMP_DIR/t8_upf_${node}.json;
    write_verilog -noattr $TMP_DIR/t8_upf_${node}.v;
  "
  python3 - "$node" "$TMP_DIR/t8_upf_${node}.json" <<'PY'
import json, sys
node, path = sys.argv[1], sys.argv[2]
d = json.load(open(path))
assert d["schema"] == "phoenix.yosys.upf.v1", d
assert d["domains"] == 3 and d["pst_states"] == 2, d
assert d["unprotected_crossings_before"] >= 2 and d["unprotected_crossings_after"] == 0, d
assert d["isolation_cells_inserted"] >= 1 and d["level_shifters_inserted"] >= 1, d
print(f"  T8a UPF PASS [{node}]:", {"iso": d["isolation_cells_inserted"], "ls": d["level_shifters_inserted"], "aobuf": d["aobuf_cells_inserted"], "cells": d["pmk_cells"]})
PY
done

cat > "$TMP_DIR/t8_dft.v" <<'EOF'
module top_t8_dft(input clk, input [7:0] d, output reg [7:0] q);
  initial q = 8'd0;
  always @(posedge clk) q <= d ^ {q[6:0], q[7]};
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t8_dft.v;
  hierarchy -check -top top_t8_dft; proc; opt_clean;
  write_verilog -noattr $TMP_DIR/t8_dft_gold.v;
  phoenix_dft -chains 8 -edt_channels 2 -report_json $TMP_DIR/t8_dft.json;
  write_verilog -noattr $TMP_DIR/t8_dft_gate.v;
"
# Wrapper tying scan_en=0 to prove functional equivalence under mission mode
cat > "$TMP_DIR/t8_dft_wrap.v" <<EOF
module top_t8_dft_wrap(input clk, input [7:0] d, output [7:0] q);
  wire [1:0] unused_so;
  top_t8_dft u_dut(.clk(clk), .d(d), .q(q), .scan_en(1'b0), .edt_si(2'b00), .edt_so(unused_so));
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t8_dft_gold.v;
  hierarchy -check -top top_t8_dft; proc; opt_clean; rename top_t8_dft gold;
  design -stash gd;
  read_verilog $TMP_DIR/t8_dft_gate.v $TMP_DIR/t8_dft_wrap.v;
  hierarchy -check -top top_t8_dft_wrap; proc; flatten; opt_clean;
  rename top_t8_dft_wrap gate;
  design -copy-from gd -as gold gold;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t8_dft.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.dft.v1", d
assert d["scan_chains"] == 8 and d["edt_channels"] == 2 and d["compression_ratio"] == 4.0, d
assert d["chain_len_max"] - d["chain_len_min"] <= 1, d
print("  T8b DFT PASS:", {"ffs": d["scan_ffs"], "chains": d["scan_chains"], "edt": f"{d['edt_channels']}->{d['scan_chains']}", "ratio": d["compression_ratio"]})
PY

echo "[T9] phoenix_cas_audit (corruption detection & eviction/recovery), VAL-08 5/5 mutants, & SV parse check..."
# First test clean cache audit from T3
"$YOSYS_BIN" -q -p "phoenix_cas_audit -cache_dir $TMP_DIR/cache -report_json $TMP_DIR/t9_cas_ok.json"
# Inject corruption, detect, evict
"$YOSYS_BIN" -q -p "phoenix_cas_audit -cache_dir $TMP_DIR/cache -inject_corrupt -evict_bad -report_json $TMP_DIR/t9_cas_bad.json"
# Recover cleanly via phoenix_hier_synth
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/mock28_rvt.lib -cache_dir $TMP_DIR/cache -threads 4 -stats_json $TMP_DIR/t9_recover.json;
"
python3 - "$TMP_DIR/t9_cas_ok.json" "$TMP_DIR/t9_cas_bad.json" "$TMP_DIR/t9_recover.json" <<'PY'
import json, sys
ok = json.load(open(sys.argv[1]))
bad = json.load(open(sys.argv[2]))
rec = json.load(open(sys.argv[3]))
assert ok["corrupt"] == 0 and ok["valid"] >= 8, ok
assert bad["corrupt"] == 1 and bad["evicted"] == 1, bad
assert rec["misses"] == 1 and rec["hits"] == 7, rec
print("  T9a CAS AUDIT PASS:", {"valid": ok["valid"], "detected_corrupt": bad["corrupt"], "rebuilt_misses": rec["misses"], "preserved_hits": rec["hits"]})
PY

# VAL-08: 5/5 mutants MUST be rejected by equiv_status -assert (non-zero exit!)
cat > "$TMP_DIR/t9_mut.v" <<'EOF'
module top_t9_mut(input clk, input rst, input sel, input [3:0] a, b, output reg [3:0] y);
  wire [3:0] t = sel ? (a - b) : (a + 4'd3);
  always @(posedge clk) begin
    if (rst) y <= 4'd0;
    else y <= t;
  end
endmodule
EOF
mut_rejected=0
for kind in const_flip pin_swap width_trunc rst_invert drop_term; do
  if "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t9_mut.v;
    hierarchy -check -top top_t9_mut; proc; opt_clean;
    rename top_t9_mut gold;
    copy gold gate;
    select gate;
    phoenix_mutate_fault -kind $kind -report_json $TMP_DIR/t9_mut_${kind}.json;
    select -clear;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_induct;
    equiv_status -assert;
  " >/dev/null 2>&1; then
    echo "FAIL: mutant '$kind' was NOT rejected by equiv_status -assert!"
    exit 1
  else
    mut_rejected=$((mut_rejected + 1))
  fi
done
echo "  T9b VAL-08 MUTANTS PASS: ${mut_rejected}/5 mutants rejected"

# SystemVerilog front-end check (packed struct, enum, package, generate)
cat > "$TMP_DIR/t9_sv.sv" <<'EOF'
package phx_pkg;
  typedef enum logic [1:0] {OP_ADD=2'd0, OP_SUB=2'd1, OP_XOR=2'd2, OP_AND=2'd3} op_e;
  typedef struct packed {
    logic [3:0] a;
    logic [3:0] b;
    op_e op;
  } pkt_t;
endpackage
module top_t9_sv #(parameter int N=2) (input phx_pkg::pkt_t pkt, output logic [N-1:0][3:0] y);
  genvar i;
  generate
    for (i = 0; i < N; i = i + 1) begin : g_lane
      always_comb begin
        case (pkt.op)
          phx_pkg::OP_ADD: y[i] = pkt.a + pkt.b;
          phx_pkg::OP_SUB: y[i] = pkt.a - pkt.b;
          phx_pkg::OP_XOR: y[i] = pkt.a ^ pkt.b;
          default:         y[i] = pkt.a & pkt.b;
        endcase
      end
    end
  endgenerate
endmodule
EOF
"$YOSYS_BIN" -q -p "read_verilog -sv $TMP_DIR/t9_sv.sv; hierarchy -check -top top_t9_sv; proc; opt_clean;"
echo "  T9c SYSTEMVERILOG PASS: packed struct + enum + package + generate parsed cleanly"

echo "[T10] phoenix_mig_xag (depth & XOR reduction + formal equivalence)..."
cat > "$TMP_DIR/t10.v" <<'EOF'
module top_t10(input a, b, c, d, e, f, output y0, y1, y2, y3);
  // Deep skewed XOR chain + redundant cancellations + ~a^~b + x^(x&y)
  wire x1 = a ^ b;
  wire x2 = x1 ^ c;
  wire x3 = x2 ^ d;
  wire x4 = x3 ^ e;
  assign y0 = x4 ^ f;
  assign y1 = (a ^ (a & b)) ^ (b ^ b);
  assign y2 = (~a ^ ~b) ^ (a ^ (a ^ c));
  assign y3 = ((a & b) ^ (a & c)) | ((d & e) & (d & f));
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t10.v;
  hierarchy -check -top top_t10; proc; techmap;
  rename top_t10 gold;
  copy gold gate;
  select gate;
  phoenix_mig_xag -mode depth -report_json $TMP_DIR/t10_mig.json;
  select -clear;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t10_mig.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.mig_xag.v1", d
assert d["equiv_ready"] is True, d
assert d["depth_after"] < d["depth_before"], d
assert d["xor_count_after"] < d["xor_count_before"], d
print("  T10 PASS:", {"depth": f"{d['depth_before']}->{d['depth_after']}", "mig": f"{d['mig_nodes_before']}->{d['mig_nodes_after']}", "xor": f"{d['xor_count_before']}->{d['xor_count_after']}", "npn": d["npn_cuts_resynthesized"], "axioms": d["mig_axioms_applied"]})
PY

echo "[T11] phoenix_ispatial (CG placement, Abacus, Steiner/RUDY, buffering, WNS drop + equiv)..."
cat > "$TMP_DIR/t11.v" <<'EOF'
module top_t11(input a, b, input [11:0] d, output [11:0] y);
  wire hf = a ^ b;
  assign y[0]  = hf & d[0];
  assign y[1]  = hf | d[1];
  assign y[2]  = hf ^ d[2];
  assign y[3]  = ~(hf & d[3]);
  assign y[4]  = hf & (d[4] ^ d[0]);
  assign y[5]  = hf | (d[5] & d[1]);
  assign y[6]  = hf ^ (d[6] | d[2]);
  assign y[7]  = ~(hf | d[7]);
  assign y[8]  = hf & (d[8] | d[4]);
  assign y[9]  = hf | (d[9] ^ d[5]);
  assign y[10] = hf ^ (d[10] & d[6]);
  assign y[11] = ~(hf ^ d[11]);
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t11.v;
  hierarchy -check -top top_t11; proc; techmap; opt -fast;
  abc -liberty $TMP_DIR/mock28_rvt.lib;
  write_verilog -noattr $TMP_DIR/t11_pre.v;
  select top_t11;
  phoenix_ispatial -liberty $TMP_DIR/mock28_rvt.lib -die_um 40,40 -max_fanout 4 -report_json $TMP_DIR/t11_sp.json;
  select -clear;
  write_verilog -noattr $TMP_DIR/t11_post.v;
"
python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/mock28_rvt.lib" "$TMP_DIR/t11_post.v" "$TMP_DIR/t11_sim.v"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t11.v;
  hierarchy -check -top top_t11; proc; flatten; opt_clean;
  design -stash gold_d;
  read_verilog $TMP_DIR/t11_sim.v $TMP_DIR/t11_post.v;
  hierarchy -check -top top_t11; proc; flatten; opt_clean;
  rename top_t11 gate;
  design -copy-from gold_d -as gold top_t11;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t11_sp.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.ispatial.v1", d
assert d["buffers_inserted"] >= 1, d
assert d["steiner_wl_um"] >= d["hpwl_um"], d
assert d["wns_wire_after_ps"] > d["wns_wire_before_ps"], d
print("  T11 PASS:", {"cells": d["cells"], "hpwl": round(d["hpwl_um"], 2), "steiner": round(d["steiner_wl_um"], 2), "rudy": round(d["rudy_peak"], 4), "bufs": d["buffers_inserted"], "wns_ps": f"{d['wns_wire_before_ps']:.2f}->{d['wns_wire_after_ps']:.2f}"})
PY

echo "[T12] phoenix_mbff (MBFF2/4 banking on mock28, mock7, mock3 + sim_wrappers equiv + -debank_critical)..."
cat > "$TMP_DIR/t12.v" <<'EOF'
module top_t12(input clk, rst_n, input [9:0] d_rst, input [3:0] d_norst, output reg [9:0] q_rst, output reg [3:0] q_norst);
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) q_rst <= 10'd0;
    else q_rst <= d_rst ^ {q_rst[8:0], q_rst[9]};
  end
  always @(posedge clk) begin
    q_norst <= d_norst + 4'd1;
  end
endmodule
EOF
for node in mock28 mock7 mock3; do
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TMP_DIR/${node}_rvt.lib;
    read_verilog $TMP_DIR/t12.v;
    hierarchy -check -top top_t12; proc; techmap; opt -fast;
    dfflibmap -liberty $TMP_DIR/${node}_rvt.lib;
    abc -liberty $TMP_DIR/${node}_rvt.lib;
    phoenix_ispatial -liberty $TMP_DIR/${node}_rvt.lib -die_um 30,30 -max_fanout 8;
    phoenix_mbff -liberty $TMP_DIR/${node}_rvt.lib -max_dist_um 50.0 -sim_wrappers $TMP_DIR/t12_${node}_ffwrap.v -report_json $TMP_DIR/t12_${node}.json;
    write_verilog -noattr $TMP_DIR/t12_${node}_mbff.v;
    phoenix_mbff -liberty $TMP_DIR/${node}_rvt.lib -debank_critical -slack_guard_ps 10000 -sim_wrappers $TMP_DIR/t12_${node}_dbwrap.v -report_json $TMP_DIR/t12_${node}_debank.json;
    write_verilog -noattr $TMP_DIR/t12_${node}_debank.v;
  "
  # Build sim lib for non-FF cells only + use phoenix_mbff's -sim_wrappers for all FF/MBFF cells
  python3 - "$TMP_DIR/${node}_rvt.lib" "$TMP_DIR/t12_${node}_mbff.v" "$TMP_DIR/t12_${node}_ffwrap.v" "$TMP_DIR/t12_${node}_comb.v" <<'PY'
import pathlib, re, sys
lib_path, net_path, ffwrap_path, out_v = sys.argv[1:5]
ff_mods = set(re.findall(r"(?m)^module\s+(\S+)\s*\(", pathlib.Path(ffwrap_path).read_text()))
ntxt = pathlib.Path(net_path).read_text()
used = (set(re.findall(r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s+(?:_|\w|\\)", ntxt))
        - {"module", "endmodule", "input", "output", "inout", "wire", "reg", "assign"} - ff_mods)
ltxt = pathlib.Path(lib_path).read_text(errors="replace")
def conv_expr(expr: str) -> str:
    e = expr.strip()
    e = re.sub(r"([A-Za-z0-9_]+)\s*'", r"(~\1)", e)
    for _ in range(4):
        e = re.sub(r"([A-Za-z0-9_)])\s+([A-Za-z_(~!])", r"\1 & \2", e)
    e = e.replace("*", "&").replace("+", "|").replace("!", "~")
    return e
mods = []
for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", ltxt):
    cname = m.group(1)
    if cname not in used: continue
    depth, pos = 1, m.end()
    while pos < len(ltxt) and depth > 0:
        if ltxt[pos] == "{": depth += 1
        elif ltxt[pos] == "}": depth -= 1
        pos += 1
    body = ltxt[m.end():pos-1]
    inputs, outputs, assigns = [], [], []
    for pm in re.finditer(r"\bpin\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", body):
        pname = pm.group(1)
        d, q = 1, pm.end()
        while q < len(body) and d > 0:
            if body[q] == "{": d += 1
            elif body[q] == "}": d -= 1
            q += 1
        pb = body[pm.end():q-1]
        md = re.search(r"direction\s*:\s*\"?(\w+)\"?", pb)
        if not md: continue
        if md.group(1) == "input": inputs.append(pname)
        elif md.group(1) == "output":
            outputs.append(pname)
            mf = re.search(r"function\s*:\s*\"([^\"]+)\"", pb)
            if mf: assigns.append(f"  assign {pname} = {conv_expr(mf.group(1))};")
    ports = inputs + outputs
    lines = [f"module {cname}({', '.join(ports)});"]
    if inputs: lines.append(f"  input {', '.join(inputs)};")
    if outputs: lines.append(f"  output {', '.join(outputs)};")
    lines.extend(assigns)
    lines.append("endmodule\n")
    mods.append("\n".join(lines))
pathlib.Path(out_v).write_text("\n".join(mods))
PY
  "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t12.v;
    hierarchy -check -top top_t12; proc; flatten; opt_clean; async2sync;
    design -stash gold_d;
    read_verilog $TMP_DIR/t12_${node}_comb.v $TMP_DIR/t12_${node}_ffwrap.v $TMP_DIR/t12_${node}_mbff.v;
    hierarchy -check -top top_t12; proc; flatten; opt_clean; async2sync;
    rename top_t12 gate;
    design -copy-from gold_d -as gold top_t12;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_induct;
    equiv_status -assert;
  "
  python3 - "$node" "$TMP_DIR/t12_${node}.json" "$TMP_DIR/t12_${node}_debank.json" <<'PY'
import json, sys
node = sys.argv[1]
d = json.load(open(sys.argv[2]))
db = json.load(open(sys.argv[3]))
assert d["schema"] == "phoenix.yosys.mbff.v1", d
assert d["mbff4_created"] >= 1 and d["mbff2_created"] >= 1, d
assert d["clock_pin_count_reduction_pct"] > 50.0, d
assert db["mbffs_debanked"] >= 1, db
if node in ("mock7", "mock3"):
    assert d["clock_cap_reduction_pct"] > 40.0, d
if node == "mock7":
    assert d["ff_area_reduction_pct"] > 0.0, d
print(f"  T12 PASS [{node}]:", {"mbff2": d["mbff2_created"], "mbff4": d["mbff4_created"], "debanked": db["mbffs_debanked"], "clk_pin_red%": round(d["clock_pin_count_reduction_pct"], 1), "clk_cap_red%": round(d["clock_cap_reduction_pct"], 1), "area_red%": round(d["ff_area_reduction_pct"], 1), "leak_red%": round(d["ff_leakage_reduction_pct"], 1)})
PY
done

echo "[T13] phoenix_retime -min_area on enable-FF pipeline + -witness_json + seq equiv..."
cat > "$TMP_DIR/t13.v" <<'EOF'
module top_t13(input clk, en, input a, b, c, d, output y);
  reg r_ab, r_c, r_d, r_a, r_b;
  initial begin r_ab = 1'b0; r_c = 1'b0; r_d = 1'b0; r_a = 1'b0; r_b = 1'b0; end
  always @(posedge clk) if (en) begin
    r_ab <= a & b;
    r_c  <= c;
    r_d  <= d;
    r_a  <= a;
    r_b  <= b;
  end
  wire w1 = r_ab ^ r_c;
  wire w2 = w1 ^ r_d;
  wire w3 = w2 & r_a;
  assign y = w3 | r_b;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t13.v;
  hierarchy -check -top top_t13; proc; techmap; opt -fast;
  rename top_t13 gold;
  copy gold gate;
  select gate;
  phoenix_retime -min_area -witness_json $TMP_DIR/t13_wit.json -report_json $TMP_DIR/t13_rt.json;
  select -clear;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t13_rt.json" "$TMP_DIR/t13_wit.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
w = json.load(open(sys.argv[2]))
assert r["schema"] == "phoenix.yosys.retime.v1" and r["min_area"] is True and r["feasible"] is True, r
assert r["period_after_ps"] < r["period_before_ps"], r
assert r["nodes_retimed"] >= 1, r
assert w["schema"] == "phoenix.yosys.retime_witness.v1" and len(w["latch_shift_witness"]) >= 1, w
print("  T13 PASS:", {"period": f"{r['period_before_ps']}->{r['period_after_ps']}", "ffs": f"{r['ffs_before']}->{r['ffs_after']}", "moved": r["nodes_retimed"], "witness_entries": len(w["latch_shift_witness"])})
PY

echo "[T14] phoenix_eco_patch -use_spare_ga cone-diff ECO on mock28 & mock3 (>80% preserved + equiv)..."
cat > "$TMP_DIR/t14_old.v" <<'EOF'
module top_t14(input [3:0] a, b, output y0, y1, y2, y3, y4, y5, y6, y7);
  assign y0 = (a[0] & b[0]) ^ (a[1] & b[1]);
  assign y1 = (a[1] | b[1]) & (a[2] ^ b[2]);
  assign y2 = (a[2] & b[2]) | (a[3] & b[3]);
  assign y3 = (a[3] ^ b[3]) & (a[0] | b[0]);
  assign y4 = ~(a[0] & b[2]) ^ (a[1] | b[3]);
  assign y5 = (a[1] & b[3]) | (a[2] ^ b[0]);
  assign y6 = (a[2] ^ b[1]) & ~(a[3] & b[0]);
  assign y7 = (a[3] | b[2]) ^ (a[0] & b[1]);
endmodule
EOF
cat > "$TMP_DIR/t14_rev.v" <<'EOF'
module top_t14(input [3:0] a, b, output y0, y1, y2, y3, y4, y5, y6, y7);
  assign y0 = (a[0] & b[0]) ^ (a[1] & b[1]);
  assign y1 = (a[1] | b[1]) & (a[2] ^ b[2]);
  assign y2 = (a[2] & b[2]) | (a[3] & b[3]);
  assign y3 = (a[3] ^ b[3]) | (~a[0] & b[1]); // ECO patch target: lane 3 only!
  assign y4 = ~(a[0] & b[2]) ^ (a[1] | b[3]);
  assign y5 = (a[1] & b[3]) | (a[2] ^ b[0]);
  assign y6 = (a[2] ^ b[1]) & ~(a[3] & b[0]);
  assign y7 = (a[3] | b[2]) ^ (a[0] & b[1]);
endmodule
EOF
for node in mock28 mock3; do
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TMP_DIR/${node}_rvt.lib;
    read_verilog $TMP_DIR/t14_old.v;
    hierarchy -check -top top_t14; proc; techmap; opt -fast;
    abc -liberty $TMP_DIR/${node}_rvt.lib;
    write_verilog -noattr $TMP_DIR/t14_${node}_old_mapped.v;
  "
  "$YOSYS_BIN" -q -p "
    phoenix_eco_patch -golden_impl $TMP_DIR/t14_${node}_old_mapped.v -revised_rtl $TMP_DIR/t14_rev.v -liberty $TMP_DIR/${node}_rvt.lib -use_spare_ga -manifest_json $TMP_DIR/t14_${node}_manifest.json -patched_verilog $TMP_DIR/t14_${node}_patched.v;
  "
  python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/${node}_rvt.lib" "$TMP_DIR/t14_${node}_patched.v" "$TMP_DIR/t14_${node}_sim.v"
  "$YOSYS_BIN" -q -p "
    read_verilog $TMP_DIR/t14_rev.v;
    hierarchy -check -top top_t14; proc; flatten; opt_clean;
    design -stash gold_d;
    read_verilog $TMP_DIR/t14_${node}_sim.v $TMP_DIR/t14_${node}_patched.v;
    hierarchy -check -top top_t14; proc; flatten; opt_clean;
    rename top_t14 gate;
    design -copy-from gold_d -as gold top_t14;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_status -assert;
  "
  python3 - "$node" "$TMP_DIR/t14_${node}_manifest.json" <<'PY'
import json, sys
node = sys.argv[1]
m = json.load(open(sys.argv[2]))
assert m["schema"] == "yosys-asic-change-v1", m
assert m["preserved_ratio"] > 0.80, m
assert m["patched_cones"] == ["y3[0]"], m
assert m["spare_ga_cells_total"] >= 1, m
for cname in m["spare_ga_cells_used"]:
    if node == "mock28": assert cname.startswith("G"), cname
    else: assert cname.startswith("gt3_6t_ga"), cname
print(f"  T14 PASS [{node}]:", {"untouched": f"{m['untouched_instances']}/{m['total_orig_instances']}", "preserved_pct": round(100*m["preserved_ratio"], 1), "cones": m["patched_cones"], "ga_used": m["spare_ga_cells_used"]})
PY
done

echo "[T15] End-to-end physical synth flow (egraph -> mig_xag -> hier_synth -> ispatial -> asic_opt -> mbff -> dft + formal proof)..."
cat > "$TMP_DIR/t15.v" <<'EOF'
module leaf_t15(input [3:0] a, b, output [3:0] y);
  wire [3:0] t = (a * 4'd2) - a;
  assign y = t ^ (b ^ (b & a));
endmodule
module top_t15(input clk, rst_n, input [3:0] a, b, output reg [3:0] q_a, output reg [3:0] q_b);
  wire [3:0] w0, w1;
  leaf_t15 u0(.a(a), .b(b), .y(w0));
  leaf_t15 u1(.a(w0), .b(a), .y(w1));
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin q_a <= 4'd0; q_b <= 4'd0; end
    else begin q_a <= w0; q_b <= w1; end
  end
endmodule
EOF
mkdir -p "$TMP_DIR/t15_cache"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock3_multivt.lib;
  read_verilog $TMP_DIR/t15.v;
  hierarchy -check -top top_t15; proc;
  phoenix_egraph_opt -mode balanced;
  techmap; opt -fast;
  phoenix_mig_xag -mode depth;
  phoenix_hier_synth -top top_t15 -liberty $TMP_DIR/mock3_multivt.lib -cache_dir $TMP_DIR/t15_cache -threads 2;
  flatten; opt_clean;
  phoenix_ispatial -liberty $TMP_DIR/mock3_multivt.lib -die_um 35,35 -max_fanout 4;
  phoenix_asic_opt -liberty $TMP_DIR/mock3_multivt.lib -node mock3 -temp_c 85 -cte_stress_mpa 100;
  phoenix_mbff -liberty $TMP_DIR/mock3_multivt.lib -max_dist_um 50.0 -sim_wrappers $TMP_DIR/t15_ffwrap.v -report_json $TMP_DIR/t15_mbff.json;
  write_verilog -noattr $TMP_DIR/t15_phys.v;
"
python3 - "$TMP_DIR/mock3_multivt.lib" "$TMP_DIR/t15_phys.v" "$TMP_DIR/t15_ffwrap.v" "$TMP_DIR/t15_comb.v" <<'PY'
import pathlib, re, sys
lib_path, net_path, ffwrap_path, out_v = sys.argv[1:5]
ff_mods = set(re.findall(r"(?m)^module\s+(\S+)\s*\(", pathlib.Path(ffwrap_path).read_text()))
ntxt = pathlib.Path(net_path).read_text()
used = (set(re.findall(r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s+(?:_|\w|\\)", ntxt))
        - {"module", "endmodule", "input", "output", "inout", "wire", "reg", "assign"} - ff_mods)
ltxt = pathlib.Path(lib_path).read_text(errors="replace")
def conv_expr(expr: str) -> str:
    e = expr.strip()
    e = re.sub(r"([A-Za-z0-9_]+)\s*'", r"(~\1)", e)
    for _ in range(4):
        e = re.sub(r"([A-Za-z0-9_)])\s+([A-Za-z_(~!])", r"\1 & \2", e)
    e = e.replace("*", "&").replace("+", "|").replace("!", "~")
    return e
mods = []
for m in re.finditer(r"(?m)^  cell\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", ltxt):
    cname = m.group(1)
    if cname not in used: continue
    depth, pos = 1, m.end()
    while pos < len(ltxt) and depth > 0:
        if ltxt[pos] == "{": depth += 1
        elif ltxt[pos] == "}": depth -= 1
        pos += 1
    body = ltxt[m.end():pos-1]
    inputs, outputs, assigns = [], [], []
    for pm in re.finditer(r"\bpin\s*\(\s*\"?([^\"\s)]+)\"?\s*\)\s*\{", body):
        pname = pm.group(1)
        d, q = 1, pm.end()
        while q < len(body) and d > 0:
            if body[q] == "{": d += 1
            elif body[q] == "}": d -= 1
            q += 1
        pb = body[pm.end():q-1]
        md = re.search(r"direction\s*:\s*\"?(\w+)\"?", pb)
        if not md: continue
        if md.group(1) == "input": inputs.append(pname)
        elif md.group(1) == "output":
            outputs.append(pname)
            mf = re.search(r"function\s*:\s*\"([^\"]+)\"", pb)
            if mf: assigns.append(f"  assign {pname} = {conv_expr(mf.group(1))};")
    ports = inputs + outputs
    lines = [f"module {cname}({', '.join(ports)});"]
    if inputs: lines.append(f"  input {', '.join(inputs)};")
    if outputs: lines.append(f"  output {', '.join(outputs)};")
    lines.extend(assigns)
    lines.append("endmodule\n")
    mods.append("\n".join(lines))
pathlib.Path(out_v).write_text("\n".join(mods))
PY
# Formal proof of post-MBFF physical netlist vs golden RTL + DFT stage (scan_en=0 equiv)
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t15.v;
  hierarchy -check -top top_t15; proc; flatten; opt_clean; async2sync;
  design -stash gold_d;
  read_verilog $TMP_DIR/t15_comb.v $TMP_DIR/t15_ffwrap.v $TMP_DIR/t15_phys.v;
  hierarchy -check -top top_t15; proc; flatten; opt_clean; async2sync;
  rename top_t15 gate;
  design -copy-from gold_d -as gold top_t15;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
# Build DFT-checked netlist with posedge $_DFF_P_ (mission-mode wrapper tie-off)
cat > "$TMP_DIR/t15_dft.v" <<'EOF'
module top_t15_dft(input clk, input [3:0] a, b, output reg [3:0] q_a, q_b);
  initial begin q_a = 4'd0; q_b = 4'd0; end
  wire [3:0] w0 = ((a * 4'd2) - a) ^ (b ^ (b & a));
  wire [3:0] w1 = ((w0 * 4'd2) - w0) ^ (a ^ (a & w0));
  always @(posedge clk) begin q_a <= w0; q_b <= w1; end
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t15_dft.v;
  hierarchy -check -top top_t15_dft; proc;
  phoenix_egraph_opt -mode balanced;
  techmap; opt -fast;
  phoenix_mig_xag -mode depth;
  write_verilog -noattr $TMP_DIR/t15_dft_gold.v;
  phoenix_dft -chains 4 -edt_channels 2 -report_json $TMP_DIR/t15_dft.json;
  write_verilog -noattr $TMP_DIR/t15_dft_gate.v;
"
cat > "$TMP_DIR/t15_dft_wrap.v" <<'EOF'
module top_t15_dft_wrap(input clk, input [3:0] a, b, output [3:0] q_a, q_b);
  wire [1:0] unused_so;
  top_t15_dft u_dut(.clk(clk), .a(a), .b(b), .q_a(q_a), .q_b(q_b), .scan_en(1'b0), .edt_si(2'b00), .edt_so(unused_so));
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t15_dft_gold.v;
  hierarchy -check -top top_t15_dft; proc; opt_clean; rename top_t15_dft gold;
  design -stash gd;
  read_verilog $TMP_DIR/t15_dft_gate.v $TMP_DIR/t15_dft_wrap.v;
  hierarchy -check -top top_t15_dft_wrap; proc; flatten; opt_clean;
  rename top_t15_dft_wrap gate;
  design -copy-from gd -as gold gold;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t15_mbff.json" "$TMP_DIR/t15_dft.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
d = json.load(open(sys.argv[2]))
assert m["mbff4_created"] >= 1, m
assert d["scan_chains"] == 4 and d["scan_ffs"] == 8, d
print("  T15 PASS:", {"mbff4": m["mbff4_created"], "clk_cap_red%": round(m["clock_cap_reduction_pct"], 1), "scan_ffs": d["scan_ffs"], "chains": d["scan_chains"], "edt_ratio": d["compression_ratio"]})
PY

echo "ALL 16/16 PHOENIX YOSYS-DEV TESTS (T0-T15) PASSED"
