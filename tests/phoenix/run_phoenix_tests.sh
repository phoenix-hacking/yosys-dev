#!/usr/bin/env bash
set -euo pipefail

YOSYS_BIN="${YOSYS_BIN:-/home/antigravity/phoenix-hacking/yosys-dev/build/yosys}"
PDKS_ROOT="${PHOENIX_PDKS_ROOT:-/home/antigravity/phoenix-hacking/pdks}"
TMP_DIR="$(mktemp -d /tmp/phx_yosys_test_XXXXXX)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "[T0] Verifying yosys-dev version and Phoenix pass registration..."
"$YOSYS_BIN" -V
"$YOSYS_BIN" -q -p "help phoenix_analysis; help phoenix_egraph_opt; help phoenix_map_cache; help phoenix_hier_synth; help phoenix_asic_opt; help phoenix_gui_export" >/dev/null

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

echo "ALL 5/5 PHOENIX YOSYS-DEV TESTS PASSED"
