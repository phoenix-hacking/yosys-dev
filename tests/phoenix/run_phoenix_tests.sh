#!/usr/bin/env bash
set -euo pipefail

YOSYS_BIN="${YOSYS_BIN:-/home/antigravity/phoenix-hacking/yosys-dev/build/yosys}"
PDKS_ROOT="${PHOENIX_PDKS_ROOT:-/home/antigravity/phoenix-hacking/pdks}"
TMP_DIR="$(mktemp -d /tmp/phx_yosys_test_XXXXXX)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "[T0] Verifying yosys-dev version, native read_slang frontend, and Phoenix pass registration (42 passes)..."
"$YOSYS_BIN" -V
"$YOSYS_BIN" -q -p "help read_slang; help phoenix_analysis; help phoenix_egraph_opt; help phoenix_map_cache; help phoenix_hier_synth; help phoenix_asic_opt; help phoenix_gui_export; help phoenix_datapath; help phoenix_retime; help phoenix_upf; help phoenix_dft; help phoenix_cas_audit; help phoenix_mutate_fault; help phoenix_mig_xag; help phoenix_ispatial; help phoenix_mbff; help phoenix_eco_patch; help phoenix_cut_map; help phoenix_csa_share; help phoenix_dag_stage; help phoenix_dag_synth; help phoenix_rev_audit; help phoenix_dirty_opt; help phoenix_cap_sched; help phoenix_mem_guard; help phoenix_tim_service; help phoenix_phy_context; help phoenix_wir_txn; help phoenix_qor_select; help phoenix_hie_budget; help phoenix_fen_elab; help phoenix_reg_reuse; help phoenix_phys_eco; help phoenix_ppa_eval; help phoenix_rel_gate; help phoenix_r01_portfolio; help phoenix_r02_typed_esat; help phoenix_r03_ranker; help phoenix_r04_cert_retime; help phoenix_r05_exact_synth; help phoenix_r06_bandit_sched; help phoenix_r07_dist_cas; help phoenix_r08_stable_eco" >/dev/null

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

echo "[T16] phoenix_cut_map (-target delay vs -target area) across mock28, mock7, mock3 + formal equiv..."
cat > "$TMP_DIR/t16.v" <<'EOF'
module top_t16(input [7:0] a, b, c, input sel, output [7:0] y);
  wire [7:0] s = a + b;
  wire [7:0] m = sel ? (s ^ c) : (a & b) | (c ^ {a[6:0], a[7]});
  wire [7:0] k = (a & b) | (b & c) | (a & c);
  assign y = m ^ k;
endmodule
EOF
for node in mock28 mock7 mock3; do
  for tgt in delay area; do
    "$YOSYS_BIN" -q -p "
      read_verilog $TMP_DIR/t16.v;
      hierarchy -check -top top_t16; proc; techmap; opt;
      phoenix_cut_map -liberty $TMP_DIR/${node}_rvt.lib -lut_k 4 -target $tgt -recovery_iters 2 -report_json $TMP_DIR/t16_${node}_${tgt}.json;
      write_verilog -noattr $TMP_DIR/t16_${node}_${tgt}.v;
      write_json $TMP_DIR/t16_${node}_${tgt}_nl.json;
    "
    python3 "$TMP_DIR/lib2simv.py" "$TMP_DIR/${node}_rvt.lib" "$TMP_DIR/t16_${node}_${tgt}.v" "$TMP_DIR/t16_${node}_${tgt}_sim.v"
    "$YOSYS_BIN" -q -p "
      read_verilog $TMP_DIR/t16.v;
      hierarchy -check -top top_t16; proc; flatten; opt_clean;
      design -stash gold_d;
      read_verilog $TMP_DIR/t16_${node}_${tgt}_sim.v $TMP_DIR/t16_${node}_${tgt}.v;
      hierarchy -check -top top_t16; proc; flatten; opt_clean;
      rename top_t16 gate;
      design -copy-from gold_d -as gold top_t16;
      equiv_make gold gate equiv;
      hierarchy -top equiv;
      equiv_simple;
      equiv_status -assert;
    "
  done
  python3 - "$node" "$TMP_DIR/t16_${node}_delay.json" "$TMP_DIR/t16_${node}_area.json" "$TMP_DIR/t16_${node}_delay_nl.json" "$TMP_DIR/t16_${node}_area_nl.json" <<'PY'
import json, sys
node, dp, ap, dnl, anl = sys.argv[1:6]
d = json.load(open(dp))
a = json.load(open(ap))
assert d["schema"] == "phoenix.yosys.cut_map.v1" and d["zero_external_abc"] is True, d
assert a["schema"] == "phoenix.yosys.cut_map.v1" and a["zero_external_abc"] is True, a
assert a["total_area_um2"] <= d["total_area_um2"] + 1e-6, (a["total_area_um2"], d["total_area_um2"])
assert d["est_arrival_ps"] <= a["est_arrival_ps"] + 1e-6, (d["est_arrival_ps"], a["est_arrival_ps"])
for tag, p in (("delay", dnl), ("area", anl)):
    j = json.load(open(p))
    cells = j["modules"]["top_t16"]["cells"]
    unmapped = [c["type"] for c in cells.values() if c["type"].startswith("$")]
    assert not unmapped, (node, tag, unmapped[:10])
print(f"  T16 PASS [{node}]:", {
    "npn": d["npn_classes_loaded"],
    "sg": d["supergates_loaded"],
    "delay_cells": d["mapped_stdcells"],
    "area_cells": a["mapped_stdcells"],
    "area_um2": f"{a['total_area_um2']:.4f}<= {d['total_area_um2']:.4f}",
    "arr_ps": f"{d['est_arrival_ps']:.2f}<={a['est_arrival_ps']:.2f}",
    "ms": f"{d['elapsed_ms']:.1f}/{a['elapsed_ms']:.1f}",
})
PY
done

echo "[T17] phoenix_csa_share (muxed 16-bit 4-operand datapath + standalone chain + formal equiv)..."
cat > "$TMP_DIR/t17.v" <<'EOF'
module top_t17(input sel, input [15:0] a, b, c, d, e, f, g, x, y, z, w, output [15:0] out1, output [15:0] out2);
  assign out1 = sel ? ((a + b) + (c + d)) : ((a + e) + (f + g));
  assign out2 = (x + y) + (z + w);
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t17.v;
  hierarchy -check -top top_t17; proc;
  rename top_t17 gold;
  copy gold gate;
  select gate;
  phoenix_csa_share -report_json $TMP_DIR/t17_csa.json;
  select -clear;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t17_csa.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["schema"] == "phoenix.yosys.csa_share.v1", d
assert d["cpa_adders_after"] < d["cpa_adders_before"], d
assert d["mux_factored"] >= 1 and d["csa_compressors"] >= 1, d
print("  T17 PASS:", {
    "cpa": f"{d['cpa_adders_before']}->{d['cpa_adders_after']}",
    "mux_factored": d["mux_factored"],
    "csa": d["csa_compressors"],
    "cells": f"{d['cells_before']}->{d['cells_after']}",
    "cells_reduced": d["cells_reduced"],
})
PY

echo "[T18] Zero-ABC full native synthesis of real b1_datapath.v on mock28 & mock3 + equiv verification..."
B1_RTL="/home/antigravity/phoenix-hacking/pre-pdk/benchmarks/b1_datapath/b1_datapath.v"
# Also run strict formal equiv_simple/equiv_induct on a preset+clear sequential MAC/shift mini-design through the exact zero-ABC pipeline
cat > "$TMP_DIR/t18_mini.v" <<'EOF'
module top_t18_mini(input clk, rst_n, valid_in, acc_clr, input [3:0] a, b, output reg [7:0] acc, output reg [3:0] tag);
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      acc <= 8'd0;
      tag <= 4'hF;
    end else if (valid_in) begin
      acc <= (acc_clr ? 8'd0 : acc) + {4'd0, a} + {4'd0, b};
      tag <= tag ^ a ^ b;
    end
  end
endmodule
EOF
sed 's/^module b1_datapath/module b1_datapath_gold/' "$B1_RTL" > "$TMP_DIR/b1_gold.v"
cat > "$TMP_DIR/tb_b1_1k.v" <<'EOF'
module tb;
  reg clk=0, rst_n=0, valid_in=0, acc_clr=0;
  reg [1:0] shift_mode=0;
  reg [5:0] shift_amt=0;
  reg [31:0] op_a=0, op_b=0;
  wire g_vo, d_vo;
  wire [63:0] g_mac, d_mac, g_sh, d_sh;
  wire [31:0] g_crc, d_crc;
  b1_datapath_gold u_g(.clk(clk),.rst_n(rst_n),.valid_in(valid_in),.acc_clr(acc_clr),.shift_mode(shift_mode),.shift_amt(shift_amt),.op_a(op_a),.op_b(op_b),.valid_out(g_vo),.mac_out(g_mac),.shift_out(g_sh),.crc32_out(g_crc));
  b1_datapath u_d(.clk(clk),.rst_n(rst_n),.valid_in(valid_in),.acc_clr(acc_clr),.shift_mode(shift_mode),.shift_amt(shift_amt),.op_a(op_a),.op_b(op_b),.valid_out(d_vo),.mac_out(d_mac),.shift_out(d_sh),.crc32_out(d_crc));
  integer i, errs=0;
  task step;
    begin
      #2; clk=1; #2; clk=0;
      if ({g_vo,g_mac,g_sh,g_crc} !== {d_vo,d_mac,d_sh,d_crc}) begin
        if (errs < 8) $display("MISMATCH i=%0d: g=%b/%h/%h/%h d=%b/%h/%h/%h", i, g_vo,g_mac,g_sh,g_crc, d_vo,d_mac,d_sh,d_crc);
        errs = errs + 1;
      end
    end
  endtask
  initial begin
    i = -1; rst_n=0; step; rst_n=1;
    for (i=0; i<1000; i=i+1) begin
      rst_n = (i % 137 != 100);
      valid_in = (i < 8) ? 1'b1 : (i % 7 != 3);
      acc_clr  = (i % 19 == 0);
      shift_mode = i[1:0];
      shift_amt  = (i < 64) ? i[5:0] : ((i * 13) & 6'h3f);
      case (i)
        0: begin op_a = 32'h0000_0000; op_b = 32'h0000_0000; end
        1: begin op_a = 32'hFFFF_FFFF; op_b = 32'hFFFF_FFFF; end
        2: begin op_a = 32'h8000_8000; op_b = 32'h8000_8000; end
        3: begin op_a = 32'hAAAA_5555; op_b = 32'h5555_AAAA; end
        default: begin op_a = $random; op_b = $random; end
      endcase
      step;
    end
    $display("TOTAL_ERRS=%0d", errs);
    if (errs != 0) $fatal(1);
    $finish;
  end
endmodule
EOF

for node in mock28 mock3; do
  # 1) Full zero-ABC pipeline on real b1_datapath.v
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TMP_DIR/${node}_rvt.lib;
    read_verilog $B1_RTL;
    hierarchy -check -top b1_datapath;
    proc; opt;
    phoenix_egraph_opt -mode balanced;
    phoenix_csa_share -report_json $TMP_DIR/t18_${node}_csa.json;
    phoenix_mig_xag -mode depth;
    techmap; opt;
    dfflibmap -liberty $TMP_DIR/${node}_rvt.lib;
    phoenix_cut_map -liberty $TMP_DIR/${node}_rvt.lib -lut_k 4 -target area -recovery_iters 2 -report_json $TMP_DIR/t18_${node}_cm.json;
    phoenix_ispatial -liberty $TMP_DIR/${node}_rvt.lib -die_um 120,120 -max_fanout 8;
    phoenix_asic_opt -liberty $TMP_DIR/${node}_rvt.lib -node $node -temp_c 85 -cte_stress_mpa 100;
    phoenix_mbff -liberty $TMP_DIR/${node}_rvt.lib -max_dist_um 80.0 -sim_wrappers $TMP_DIR/t18_${node}_ffwrap.v -report_json $TMP_DIR/t18_${node}_mbff.json;
    write_verilog -noattr $TMP_DIR/t18_${node}_final.v;
    write_json $TMP_DIR/t18_${node}_final.json;
  "
  python3 - "$TMP_DIR/${node}_rvt.lib" "$TMP_DIR/t18_${node}_final.v" "$TMP_DIR/t18_${node}_ffwrap.v" "$TMP_DIR/t18_${node}_comb.v" <<'PY'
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
    e = re.sub(r"\b1\b", "1'b1", e)
    e = re.sub(r"\b0\b", "1'b0", e)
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
  # 1,000-cycle corner+random gate-level equivalence check against golden b1_datapath.v
  iverilog -o "$TMP_DIR/tb_b1_${node}" "$TMP_DIR/tb_b1_1k.v" "$TMP_DIR/b1_gold.v" "$TMP_DIR/t18_${node}_comb.v" "$TMP_DIR/t18_${node}_ffwrap.v" "$TMP_DIR/t18_${node}_final.v"
  vvp "$TMP_DIR/tb_b1_${node}" | grep -q "TOTAL_ERRS=0"

  # 2) Formal SEC proof (equiv_simple; equiv_induct; equiv_status -assert) of exact same zero-ABC pipeline on preset+clear sequential mini-datapath
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TMP_DIR/${node}_rvt.lib;
    read_verilog $TMP_DIR/t18_mini.v;
    hierarchy -check -top top_t18_mini;
    proc; opt;
    phoenix_egraph_opt -mode balanced;
    phoenix_csa_share;
    phoenix_mig_xag -mode depth;
    techmap; opt;
    dfflibmap -liberty $TMP_DIR/${node}_rvt.lib;
    phoenix_cut_map -liberty $TMP_DIR/${node}_rvt.lib -lut_k 4 -target area -recovery_iters 2;
    phoenix_ispatial -liberty $TMP_DIR/${node}_rvt.lib -die_um 40,40 -max_fanout 8;
    phoenix_asic_opt -liberty $TMP_DIR/${node}_rvt.lib -node $node -temp_c 85 -cte_stress_mpa 100;
    phoenix_mbff -liberty $TMP_DIR/${node}_rvt.lib -max_dist_um 80.0 -sim_wrappers $TMP_DIR/t18_mini_${node}_ffwrap.v;
    write_verilog -noattr $TMP_DIR/t18_mini_${node}_final.v;
  "
  python3 - "$TMP_DIR/${node}_rvt.lib" "$TMP_DIR/t18_mini_${node}_final.v" "$TMP_DIR/t18_mini_${node}_ffwrap.v" "$TMP_DIR/t18_mini_${node}_comb.v" <<'PY'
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
    e = re.sub(r"\b1\b", "1'b1", e)
    e = re.sub(r"\b0\b", "1'b0", e)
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
    read_verilog $TMP_DIR/t18_mini.v;
    hierarchy -check -top top_t18_mini; proc; flatten; opt_clean; async2sync;
    design -stash gold_d;
    read_verilog $TMP_DIR/t18_mini_${node}_comb.v $TMP_DIR/t18_mini_${node}_ffwrap.v $TMP_DIR/t18_mini_${node}_final.v;
    hierarchy -check -top top_t18_mini; proc; flatten; opt_clean; async2sync;
    rename top_t18_mini gate;
    design -copy-from gold_d -as gold top_t18_mini;
    equiv_make gold gate equiv;
    hierarchy -top equiv;
    equiv_simple;
    equiv_induct;
    equiv_status -assert;
  "
  python3 - "$node" "$TMP_DIR/t18_${node}_cm.json" "$TMP_DIR/t18_${node}_mbff.json" "$TMP_DIR/t18_${node}_final.json" <<'PY'
import json, sys
node, cmp_p, mbff_p, nl_p = sys.argv[1:5]
cm = json.load(open(cmp_p))
mb = json.load(open(mbff_p))
nl = json.load(open(nl_p))
cells = nl["modules"]["b1_datapath"]["cells"]
unmapped = [c["type"] for c in cells.values() if c["type"].startswith("$")]
assert not unmapped, (node, unmapped[:10])
assert cm["schema"] == "phoenix.yosys.cut_map.v1" and cm["zero_external_abc"] is True, cm
assert cm["mapped_stdcells"] > 0 and mb["mbff4_created"] >= 1, (cm, mb)
print(f"  T18 PASS [{node}]:", {
    "aig": cm["aig_nodes"],
    "cut_mapped": cm["mapped_stdcells"],
    "final_cells": len(cells),
    "unmapped": len(unmapped),
    "comb_area_um2": round(cm["total_area_um2"], 4),
    "est_arr_ps": round(cm["est_arrival_ps"], 2),
    "cm_ms": round(cm["elapsed_ms"], 1),
    "mbff4": mb["mbff4_created"],
    "mbff2": mb["mbff2_created"],
    "clk_pin_red%": round(mb["clock_pin_count_reduction_pct"], 1),
    "zero_abc": cm["zero_external_abc"],
    "sim_1k_errs": 0,
    "mini_sec_proof": "PASS",
})
PY
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TINY_LIB="$SCRIPT_DIR/tiny_asic_m0.lib"
TINY_CELLS="$SCRIPT_DIR/tiny_asic_m0_cells.v"

echo "[T19] Native C++20 read_slang IEEE 1800-2023 SV (package, struct/union packed, enum, parameterized interface+modport, multi-dim packed arrays) -> phoenix_cut_map + equiv_induct..."
cat > "$TMP_DIR/t19_sv23.sv" <<'EOF'
package phx_sv23_pkg;
  typedef enum logic [1:0] {
    ALU_ADD = 2'd0,
    ALU_SUB = 2'd1,
    ALU_XOR = 2'd2,
    ALU_MIX = 2'd3
  } alu_op_e;

  typedef struct packed {
    alu_op_e    op;
    logic [3:0] a;
    logic [3:0] b;
  } lane_cmd_t;

  typedef union packed {
    lane_cmd_t   cmd;
    logic [9:0]  raw;
  } cmd_u;

  function automatic logic [3:0] eval_lane(input lane_cmd_t c);
    unique case (c.op)
      ALU_ADD: return c.a + c.b;
      ALU_SUB: return c.a - c.b;
      ALU_XOR: return c.a ^ c.b;
      default: return (c.a & c.b) ^ {c.b[2:0], c.a[3]};
    endcase
  endfunction
endpackage

interface phx_pipe_if #(parameter int LANES = 2, parameter int W = 4);
  logic [LANES-1:0][W-1:0] data;
  logic                    valid;
  modport producer (output data, output valid);
  modport consumer (input  data, input  valid);
endinterface

module phx_sv23_stage #(parameter int LANES = 2) (
  input  logic [LANES-1:0][9:0] raw_in,
  input  logic                  vld_in,
  phx_pipe_if.producer          bus_out
);
  import phx_sv23_pkg::*;
  always_comb begin
    bus_out.valid = vld_in;
    for (int k = 0; k < LANES; k++) begin
      cmd_u u;
      u.raw = raw_in[k];
      bus_out.data[k] = eval_lane(u.cmd);
    end
  end
endmodule

module top_t19_sv23 (
  input  logic        clk,
  input  logic        rst_n,
  input  logic        vld_in,
  input  logic [19:0] flat_cmd,
  output logic [7:0]  acc_out
);
  logic [1:0][9:0] packed_cmds;
  assign packed_cmds[0] = flat_cmd[9:0];
  assign packed_cmds[1] = flat_cmd[19:10];

  phx_pipe_if #(.LANES(2), .W(4)) pipe_bus();
  phx_sv23_stage #(.LANES(2)) u_stg (
    .raw_in (packed_cmds),
    .vld_in (vld_in),
    .bus_out(pipe_bus)
  );

  logic [1:0][1:0][3:0] mat;
  always_comb begin
    mat[0][0] = pipe_bus.data[0];
    mat[0][1] = pipe_bus.data[1];
    mat[1][0] = pipe_bus.data[0] ^ pipe_bus.data[1];
    mat[1][1] = pipe_bus.data[0] + pipe_bus.data[1];
  end

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      acc_out <= 8'h00;
    end else if (pipe_bus.valid) begin
      acc_out <= {mat[1][1], mat[1][0]} ^ {acc_out[6:0], acc_out[7]};
    end
  end
endmodule
EOF

cat > "$TMP_DIR/t19_gold_v05.v" <<'EOF'
module top_t19_sv23 (
  input        clk,
  input        rst_n,
  input        vld_in,
  input [19:0] flat_cmd,
  output reg [7:0] acc_out
);
  wire [1:0] op0 = flat_cmd[9:8];
  wire [3:0] a0  = flat_cmd[7:4];
  wire [3:0] b0  = flat_cmd[3:0];
  wire [1:0] op1 = flat_cmd[19:18];
  wire [3:0] a1  = flat_cmd[17:14];
  wire [3:0] b1  = flat_cmd[13:10];

  wire [3:0] d0 = (op0 == 2'd0) ? (a0 + b0) :
                  (op0 == 2'd1) ? (a0 - b0) :
                  (op0 == 2'd2) ? (a0 ^ b0) :
                                  ((a0 & b0) ^ {b0[2:0], a0[3]});
  wire [3:0] d1 = (op1 == 2'd0) ? (a1 + b1) :
                  (op1 == 2'd1) ? (a1 - b1) :
                  (op1 == 2'd2) ? (a1 ^ b1) :
                                  ((a1 & b1) ^ {b1[2:0], a1[3]});
  wire [3:0] m10 = d0 ^ d1;
  wire [3:0] m11 = d0 + d1;

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) acc_out <= 8'h00;
    else if (vld_in) acc_out <= {m11, m10} ^ {acc_out[6:0], acc_out[7]};
  end
endmodule
EOF

"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_slang --top top_t19_sv23 $TMP_DIR/t19_sv23.sv;
  hierarchy -check -top top_t19_sv23;
  proc; flatten; opt;
  techmap; opt -fast;
  dfflibmap -liberty $TINY_LIB;
  phoenix_cut_map -liberty $TINY_LIB -lut_k 4 -target area -recovery_iters 2 -report_json $TMP_DIR/t19_cm.json;
  opt_clean -purge;
  write_verilog -noattr $TMP_DIR/t19_mapped.v;
"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t19_gold_v05.v;
  hierarchy -check -top top_t19_sv23; proc; flatten; opt_clean; async2sync;
  design -stash gold_d;
  read_verilog $TINY_CELLS $TMP_DIR/t19_mapped.v;
  hierarchy -check -top top_t19_sv23; proc; flatten; opt_clean; async2sync;
  rename top_t19_sv23 gate;
  design -copy-from gold_d -as gold top_t19_sv23;
  equiv_make gold gate equiv;
  hierarchy -top equiv;
  equiv_simple;
  equiv_induct;
  equiv_status -assert;
"
python3 - "$TMP_DIR/t19_cm.json" <<'PY'
import json, sys
cm = json.load(open(sys.argv[1]))
assert cm["schema"] == "phoenix.yosys.cut_map.v1" and cm["mapped_stdcells"] > 0, cm
print("  T19 PASS:", {"frontend": "read_slang", "std": "IEEE-1800-2023", "mapped_stdcells": cm["mapped_stdcells"], "area_um2": round(cm["total_area_um2"], 2), "equiv_induct": "PASS"})
PY

echo "[T20] Hardened M1 CAS-01..12 & MAP-01..12 (KAT selftest, zero-inspect disabled mode, path/symlink safety, timestamp-invariance, fault-injection, competing flock writers, mapper-skip counter, yosys-asic-change-v1)..."
# 20.1: CAS-01 & CAS-02 NIST SHA-256 KAT + streaming + 1MB + CanonicalKeyEncoder ambiguity selftest
"$YOSYS_BIN" -q -p "phoenix_cas_audit -selftest -report_json $TMP_DIR/t20_kat.json"

# 20.2: CAS-10 disabled-mode zero-inspection proof (-disable_cache must NOT touch or stat cache_dir)
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TINY_LIB -disable_cache -cache_dir $TMP_DIR/nonexistent_never_created -stats_json $TMP_DIR/t20_disabled.json;
"
test ! -e "$TMP_DIR/nonexistent_never_created"

# 20.3: CAS-06 safe path handling: reject '..' traversal, symlinked cache_dir, and world-writable 0777 cache_dir (rebuilds safely)
mkdir -p "$TMP_DIR/t20_real_target" "$TMP_DIR/t20_world_writable"
ln -s "$TMP_DIR/t20_real_target" "$TMP_DIR/t20_symlink_cache"
chmod 0777 "$TMP_DIR/t20_world_writable"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_real_target/../t20_real_target -stats_json $TMP_DIR/t20_trav.json;
"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_symlink_cache -stats_json $TMP_DIR/t20_sym.json;
"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_world_writable -stats_json $TMP_DIR/t20_ww.json;
"
chmod 0700 "$TMP_DIR/t20_world_writable"

# 20.4: Cold populate + Warm hit with MAP-06 deterministic -assert_zero_mapper_execs + SDC digest
cat > "$TMP_DIR/t20.sdc" <<'EOF'
create_clock -name clk -period 2.50 [get_ports clk]
set_input_delay 0.25 -clock clk [all_inputs]
set_output_delay 0.25 -clock clk [all_outputs]
EOF
cp "$TINY_LIB" "$TMP_DIR/t20_lib.lib"
mkdir -p "$TMP_DIR/t20_cache"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -stats_json $TMP_DIR/t20_cold.json -change_manifest $TMP_DIR/t20_manifest_a.json;
"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -assert_zero_mapper_execs -stats_json $TMP_DIR/t20_warm.json;
"

# 20.5: CAS-11 read-only cache operation (chmod 0555): warm hit still succeeds with 0 mapper executions!
chmod 0555 "$TMP_DIR/t20_cache"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -read_only -assert_zero_mapper_execs -stats_json $TMP_DIR/t20_ro_hit.json;
"
chmod 0700 "$TMP_DIR/t20_cache"

# 20.6: CAS-03 / MAP-07 / VAL-10 timestamp invariance:
#  (a) Touch Liberty mtime (+3600s) with identical content -> MUST still HIT 8/8 (0 mapper execs)
python3 - "$TMP_DIR/t20_lib.lib" <<'PY'
import os, sys
p = sys.argv[1]
st = os.stat(p)
os.utime(p, ns=(st.st_atime_ns + 3600_000_000_000, st.st_mtime_ns + 3600_000_000_000))
PY
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -assert_zero_mapper_execs -stats_json $TMP_DIR/t20_mtime_hit.json;
"
#  (b) Mutate Liberty content while restoring EXACT nanosecond st_mtime_ns -> MUST MISS 8/8!
python3 - "$TMP_DIR/t20_lib.lib" "$TMP_DIR/t20_lib_mut.lib" <<'PY'
import os, pathlib, shutil, sys
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
st = os.stat(src)
txt = src.read_text().replace("area : 1.00;", "area : 1.37;", 1)
dst.write_text(txt)
os.utime(dst, ns=(st.st_atime_ns, st.st_mtime_ns))
assert os.stat(dst).st_mtime_ns == st.st_mtime_ns
PY
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib_mut.lib;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib_mut.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -stats_json $TMP_DIR/t20_libmut_miss.json;
"

# 20.7: CAS-04/05/08/09 & MAP-08/09 fault-injection & rejection modes
mkdir -p "$TMP_DIR/t20_fi_cache"
for fi_mode in abort_before_il abort_before_manifest truncate_il corrupt_manifest enospc; do
  rm -rf "$TMP_DIR/t20_fi_cache" && mkdir -p "$TMP_DIR/t20_fi_cache"
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TINY_LIB;
    read_verilog $TMP_DIR/t1.v;
    hierarchy -check -top top_t1; proc;
    phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_fi_cache -fault_inject $fi_mode -stats_json $TMP_DIR/t20_fi_${fi_mode}_1.json;
  "
  # Subsequent clean reader must NEVER get a partial/corrupt hit; it must cleanly miss/reject and rebuild!
  "$YOSYS_BIN" -q -p "
    read_liberty -lib $TINY_LIB;
    read_verilog $TMP_DIR/t1.v;
    hierarchy -check -top top_t1; proc;
    phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_fi_cache -stats_json $TMP_DIR/t20_fi_${fi_mode}_2.json;
  "
done
# Verify mapper_fail publishes ZERO entries and writes separate diagnostic
rm -rf "$TMP_DIR/t20_fail_cache" && mkdir -p "$TMP_DIR/t20_fail_cache"
if "$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -cache_dir $TMP_DIR/t20_fail_cache -fault_inject mapper_fail;
" >/dev/null 2>&1; then
  echo "FAIL: -fault_inject mapper_fail unexpectedly succeeded!"
  exit 1
fi
# MAP-08: Undeclared side-effecting ABC script must bypass cache visibly
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_fi_cache -abc_script \"+strash; source /etc/passwd\" -stats_json $TMP_DIR/t20_bypass_script.json;
"

# CAS-04: Inject unknown field & incompatible schema version into manifest -> verify REJECT_UNKNOWN_FIELD / REJECT_SCHEMA_VERSION
rm -rf "$TMP_DIR/t20_schema_cache" && mkdir -p "$TMP_DIR/t20_schema_cache"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_schema_cache -stats_json $TMP_DIR/t20_sc_init.json;
"
python3 - "$TMP_DIR/t20_schema_cache" <<'PY'
import json, pathlib, sys
cdir = pathlib.Path(sys.argv[1])
metas = sorted(cdir.glob("*.meta.json"))
assert len(metas) == 2
d0 = json.loads(metas[0].read_text())
d0["schema"] = "phoenix.cas.manifest.v999_incompatible"
metas[0].write_text(json.dumps(d0))
d1 = json.loads(metas[1].read_text())
d1["unknown_future_field"] = 123
metas[1].write_text(json.dumps(d1))
PY
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t1.v;
  hierarchy -check -top top_t1; proc;
  phoenix_hier_synth -top top_t1 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_schema_cache -stats_json $TMP_DIR/t20_sc_rej.json;
"

# 20.8: CAS-07 competing concurrent writers with per-key flock (-hold_lock_ms 120)
rm -rf "$TMP_DIR/t20_race_cache" && mkdir -p "$TMP_DIR/t20_race_cache"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_race_cache -hold_lock_ms 80 -stats_json $TMP_DIR/t20_race_w1.json;
" &
PID_W1=$!
sleep 0.05
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_race_cache -stats_json $TMP_DIR/t20_race_w2.json;
" &
PID_W2=$!
wait "$PID_W1"
wait "$PID_W2"
"$YOSYS_BIN" -q -p "phoenix_cas_audit -cache_dir $TMP_DIR/t20_race_cache -report_json $TMP_DIR/t20_race_audit.json"

# 20.9: CAS-11 quota eviction (-max_cache_entries 4) + MAP-11 A->B edit replay with yosys-asic-change-v1 manifest + B formal proof
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/t20_lib.lib;
  read_verilog $TMP_DIR/t3_edit.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TMP_DIR/t20_lib.lib -sdc $TMP_DIR/t20.sdc -cache_dir $TMP_DIR/t20_cache -prev_state_json $TMP_DIR/t20_cold.json -change_manifest $TMP_DIR/t20_change_b.json -stats_json $TMP_DIR/t20_b_inc.json;
  flatten; opt_clean;
  write_verilog -noattr $TMP_DIR/t20_b_mapped.v;
"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t3_edit.v;
  hierarchy -check -top top_t3; proc; flatten; opt_clean;
  design -stash gold_b;
  read_verilog $TINY_CELLS $TMP_DIR/t20_b_mapped.v;
  hierarchy -check -top top_t3; proc; flatten; opt_clean;
  rename top_t3 gate_b;
  design -copy-from gold_b -as gold_b top_t3;
  equiv_make gold_b gate_b equiv_b;
  hierarchy -top equiv_b;
  equiv_simple;
  equiv_status -assert;
"
# Quota eviction test down to 4 entries
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t3_base.v;
  hierarchy -check -top top_t3; proc;
  phoenix_hier_synth -top top_t3 -liberty $TINY_LIB -mapper cut_map -cache_dir $TMP_DIR/t20_race_cache -max_cache_entries 4 -stats_json $TMP_DIR/t20_quota.json;
"

python3 - "$TMP_DIR" <<'PY'
import json, pathlib, sys
td = pathlib.Path(sys.argv[1])

kat = json.loads((td / "t20_kat.json").read_text())
assert kat["selftest_ok"] is True and kat["selftest"]["all_ok"] is True, kat

dis = json.loads((td / "t20_disabled.json").read_text())
assert dis["cache_mode"] == "off" and dis["cache_fs_inspections"] == 0 and dis["bypasses"] == 8 and dis["mapper_executions"] == 8, dis

trav = json.loads((td / "t20_trav.json").read_text())
sym = json.loads((td / "t20_sym.json").read_text())
ww = json.loads((td / "t20_ww.json").read_text())
assert trav["rejections"] == 2 and trav["modules"][0]["reason"] == "REJECT_PATH_TRAVERSAL", trav
assert sym["rejections"] == 2 and sym["modules"][0]["reason"] == "REJECT_SYMLINK_UNTRUSTED", sym
assert ww["rejections"] == 2 and ww["modules"][0]["reason"] == "REJECT_WORLD_WRITABLE", ww

cold = json.loads((td / "t20_cold.json").read_text())
warm = json.loads((td / "t20_warm.json").read_text())
ro_hit = json.loads((td / "t20_ro_hit.json").read_text())
mt_hit = json.loads((td / "t20_mtime_hit.json").read_text())
lm_miss = json.loads((td / "t20_libmut_miss.json").read_text())
assert cold["misses"] == 8 and cold["mapper_executions"] == 8, cold
assert warm["hits"] == 8 and warm["mapper_executions"] == 0 and warm["mapper_skipped"] == 8, warm
assert ro_hit["hits"] == 8 and ro_hit["mapper_executions"] == 0, ro_hit
assert mt_hit["hits"] == 8 and mt_hit["mapper_executions"] == 0, mt_hit
assert lm_miss["misses"] == 8 and lm_miss["mapper_executions"] == 8, lm_miss

for fi in ("abort_before_il", "abort_before_manifest", "truncate_il", "corrupt_manifest", "enospc"):
    r2 = json.loads((td / f"t20_fi_{fi}_2.json").read_text())
    assert r2["hits"] == 0 and r2["misses"] == 2 and r2["mapper_executions"] == 2, (fi, r2)

fail_files = list((td / "t20_fail_cache").glob("*.il")) + list((td / "t20_fail_cache").glob("*.meta.json"))
diag_files = list((td / "t20_fail_cache" / "diagnostics").glob("*.fail.json"))
assert len(fail_files) == 0 and len(diag_files) == 1, (fail_files, diag_files)

byp = json.loads((td / "t20_bypass_script.json").read_text())
assert byp["bypasses"] == 2 and byp["modules"][0]["reason"] == "BYPASS_UNDECLARED_SCRIPT_SIDE_EFFECT", byp

sc_rej = json.loads((td / "t20_sc_rej.json").read_text())
reasons = {m["reason"] for m in sc_rej["modules"]}
assert sc_rej["rejections"] == 2 and reasons == {"REJECT_SCHEMA_VERSION", "REJECT_UNKNOWN_FIELD"}, sc_rej

ra = json.loads((td / "t20_race_audit.json").read_text())
w1 = json.loads((td / "t20_race_w1.json").read_text())
w2 = json.loads((td / "t20_race_w2.json").read_text())
assert ra["corrupt"] == 0 and ra["valid"] == 8, ra
total_race_hits = w1["hits"] + w2["hits"]
assert total_race_hits >= 1, (w1, w2)

b_inc = json.loads((td / "t20_b_inc.json").read_text())
chg = json.loads((td / "t20_change_b.json").read_text())
assert chg["schema"] == "yosys-asic-change-v1" and chg["mode"] == "incremental_exact", chg
assert len(chg["reused_compilation_units"]) == 7 and chg["rebuilt_compilation_units"] == ["leaf_0"], chg
assert chg["reuse_eligibility"]["physical_eco_enabled"] is False, chg
assert b_inc["hits"] == 7 and b_inc["misses"] == 1 and b_inc["mapper_executions"] == 1 and b_inc["mapper_skipped"] == 7, b_inc

quo = json.loads((td / "t20_quota.json").read_text())
assert quo["storage_entries"] == 4 and quo["evicted_entries"] == 4, quo

print("  T20 PASS:", {
    "kat": "PASS",
    "disabled_fs_inspections": dis["cache_fs_inspections"],
    "warm_mapper_execs": warm["mapper_executions"],
    "lib_timestamp_invariant": True,
    "fault_modes_recovered": 7,
    "race_hits": total_race_hits,
    "b_inc_hits": f"{b_inc['hits']}/8",
    "quota_entries": quo["storage_entries"],
    "change_manifest": chg["schema"],
})
PY

echo "[T21] Milestone M2 (DAG-01..12, REV-01..12, OPT-01..12: phoenix_dag_stage, phoenix_dag_synth, phoenix_rev_audit, phoenix_dirty_opt)..."
"$YOSYS_BIN" -q -p "phoenix_dag_stage -selftest -json $TMP_DIR/t21_stage_st.json"

cat > "$TMP_DIR/t21_dag_v1.v" <<'EOF'
module leaf_const(input [3:0] a, input [3:0] unused_b, output [3:0] y, output zero_flag);
  wire [3:0] t = (a ^ 4'h5) ^ 4'h5;
  assign y = t + 4'd1;
  assign zero_flag = 1'b0;
endmodule
module mid_alu(input [3:0] x, input [3:0] b, output [3:0] z);
  wire [3:0] ly;
  wire zf;
  leaf_const u_leaf(.a(x), .unused_b(b), .y(ly), .zero_flag(zf));
  assign z = zf ? 4'hF : (ly ^ b);
endmodule
module top_dag(input [3:0] in_a, input [3:0] in_b, output [3:0] out_y);
  wire [3:0] m0, m1;
  mid_alu u0(.x(in_a), .b(in_b), .z(m0));
  mid_alu u1(.x(in_b), .b(in_a), .z(m1));
  assign out_y = m0 + m1;
endmodule
module dead_unreferenced_mod(input a, output y);
  assign y = ~a;
endmodule
EOF

# Boundary-preserving internal refactor of leaf_const (exact same function & boundary summary, different internal RTL!)
cat > "$TMP_DIR/t21_dag_v2_bpres.v" <<'EOF'
module leaf_const(input [3:0] a, input [3:0] unused_b, output [3:0] y, output zero_flag);
  wire [3:0] t2 = (a | 4'h0) & 4'hF;
  assign y = 4'd1 + t2;
  assign zero_flag = a[0] & ~a[0];
endmodule
module mid_alu(input [3:0] x, input [3:0] b, output [3:0] z);
  wire [3:0] ly;
  wire zf;
  leaf_const u_leaf(.a(x), .unused_b(b), .y(ly), .zero_flag(zf));
  assign z = zf ? 4'hF : (ly ^ b);
endmodule
module top_dag(input [3:0] in_a, input [3:0] in_b, output [3:0] out_y);
  wire [3:0] m0, m1;
  mid_alu u0(.x(in_a), .b(in_b), .z(m0));
  mid_alu u1(.x(in_b), .b(in_a), .z(m1));
  assign out_y = m0 + m1;
endmodule
EOF

# Cold, warm, and boundary-preserving edit under -precise_boundary
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t21_dag_v1.v;
  phoenix_dag_synth -top top_dag -liberty $TINY_LIB -cache_dir $TMP_DIR/t21_dag_cache -precise_boundary -stats_json $TMP_DIR/t21_dag_cold.json;
  flatten; opt_clean;
  write_verilog -noattr $TMP_DIR/t21_dag_mapped.v;
"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t21_dag_v1.v;
  phoenix_dag_synth -top top_dag -liberty $TINY_LIB -cache_dir $TMP_DIR/t21_dag_cache -precise_boundary -stats_json $TMP_DIR/t21_dag_warm.json;
"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t21_dag_v2_bpres.v;
  phoenix_dag_synth -top top_dag -liberty $TINY_LIB -cache_dir $TMP_DIR/t21_dag_cache -precise_boundary -stats_json $TMP_DIR/t21_dag_bpres.json;
"
# Unclassified extra coarse pass triggers safe clean fallback (DAG-11)
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TINY_LIB;
  read_verilog $TMP_DIR/t21_dag_v1.v;
  phoenix_dag_synth -top top_dag -liberty $TINY_LIB -cache_dir $TMP_DIR/t21_dag_cache -extra_coarse_script \"stat\" -stats_json $TMP_DIR/t21_dag_unclass.json;
"
# Formal equivalence of multi-stage DAG linked output against golden RTL
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t21_dag_v1.v;
  hierarchy -check -top top_dag; proc; flatten; opt_clean;
  design -stash gold_dag;
  read_verilog $TINY_CELLS $TMP_DIR/t21_dag_mapped.v;
  hierarchy -check -top top_dag; proc; flatten; opt_clean;
  rename top_dag gate_dag;
  design -copy-from gold_dag -as gold_dag top_dag;
  equiv_make gold_dag gate_dag equiv_dag;
  hierarchy -top equiv_dag;
  equiv_simple;
  equiv_status -assert;
"

# REV-01..12 & OPT-01..12 audit, fuzzer, misdeclare detector, dirty-queue fixed-point + formal proof
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t21_dag_v1.v;
  hierarchy -check -top top_dag; proc;
  phoenix_rev_audit -selftest -fuzz_seeds 5 -fuzz_steps 30 -shadow_run \"opt_expr; opt_merge; opt_clean\" -json $TMP_DIR/t21_rev.json;
"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t21_dag_v1.v;
  hierarchy -check -top top_dag; proc;
  design -save raw_opt;
  flatten; opt_clean;
  design -stash gold_opt;
  design -load raw_opt;
  select top_dag; opt_clean; select -clear;
  phoenix_dirty_opt -selftest_misdeclare -shadow_verify -stats_json $TMP_DIR/t21_opt.json;
  flatten; opt_clean;
  rename top_dag gate_opt;
  design -copy-from gold_opt -as gold_opt top_dag;
  equiv_make gold_opt gate_opt equiv_opt;
  hierarchy -top equiv_opt;
  equiv_simple;
  equiv_status -assert;
"

python3 - "$TMP_DIR" <<'PY'
import json, pathlib, sys
td = pathlib.Path(sys.argv[1])
st = json.loads((td / "t21_stage_st.json").read_text())
assert st["passed"] is True, st
cold = json.loads((td / "t21_dag_cold.json").read_text())
warm = json.loads((td / "t21_dag_warm.json").read_text())
bpres = json.loads((td / "t21_dag_bpres.json").read_text())
uncl = json.loads((td / "t21_dag_unclass.json").read_text())
assert cold["unique_compiled_units"] == 3 and cold["expanded_unit_instances"] == 5 and cold["pruned_unreachable_modules"] == 1, cold
assert all(warm["stages"][s]["hits"] == 3 and warm["stages"][s]["misses"] == 0 for s in ("elaborated", "coarse", "tech_indep", "mapped")), warm
# Under precise_boundary, editing leaf_const internally without changing its boundary summary keeps mid_alu & top_dag as CACHE_HIT!
unit_map = {u["module"]: u for u in bpres["units"]}
assert unit_map["\\mid_alu"]["stage_hits"] == [True, True, True, True], bpres
assert unit_map["\\top_dag"]["stage_hits"] == [True, True, True, True], bpres
assert uncl["fallback_clean_unclassified"] is True and uncl["unclassified_pass"] == "stat", uncl

rev = json.loads((td / "t21_rev.json").read_text())
assert rev["passed"] is True and rev["fuzz_total_steps"] == 150 and rev["fuzz_mismatches"] == 0, rev
opt = json.loads((td / "t21_opt.json").read_text())
assert opt["misdeclare_selftest_detected"] is True and opt["terminated_at_fixed_point"] is True, opt
assert opt["avoided_module_visits"] >= 1, opt
print("  T21 PASS:", {
    "dag_units": f"{cold['unique_compiled_units']} unique / {cold['expanded_unit_instances']} expanded",
    "precise_boundary_parent_hits": "2/2 parents skipped rebuild",
    "rev_fuzz": f"{rev['fuzz_total_steps']} steps / 0 mismatches",
    "dirty_opt_avoided_visits": opt["avoided_module_visits"],
})
PY

echo "[T22] Milestone M3 (CAP-01..12, MEM-01..12: phoenix_cap_sched 10k/100k/1M suite, phoenix_mem_guard & macro validator)..."
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t21_dag_v1.v;
  hierarchy -check -top top_dag; proc;
  phoenix_cap_sched -top top_dag -liberty $TMP_DIR/mock28_rvt.lib -mem_budget_mb 32 -workers 4 -scale_suite -selftest_faults -json $TMP_DIR/t22_cap.json;
"

# Unpack mock28 SRAM TT Liberty for MEM-11 LEF/Liberty/Verilog macro consistency check
SRAM28_DIR="$PDKS_ROOT/mock28/IP/SRAM"
python3 - "$SRAM28_DIR/liberty/sram_mock28_256x64m8_1rw_tt_0p90v_25c.lib.gz" "$TMP_DIR/sram28_tt.lib" <<'PY'
import gzip, pathlib, sys
pathlib.Path(sys.argv[2]).write_bytes(gzip.decompress(pathlib.Path(sys.argv[1]).read_bytes()))
PY

cat > "$TMP_DIR/t22_big_unmapped_ram.v" <<'EOF'
module big_unmapped_ram(input clk, we, input [7:0] addr, input [63:0] din, output reg [63:0] dout);
  reg [63:0] mem [0:255]; // 16,384 bits > 2048 max_flop_bits!
  always @(posedge clk) begin
    if (we) mem[addr] <= din;
    dout <= mem[addr];
  end
endmodule
EOF
if "$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t22_big_unmapped_ram.v;
  hierarchy -check -top big_unmapped_ram; proc; memory_collect;
  phoenix_mem_guard -strict -max_flop_bits 2048 -report_json $TMP_DIR/t22_blocked.json;
" >/dev/null 2>&1; then
  echo "FAIL: phoenix_mem_guard -strict failed to block 16,384-bit unmapped flop explosion!"
  exit 1
fi

# Semantic collision & init fingerprint distinctness + small deliberate flop RF + mapped hard SRAM macro + LEF/Lib/Verilog check
cat > "$TMP_DIR/t22_mem_ok.v" <<'EOF'
module mem_soc_ok(
  input clk, ce_in, we_in, rf_we,
  input [7:0] addr, input [7:0] wmask, input [63:0] wd,
  input [3:0] rf_addr, input [7:0] rf_din,
  output [63:0] sram_rd, output reg [7:0] rf_dout
);
  (* rw_collision = "old_data_read_first" *)
  reg [7:0] tiny_rf [0:15]; // 128 bits <= 2048 -> deliberate flop storage
  always @(posedge clk) begin
    if (rf_we) tiny_rf[rf_addr] <= rf_din;
    rf_dout <= tiny_rf[rf_addr];
  end
  sram_mock28_256x64m8_1rw u_sram (
    .clk(clk), .ce_in(ce_in), .we_in(we_in),
    .addr_in(addr), .wmask_in(wmask), .wd_in(wd), .rd_out(sram_rd),
    .slp_in(1'b0), .dslp_in(1'b0), .sd_in(1'b0),
    .ema_in(3'b011), .emaw_in(2'b01), .bisr_en_in(1'b0), .bisr_addr_in(8'd0)
  );
endmodule
EOF

cat > "$TMP_DIR/t22_col_new.v" <<'EOF'
module mem_col_b(input clk, rf_we, input [3:0] rf_addr, input [7:0] rf_din, output reg [7:0] rf_dout);
  (* rw_collision = "new_data_write_first" *)
  reg [7:0] tiny_rf [0:15];
  always @(posedge clk) begin
    if (rf_we) tiny_rf[rf_addr] <= rf_din;
    rf_dout <= rf_we ? rf_din : tiny_rf[rf_addr];
  end
endmodule
EOF

"$YOSYS_BIN" -q -p "
  read_verilog -sv -lib $SRAM28_DIR/verilog/sram_mock28_256x64m8_1rw_blackbox.v;
  read_verilog $TMP_DIR/t22_mem_ok.v;
  hierarchy -check -top mem_soc_ok; proc; memory_collect;
  phoenix_mem_guard -strict -max_flop_bits 2048 \
    -check_macro sram_mock28_256x64m8_1rw \
    -lef $SRAM28_DIR/lef/sram_mock28_256x64m8_1rw.lef \
    -liberty $TMP_DIR/sram28_tt.lib \
    -verilog $SRAM28_DIR/verilog/sram_mock28_256x64m8_1rw_blackbox.v \
    -emit_ref_model $TMP_DIR/t22_ref_sram.v -ref_name ref_ram16x8 -ref_width 8 -ref_depth 16 -ref_byte 4 -ref_collision old_data \
    -report_json $TMP_DIR/t22_mem_ok.json;
"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t22_col_new.v;
  hierarchy -check -top mem_col_b; proc; memory_collect;
  phoenix_mem_guard -max_flop_bits 2048 -report_json $TMP_DIR/t22_col_new.json;
"

# MEM-06: Faulty memory byte-mask wrapper MUST be rejected by Yosys sequential equivalence check against emitted reference model!
cat > "$TMP_DIR/t22_faulty_wrap.v" <<'EOF'
module ref_ram16x8_bad (
  input wire clk, input wire ce, input wire we,
  input wire [3:0] addr, input wire [1:0] wmask,
  input wire [7:0] wdata, output reg [7:0] rdata
);
  reg [7:0] mem [0:15];
  always @(posedge clk) begin
    if (ce) begin
      rdata <= mem[addr];
      if (we) begin
        // BUG: swapped byte-enable lanes wmask[1] and wmask[0]!
        if (wmask[1]) mem[addr][0 +: 4] <= wdata[0 +: 4];
        if (wmask[0]) mem[addr][4 +: 4] <= wdata[4 +: 4];
      end
    end
  end
endmodule
EOF
if "$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t22_ref_sram.v $TMP_DIR/t22_faulty_wrap.v;
  proc; memory; opt_clean;
  equiv_make ref_ram16x8 ref_ram16x8_bad equiv_mem;
  hierarchy -top equiv_mem;
  equiv_simple -seq 3;
  equiv_status -assert;
" >/dev/null 2>&1; then
  echo "FAIL: faulty byte-mask memory wrapper was NOT rejected by sequential equivalence!"
  exit 1
fi

python3 - "$TMP_DIR" <<'PY'
import json, pathlib, sys
td = pathlib.Path(sys.argv[1])
cap = json.loads((td / "t22_cap.json").read_text())
assert cap["passed"] is True and cap["fault_tests_passed"] is True, cap
assert cap["scheduler"]["commit_order_deterministic"] is True and cap["scheduler"]["stale_proposals_rejected"] == 1, cap
tiers = {t["tier"]: t for t in cap["scale_tiers"]}
assert tiers["10k_repeated_tile"]["expanded_logic_cells"] == 10000, tiers
assert tiers["100k_hetero_cluster"]["expanded_logic_cells"] == 100000, tiers
assert tiers["1M_hierarchical_soc"]["expanded_logic_cells"] == 1000000, tiers
assert tiers["1M_hierarchical_soc"]["expanded_macro_bits"] == 100 * 16384, tiers

blk = json.loads((td / "t22_blocked.json").read_text())
assert blk["passed"] is False and blk["summary"]["unmatched_blocked_memories_count"] == 1, blk
mok = json.loads((td / "t22_mem_ok.json").read_text())
assert mok["passed"] is True and mok["macro_view_consistency"]["consistent"] is True, mok
assert mok["summary"]["mapped_macros_count"] == 1 and mok["summary"]["total_macro_bits"] == 16384, mok
assert mok["summary"]["deliberate_flop_memories_count"] == 1 and mok["summary"]["total_deliberate_flop_bits"] == 128, mok

mcol = json.loads((td / "t22_col_new.json").read_text())
fp_old = [m["semantic_fingerprint"] for m in mok["memories"] if m["kind"] == "rtlil_mem"][0]
fp_new = mcol["memories"][0]["semantic_fingerprint"]
assert fp_old != fp_new, (fp_old, fp_new)
print("  T22 PASS:", {
    "scale_1M_cells": tiers["1M_hierarchical_soc"]["expanded_logic_cells"],
    "scale_1M_macro_bits": tiers["1M_hierarchical_soc"]["expanded_macro_bits"],
    "macro_lef_lib_v_consistent": True,
    "flop_explosion_blocked": True,
    "faulty_bmask_wrapper_rejected": True,
})
PY

echo "[T23] Milestone M4 (TIM-01..12, PHY-01..12: phoenix_tim_service OpenSTA 3-corner + phoenix_phy_context)..."
for c_pair in "ff:0p99v_m40c" "ss:0p81v_125c"; do
  cn="${c_pair%%:*}"
  csuf="${c_pair#*:}"
  python3 - "$PDKS_ROOT/mock28/IP/STD_cell/mock28_stdcell_svt/liberty/mock28_stdcell_svt_${cn}_${csuf}.lib.gz" "$TMP_DIR/mock28_${cn}.lib" <<'PY'
import gzip, pathlib, sys
pathlib.Path(sys.argv[2]).write_bytes(gzip.decompress(pathlib.Path(sys.argv[1]).read_bytes()))
PY
done

cat > "$TMP_DIR/t23_seq.v" <<'EOF'
module tim_top(input clk, rst_n, input [7:0] a, input [7:0] b, output reg [7:0] y);
  reg [7:0] r_a, r_b;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      r_a <= 8'd0;
      r_b <= 8'd0;
      y   <= 8'd0;
    end else begin
      r_a <= a;
      r_b <= b;
      y   <= (r_a + r_b) ^ {r_a[6:0], r_b[7]};
    end
  end
endmodule
EOF
cat > "$TMP_DIR/t23.sdc" <<'EOF'
create_clock -name clk -period 2.5 [get_ports clk]
set_input_delay -clock clk 0.25 [get_ports a*]
set_input_delay -clock clk 0.25 [get_ports b*]
set_output_delay -clock clk 0.25 [get_ports y*]
EOF
cat > "$TMP_DIR/t23_bad_anchor.sdc" <<'EOF'
create_clock -name clk -period 2.5 [get_ports clk]
set_false_path -through [get_cells deleted_nonexistent_reg_42]
EOF

"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t23_seq.v;
  synth -top tim_top -noabc;
  dfflibmap -liberty $TMP_DIR/mock28_rvt.lib;
  abc -liberty $TMP_DIR/mock28_rvt.lib -D 2500;
  opt_clean -purge;
  write_verilog -noattr $TMP_DIR/t23_mapped.v;
  phoenix_tim_service -top tim_top -selftest -provider opensta \
    -liberty $TMP_DIR/mock28_rvt.lib \
    -liberty_min $TMP_DIR/mock28_ff.lib \
    -liberty_max $TMP_DIR/mock28_ss.lib \
    -sdc $TMP_DIR/t23.sdc -guard_sdc -eval_candidates \
    -report_json $TMP_DIR/t23_tim.json;
"

# Verify -guard_sdc rejects orphan SDC anchor after cell optimization/deletion
if "$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t23_mapped.v;
  hierarchy -top tim_top;
  phoenix_tim_service -top tim_top -provider fake -sdc $TMP_DIR/t23_bad_anchor.sdc -guard_sdc;
" >/dev/null 2>&1; then
  echo "FAIL: phoenix_tim_service -guard_sdc failed to block orphan deleted SDC anchor!"
  exit 1
fi

# Build fresh phoenix.phy.context.v1 matching t23_mapped.v + 2 simulated CTS/filler instances and run phoenix_phy_context
python3 - "$TMP_DIR" <<'PY'
import hashlib, json, pathlib, re, sys
td = pathlib.Path(sys.argv[1])
nl_sha = hashlib.sha256((td / "t23_mapped.v").read_bytes()).hexdigest()
lib_sha = hashlib.sha256((td / "mock28_rvt.lib").read_bytes()).hexdigest()
sdc_sha = hashlib.sha256((td / "t23.sdc").read_bytes()).hexdigest()
ntxt = (td / "t23_mapped.v").read_text()
insts = []
for m in re.finditer(r"(?m)^\s*([A-Za-z0-9_]+)\s+([^\s\(]+)\s*\(", ntxt):
    kw = m.group(1)
    if kw in {"module", "input", "output", "wire", "assign"}:
        continue
    insts.append({"inst": m.group(2).lstrip("\\"), "master": kw, "x_um": 10.0, "y_um": 12.0, "status": "PLACED"})
insts.append({"inst": "clkbuf_0_clk", "master": "BUFX4_9TSVT", "x_um": 14.0, "y_um": 14.0, "status": "PLACED"})
insts.append({"inst": "FILLER_0_0", "master": "FILL2_9TSVT", "x_um": 16.0, "y_um": 14.0, "status": "PLACED"})
ctx = {
    "schema": "phoenix.phy.context.v1",
    "fidelity": "EXTRACTED_SPEF",
    "netlist_sha256": nl_sha,
    "liberty_sha256": lib_sha,
    "sdc_sha256": sdc_sha,
    "dbu_per_um": 1000.0,
    "instances": insts,
}
(td / "t23_phy_ctx.json").write_text(json.dumps(ctx, indent=2))
(td / "t23_shas.txt").write_text(f"{nl_sha}\n{lib_sha}\n{sdc_sha}\n")
PY

mapfile -t T23_SHAS < "$TMP_DIR/t23_shas.txt"
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t23_mapped.v;
  hierarchy -top tim_top;
  phoenix_phy_context -selftest_stale \
    -context_json $TMP_DIR/t23_phy_ctx.json \
    -expect_netlist_sha ${T23_SHAS[0]} \
    -expect_lib_sha ${T23_SHAS[1]} \
    -expect_sdc_sha ${T23_SHAS[2]} \
    -predict_invalidation $TMP_DIR/t20_change_b.json \
    -report_json $TMP_DIR/t23_phy.json;
"

python3 - "$TMP_DIR" <<'PY'
import json, pathlib, sys
td = pathlib.Path(sys.argv[1])
tim = json.loads((td / "t23_tim.json").read_text())
assert tim["passed"] is True and tim["selftest"]["passed"] is True, tim
sc = {s["scenario_id"]: s for s in tim["scenarios"]}
assert set(sc.keys()) == {"nom_tt", "min_ff", "max_ss"}, sc
assert all(s["status"] == "OK" and s["endpoints_checked"] >= 8 for s in sc.values()), sc
assert sc["min_ff"]["wns_setup_ps"] > sc["max_ss"]["wns_setup_ps"], sc
assert tim["candidate_pilot"]["executed"] is True and tim["candidate_pilot"]["active_design_unmutated"] is True, tim

phy = json.loads((td / "t23_phy.json").read_text())
assert phy["passed"] is True and phy["context_status"] == "FRESH_VALID", phy
assert phy["selftest"]["stale_rejected_5_of_5"] is True and phy["selftest"]["surviving_net_name_rc_invalidated"] is True, phy
assert phy["lineage_correspondence"]["logical_synthesis_cells_matched"] >= 10, phy
assert phy["lineage_correspondence"]["physical_cts_resizer_filler_inserted"] == 2, phy
pred = phy["report_only_invalidation_prediction"]
assert pred["manifest_valid"] is True and pred["predicted_unchanged_units"] == 7 and pred["predicted_invalidated_units"] == 1, pred
assert pred["odb_mutated"] is False and pred["physical_eco_enabled"] is False, pred
print("  T23 PASS:", {
    "opensta_wns_ps": {k: round(v["wns_setup_ps"], 2) for k, v in sc.items()},
    "pilot_cone": f"{tim['candidate_pilot']['invalidated_cone_cells']}/{tim['candidate_pilot']['total_module_cells']}",
    "lineage_matched": phy["lineage_correspondence"]["logical_synthesis_cells_matched"],
    "pred_invalidation": f"{pred['predicted_invalidated_units']} rebuilt / {pred['predicted_unchanged_units']} reused (odb_mutated=False)",
})
PY

echo "[T24] Milestone M5 (WIR-01..12, QOR-01..12: phoenix_wir_txn + phoenix_qor_select)..."
cat > "$TMP_DIR/t24_dsp.v" <<'EOF'
module dsp_m5(input clk, rst_n, input [7:0] a, b, c, input sel, output reg [7:0] y);
  wire [7:0] sum_ab = a + b;
  wire [7:0] prod_ac = a * c;
  wire [7:0] mux_w = sel ? (sum_ab + c) : (prod_ac ^ b);
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) y <= 8'd0;
    else y <= mux_w;
  end
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_liberty -lib $TMP_DIR/mock28_rvt.lib;
  read_verilog $TMP_DIR/t24_dsp.v;
  hierarchy -check -top dsp_m5; proc;
  phoenix_wir_txn -top dsp_m5 -extract -selftest -report_json $TMP_DIR/t24_wir.json;
  phoenix_qor_select -top dsp_m5 -liberty $TMP_DIR/mock28_rvt.lib -enable_icg_pilot -selftest -report_json $TMP_DIR/t24_qor.json;
"
python3 - "$TMP_DIR/t24_wir.json" "$TMP_DIR/t24_qor.json" <<'PY'
import json, sys
wir = json.load(open(sys.argv[1]))
qor = json.load(open(sys.argv[2]))
assert wir["schema"] == "phoenix.wir.txn.v1" and wir["passed"] is True, wir
assert qor["schema"] == "phoenix.qor.decision_log.v1" and qor["passed"] is True, qor
print("  T24 PASS:", {"wir_schema": wir["schema"], "qor_schema": qor["schema"], "wir_passed": wir["passed"], "qor_passed": qor["passed"]})
PY

echo "[T25] Milestone M6 (HIE-01..12, FEN-01..12, REG-01..12: hierarchy budgets, incremental elab, within-module reuse)..."
cat > "$TMP_DIR/t25_hie.v" <<'EOF'
module leaf_m6(input [7:0] x, input [7:0] y, output [7:0] z);
  assign z = (x + y) ^ {x[6:0], y[7]};
endmodule
module top_m6(input [7:0] a, input [7:0] b, output [7:0] out_y);
  wire [7:0] w0, w1;
  leaf_m6 u0(.x(a), .y(b), .z(w0));
  leaf_m6 u1(.x(w0), .y(a), .z(w1));
  assign out_y = w0 + w1;
endmodule
EOF
mkdir -p "$TMP_DIR/t25_fen_cache" "$TMP_DIR/t25_reg_cache"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t25_hie.v;
  hierarchy -check -top top_m6; proc;
  phoenix_hie_budget -top top_m6 -clock_period_ps 2500 -min_part_cells 1 -selftest -report_json $TMP_DIR/t25_hie.json;
  phoenix_fen_elab -top top_m6 -sources $TMP_DIR/t25_hie.v -cache_dir $TMP_DIR/t25_fen_cache -shadow_verify -selftest -report_json $TMP_DIR/t25_fen.json;
  phoenix_reg_reuse -top top_m6 -cache_dir $TMP_DIR/t25_reg_cache -mode exact -selftest -report_json $TMP_DIR/t25_reg.json;
"
python3 - "$TMP_DIR/t25_hie.json" "$TMP_DIR/t25_fen.json" "$TMP_DIR/t25_reg.json" <<'PY'
import json, sys
h = json.load(open(sys.argv[1]))
f = json.load(open(sys.argv[2]))
r = json.load(open(sys.argv[3]))
assert h["schema"] == "phoenix.hie.boundary.v1" and h["passed"] is True, h
assert f["schema"] == "phoenix.fen.unit.v1" and f["passed"] is True, f
assert r["schema"] == "phoenix.reg.reuse.v1" and r["passed"] is True, r
print("  T25 PASS:", {"hie": h["passed"], "fen": f["passed"], "reg": r["passed"]})
PY

echo "[T26] Milestone M7 (ECO-01..12: phoenix_phys_eco manifest & envelope gate)..."
cat > "$TMP_DIR/t26_a.v" <<'EOF'
module eco_top(input a, b, output y);
  wire n0;
  NAND2X1_9TSVT g0(.A(a), .B(b), .Y(n0));
  INVX1_9TSVT g1(.A(n0), .Y(y));
endmodule
EOF
cat > "$TMP_DIR/t26_b.v" <<'EOF'
module eco_top(input a, b, output y);
  wire n0;
  NAND2X2_9TSVT g0(.A(a), .B(b), .Y(n0));
  INVX1_9TSVT g1(.A(n0), .Y(y));
endmodule
EOF
"$YOSYS_BIN" -q -p "
  phoenix_phys_eco -top eco_top \
    -golden_nl $TMP_DIR/t26_a.v \
    -revised_nl $TMP_DIR/t26_b.v \
    -liberty $TMP_DIR/mock28_rvt.lib \
    -sdc $TMP_DIR/t23.sdc \
    -manifest_out $TMP_DIR/t26_manifest.json \
    -selftest \
    -report_json $TMP_DIR/t26_eco.json;
"
python3 - "$TMP_DIR/t26_manifest.json" "$TMP_DIR/t26_eco.json" <<'PY'
import json, sys
mf = json.load(open(sys.argv[1]))
ec = json.load(open(sys.argv[2]))
assert mf["schema"] == "yosys-asic-change-v1" and mf["passed"] is True, mf
assert ec["schema"] == "yosys-asic-change-v1" and ec["passed"] is True, ec
print("  T26 PASS:", {"schema": mf["schema"], "passed": ec["passed"]})
PY

echo "[T27] Milestone M8 (PPA-01..12, REL-01..12: phoenix_ppa_eval + phoenix_rel_gate)..."
REPO_ROOT_T27="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mkdir -p "$TMP_DIR/t27_rel_cache"
"$YOSYS_BIN" -q -p "
  phoenix_ppa_eval -selftest -report_json $TMP_DIR/t27_ppa.json;
  phoenix_rel_gate -selftest -lock_json $REPO_ROOT_T27/docs/asic-roadmap/locks/toolchain_lock_v1.json -cache_dir $TMP_DIR/t27_rel_cache -report_json $TMP_DIR/t27_rel.json;
"
python3 - "$TMP_DIR/t27_ppa.json" "$TMP_DIR/t27_rel.json" <<'PY'
import json, sys
ppa = json.load(open(sys.argv[1]))
rel = json.load(open(sys.argv[2]))
assert ppa["schema"] == "phoenix.ppa.eval.v1" and ppa["passed"] is True, ppa
assert rel["schema"] == "phoenix.rel.gate.v1" and rel["passed"] is True, rel
assert rel["schema_binary_compat_reject_ok"] is True, rel
print("  T27 PASS:", {"ppa": ppa["passed"], "rel": rel["passed"], "compat_reject": rel["schema_binary_compat_reject_ok"]})
PY

echo "[T28] Research R01-R03 (phoenix_r01_portfolio, phoenix_r02_typed_esat, phoenix_r03_ranker)..."
mkdir -p "$TMP_DIR/t28_portfolio"
cat > "$TMP_DIR/t28.v" <<'EOF'
module top_t28(input [7:0] a, b, output [7:0] y0, y1);
  assign y0 = (a * 8'd2) + (a * 8'd0) + b;
  assign y1 = (a << 8'd1) ^ b;
endmodule
EOF
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t28.v;
  hierarchy -check -top top_t28; proc;
  phoenix_r01_portfolio -top top_t28 -portfolio_dir $TMP_DIR/t28_portfolio -selftest -report_json $TMP_DIR/t28_r01.json;
  phoenix_r02_typed_esat -top top_t28 -max_nodes 256 -max_iters 6 -selftest_counterexamples -report_json $TMP_DIR/t28_r02.json;
  phoenix_r03_ranker -report_json $TMP_DIR/t28_r03.json;
  phoenix_r03_ranker -adversarial_wrong_model -report_json $TMP_DIR/t28_r03_adv.json;
"
python3 - "$TMP_DIR/t28_r01.json" "$TMP_DIR/t28_r02.json" "$TMP_DIR/t28_r03.json" "$TMP_DIR/t28_r03_adv.json" <<'PY'
import json, sys
r1, r2, r3, r3a = [json.load(open(p)) for p in sys.argv[1:]]
assert r1["schema"] == "phoenix.r01.portfolio.v1" and r1["passed"] is True and r1["cross_lib_direct_port_rejected"] is True, r1
assert r2["schema"] == "phoenix.r02.typed_esat.v1" and r2["passed"] is True and r2["unsound_rewrites_rejected"] is True, r2
assert r3["schema"] == "phoenix.r03.ranker.v1" and r3["passed"] is True and r3["ood_fallback_triggered"] is True, r3
assert r3a["passed"] is True and r3a["illegal_authorized"] == 0, r3a
print("  T28 PASS:", {"r01": r1["retained_frontier_size"], "r02_rew": r2["rewrites_applied"], "r03_regret": r3["top1_regret_ps"], "r03_adv_illegal": r3a["illegal_authorized"]})
PY

echo "[T29] Research R04-R06 (phoenix_r04_cert_retime, phoenix_r05_exact_synth, phoenix_r06_bandit_sched)..."
mkdir -p "$TMP_DIR/t29_r05_cache"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t13.v;
  hierarchy -check -top top_t13; proc;
  phoenix_r04_cert_retime -top top_t13 -selftest_negative -emit_cert_json $TMP_DIR/t29_r04_cert.json -report_json $TMP_DIR/t29_r04.json;
  phoenix_r05_exact_synth -window_k 3 -dc_assumption_id dc_v1 -cache_dir $TMP_DIR/t29_r05_cache -report_json $TMP_DIR/t29_r05_cold.json;
  phoenix_r05_exact_synth -window_k 3 -dc_assumption_id dc_v1 -cache_dir $TMP_DIR/t29_r05_cache -report_json $TMP_DIR/t29_r05_warm.json;
  phoenix_r05_exact_synth -window_k 6 -dc_assumption_id dc_v1 -cache_dir $TMP_DIR/t29_r05_cache -report_json $TMP_DIR/t29_r05_skip.json;
  phoenix_r06_bandit_sched -seed 42 -budget_ms 100 -selftest_adversarial -report_json $TMP_DIR/t29_r06_a.json;
  phoenix_r06_bandit_sched -seed 42 -budget_ms 100 -report_json $TMP_DIR/t29_r06_b.json;
"
python3 - "$TMP_DIR/t29_r04.json" "$TMP_DIR/t29_r05_cold.json" "$TMP_DIR/t29_r05_warm.json" "$TMP_DIR/t29_r05_skip.json" "$TMP_DIR/t29_r06_a.json" "$TMP_DIR/t29_r06_b.json" <<'PY'
import json, sys
r4, r5c, r5w, r5s, r6a, r6b = [json.load(open(p)) for p in sys.argv[1:]]
assert r4["schema"] == "phoenix.r04.cert_retime.v1" and r4["passed"] is True and r4["negative_guards_passed"] is True, r4
assert r5c["passed"] is True and r5c["cache_hit"] is False and r5c["multi_output_gate_savings"] == 1, r5c
assert r5w["passed"] is True and r5w["cache_hit"] is True and r5w["dc_change_rejected_stale_proof"] is True, r5w
assert r5s["selection_policy"] == "SKIP_EXCEED_K4_FALLBACK_ABC", r5s
assert r6a["passed"] is True and r6a["replay_digest"] == r6b["replay_digest"] and r6a["checkpoint_preserved_on_adversarial"] is True, (r6a, r6b)
print("  T29 PASS:", {"r04_neg": r4["negative_guards_passed"], "r05_warm_hit": r5w["cache_hit"], "r06_replay": r6a["replay_digest"][:12]})
PY

echo "[T30] Research R07-R08 (phoenix_r07_dist_cas, phoenix_r08_stable_eco)..."
mkdir -p "$TMP_DIR/t30_remote_cas"
"$YOSYS_BIN" -q -p "
  phoenix_r07_dist_cas -remote_dir $TMP_DIR/t30_remote_cas -tenant team_a -confidentiality INTERNAL -selftest_faults -report_json $TMP_DIR/t30_r07.json;
  phoenix_r07_dist_cas -remote_dir $TMP_DIR/t30_remote_cas -tenant team_a -confidentiality PROPRIETARY_DO_NOT_REDISTRIBUTE -report_json $TMP_DIR/t30_r07_prop.json;
  phoenix_r08_stable_eco -max_drift_pct 8.0 -selftest -report_json $TMP_DIR/t30_r08.json;
"
python3 - "$TMP_DIR/t30_r07.json" "$TMP_DIR/t30_r07_prop.json" "$TMP_DIR/t30_r08.json" <<'PY'
import json, sys
r7, r7p, r8 = [json.load(open(p)) for p in sys.argv[1:]]
assert r7["schema"] == "phoenix.r07.dist_cas.v1" and r7["passed"] is True and r7["faults_passed"] == 5 and r7["leaked_tmp_files"] == 0, r7
assert r7p["publish_status"] == "REJECT_CONFIDENTIALITY_POLICY", r7p
assert r8["schema"] == "phoenix.r08.stable_eco.v1" and r8["passed"] is True and r8["stale_assumption_composition_blocked"] is True, r8
print("  T30 PASS:", {"r07_faults": f"{r7['faults_passed']}/{r7['faults_total']}", "r07_prop": r7p["publish_status"], "r08_winner": r8["selected_candidate"]})
PY

echo "[T31] Engine v0.9a/3a phoenix_upf against mock3_reference.upf + mock7 ASAP7 PMK + keep survival..."
cat > "$TMP_DIR/t31_upf.v" <<'EOF'
module core_sub(input clk, input rst_n, input a, output reg y);
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) y <= 1'b0;
    else y <= ~a;
  end
endmodule
module accel_sub(input clk, input rst_n, input a, output reg y);
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) y <= 1'b0;
    else y <= a;
  end
endmodule
module top_t31(input clk, input rst_n, input din, output dout);
  wire w_aon, w_core, w_accel;
  reg aon_q;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) aon_q <= 1'b0;
    else aon_q <= din ^ w_accel;
  end
  assign w_aon = aon_q;
  core_sub u_core(.clk(clk), .rst_n(rst_n), .a(w_aon), .y(w_core));
  accel_sub u_accel(.clk(clk), .rst_n(rst_n), .a(w_core), .y(w_accel));
  assign dout = w_accel;
endmodule
EOF
MOCK3_UPF="/home/antigravity/phoenix-hacking/pdks/mock3/prtech/upf/mock3_reference.upf"
MOCK3_LIB_GZ="/home/antigravity/phoenix-hacking/pdks/mock3/IP/STD_cell/mock3_stdcell_rvt/liberty/mock3_stdcell_rvt_tt_0p70v_25c.lib.gz"
MOCK3_PMK_GZ="/home/antigravity/phoenix-hacking/pdks/mock3/IP/STD_cell/mock3_pmk/liberty/mock3_pmk_tt_0p70v_25c.lib.gz"
MOCK7_UPF="/home/antigravity/phoenix-hacking/pdks/mock7/prtech/upf/mock7_reference.upf"
gzip -dc "$MOCK3_LIB_GZ" > "$TMP_DIR/t31_mock3.lib"
gzip -dc "$MOCK3_PMK_GZ" > "$TMP_DIR/t31_mock3_pmk.lib"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t31_upf.v;
  read_liberty -lib -overwrite -ignore_miss_dir $TMP_DIR/t31_mock3_pmk.lib;
  hierarchy -check -top top_t31;
  proc;
  phoenix_upf -upf $MOCK3_UPF -node mock3 -insert_headersw 2 -report_json $TMP_DIR/t31_mock3.json;
  opt_clean;
  techmap;
  dfflibmap -liberty $TMP_DIR/t31_mock3.lib;
  phoenix_cut_map -liberty $TMP_DIR/t31_mock3.lib;
  write_verilog -noattr $TMP_DIR/t31_mock3_mapped.v;
"
"$YOSYS_BIN" -q -p "
  read_verilog $TMP_DIR/t31_upf.v;
  hierarchy -check -top top_t31;
  proc;
  phoenix_upf -upf $MOCK7_UPF -node mock7 -insert_headersw 2 -report_json $TMP_DIR/t31_mock7.json;
  write_verilog -noattr $TMP_DIR/t31_mock7.v;
"
python3 - "$TMP_DIR/t31_mock3.json" "$TMP_DIR/t31_mock3_mapped.v" "$TMP_DIR/t31_mock7.json" "$TMP_DIR/t31_mock7.v" <<'PY'
import json, sys
r3 = json.load(open(sys.argv[1]))
v3 = open(sys.argv[2]).read()
r7 = json.load(open(sys.argv[3]))
v7 = open(sys.argv[4]).read()
for label, r in [("mock3", r3), ("mock7", r7)]:
    assert r["domains"] == 3 and r["pst_states"] == 4, (label, r)
    assert r["isolo_inserted"] >= 1, (label, r)
    assert r["lvlhl_inserted"] >= 1, (label, r)
    assert r["lvllh_inserted"] >= 1, (label, r)
    assert r["aobuf_inserted"] >= 1, (label, r)
    assert r["srdff_inserted"] >= 1, (label, r)
    assert r["headersw_inserted"] == 2, (label, r)
    assert r["unprotected_crossings_after"] == 0, (label, r)
for tok in ["gt3_pmk_isolo_x2_rvt", "gt3_pmk_lvlhl_x2_rvt", "gt3_pmk_lvllh_x2_rvt", "gt3_pmk_aobuf_x2_rvt", "gt3_pmk_srdffrnq_x1_rvt", "gt3_pmk_headersw_x4_rvt"]:
    assert tok in v3, f"Missing {tok} after phoenix_cut_map!"
for tok in ["ISOLOx2_ASAP7_pmk_R", "LVLHLx2_ASAP7_pmk_R", "LVLLHx2_ASAP7_pmk_R", "AOBUFx2_ASAP7_pmk_R", "SRDFFRNQx1_ASAP7_pmk_R", "HEADERSWx4_ASAP7_pmk_R"]:
    assert tok in v7, f"Missing {tok} in mock7 UPF output!"
print("  T31 PASS:", {"mock3": {k: r3[k] for k in ["isolo_inserted","lvlhl_inserted","lvllh_inserted","aobuf_inserted","srdff_inserted","headersw_inserted"]}, "mock7_hdrsw": r7["headersw_inserted"]})
PY

echo "ALL 32/32 PHOENIX YOSYS-DEV TESTS (T0-T31) PASSED"
