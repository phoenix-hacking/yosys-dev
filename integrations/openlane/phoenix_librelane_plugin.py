#!/usr/bin/env python3
"""Opt-in LibreLane 3.1.1 (OpenLane-2 successor) synthesis plugin & flow adapter for Phoenix Yosys (OLN-03..12).

Key properties:
  - Avoids monkey-patching LibreLane's built-in steps; registers opt-in `Phoenix.JsonHeader`,
    `Phoenix.YosysSynthesis`, and `Phoenix.PhysicalFlow` via official `Step.factory` / `Flow.factory`.
  - Defeats LibreLane 3.1.1's `PyosysStep.get_launch_info()` preference for `site-packages/pyosys`
    (`librelane/steps/pyosys.py:264-286`) by requiring an explicit `PHOENIX_YOSYS_BIN` path and
    verifying its SHA-256 against `PHOENIX_YOSYS_EXPECTED_SHA256` from inside the live step (`OLN-03`).
  - Supports three matched synthesis routes (`OLN-06`):
      * `stock_clean`      : unmodified stock Yosys baseline recipe (`synth` + `dfflibmap` + `abc`)
      * `fork_clean`       : Phoenix fork Yosys with `-disable_cache` (`cache_fs_inspections == 0`)
      * `fork_incremental` : Phoenix fork Yosys with external `PHOENIX_CACHE_DIR` (outside disposable
                             run directory, `OLN-11`) and `yosys-asic-change-v1` manifest handoff (`OLN-05`).
  - Provides explicit downstream state-invalidation verification (`validate_state_handoff_freshness`, `OLN-10`)
    so stale `.odb`/`.spef` state is never carried across changed netlist, SDC, or Liberty digests.
"""

from __future__ import annotations

import gzip
import hashlib
import json
import os
import re
import shutil
import subprocess
import time
from decimal import Decimal
from pathlib import Path as StdPath
from typing import Any, Literal

from librelane.common import Path, process_list_file
from librelane.config import Variable
from librelane.flows.flow import Flow
from librelane.flows.sequential import SequentialFlow
from librelane.logging import info, warn
from librelane.state import DesignFormat, State
from librelane.steps import Checker, KLayout, Odb, OpenROAD
from librelane.steps.pyosys import verilog_rtl_cfg_vars
from librelane.steps.step import MetricsUpdate, Step, StepException, ViewsUpdate


def sha256_file(path: str | os.PathLike[str]) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def verify_yosys_executable(bin_path_str: str, expected_sha256: str | None) -> tuple[str, str]:
    """Verify binary exists, is executable, matches expected SHA-256 if pinned, and return (sha256, version_banner)."""
    if not bin_path_str:
        raise StepException("OLN-03 violation: PHOENIX_YOSYS_BIN is empty.")
    bp = StdPath(bin_path_str)
    if not bp.is_file() or not os.access(bp, os.X_OK):
        raise StepException(f"OLN-03 violation: PHOENIX_YOSYS_BIN '{bin_path_str}' is missing or not executable.")
    actual_sha = sha256_file(bp)
    if expected_sha256 and actual_sha.lower() != expected_sha256.strip().lower():
        raise StepException(
            f"OLN-03 / BAS-06 wrong-binary rejection: expected SHA-256 {expected_sha256}, "
            f"got {actual_sha} for '{bin_path_str}'."
        )
    proc = subprocess.run([str(bp), "-V"], capture_output=True, text=True, check=False, timeout=30)
    if proc.returncode != 0:
        raise StepException(f"OLN-03 violation: '{bin_path_str} -V' failed with exit {proc.returncode}.")
    return actual_sha, proc.stdout.strip()


def binary_supports_pass(bin_path_str: str, pass_name: str) -> bool:
    proc = subprocess.run(
        [bin_path_str, "-q", "-p", f"help {pass_name}"],
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    return proc.returncode == 0


def materialize_plain_liberty(lib_path: str, out_dir: StdPath) -> StdPath:
    p = StdPath(lib_path)
    if p.suffix == ".gz":
        dst = out_dir / p.name[:-3]
        if not dst.exists():
            dst.write_bytes(gzip.decompress(p.read_bytes()))
        return dst
    return p


phoenix_common_vars = [
    Variable(
        "PHOENIX_YOSYS_BIN",
        str,
        "Explicit absolute path to the stock or fork Yosys binary (bypasses PATH and site-packages/pyosys).",
    ),
    Variable(
        "PHOENIX_YOSYS_EXPECTED_SHA256",
        str | None,
        "Expected SHA-256 digest of PHOENIX_YOSYS_BIN; mismatch aborts before synthesis.",
    ),
]


@Step.factory.register()
class PhoenixJsonHeader(Step):
    """Generates DesignFormat.JSON_HEADER using the pinned PHOENIX_YOSYS_BIN executable."""

    id = "Phoenix.JsonHeader"
    name = "Phoenix JSON Header"
    long_name = "Generate JSON Header via Pinned Yosys Executable"

    inputs = []
    outputs = [DesignFormat.JSON_HEADER]
    config_vars = verilog_rtl_cfg_vars + phoenix_common_vars

    def run(self, state_in: State, **kwargs: Any) -> tuple[ViewsUpdate, MetricsUpdate]:
        yosys_bin = str(self.config["PHOENIX_YOSYS_BIN"])
        exp_sha = self.config["PHOENIX_YOSYS_EXPECTED_SHA256"]
        actual_sha, ver_str = verify_yosys_executable(yosys_bin, exp_sha)

        step_dir = StdPath(self.step_dir)
        design_name = str(self.config["DESIGN_NAME"])
        out_hjson = step_dir / f"{design_name}.{DesignFormat.JSON_HEADER.extension}"
        ys_script = step_dir / "json_header.ys"

        vfiles = [str(f) for f in self.config["VERILOG_FILES"]]
        macros = self.config.get("MACROS") or {}
        macro_bb_files: list[str] = []
        for _m_mod, m_obj in macros.items():
            for vh_p in (getattr(m_obj, "vh", None) or []):
                macro_bb_files.append(str(vh_p))

        use_slang = bool(self.config["USE_SLANG"]) and binary_supports_pass(yosys_bin, "read_slang")
        lines: list[str] = []
        for bb_v in macro_bb_files:
            lines.append(f'read_verilog -sv -lib "{bb_v}"')
        if use_slang:
            joined = " ".join(str(vf) for vf in (macro_bb_files + vfiles))
            lines = [f"read_slang --top {design_name} {joined}"]
        else:
            for vf in vfiles:
                lines.append(f'read_verilog -sv "{vf}"')
        lines.extend([
            f"hierarchy -check -top {design_name}",
            "proc",
            "flatten",
            "opt_clean",
            f'write_json "{out_hjson}"',
        ])
        ys_script.write_text("\n".join(lines) + "\n", encoding="utf-8")

        self.run_subprocess([yosys_bin, "-Q", "-s", str(ys_script)])
        metrics: MetricsUpdate = {
            "phoenix__json_header__yosys_sha256": actual_sha,
            "phoenix__json_header__yosys_version": ver_str,
        }
        return {DesignFormat.JSON_HEADER: Path(str(out_hjson))}, metrics


@Step.factory.register()
class PhoenixYosysSynthesis(Step):
    """Opt-in LibreLane synthesis step supporting stock_clean, fork_clean, and fork_incremental lanes."""

    id = "Phoenix.YosysSynthesis"
    name = "Phoenix Yosys Synthesis"
    long_name = "Pinned Stock/Fork Yosys Synthesis with Native CAS/MAP/MEM Handoff"

    inputs = []
    outputs = [DesignFormat.NETLIST]

    config_vars = (
        verilog_rtl_cfg_vars
        + phoenix_common_vars
        + [
            Variable(
                "PHOENIX_SYNTH_MODE",
                Literal["stock_clean", "fork_clean", "fork_incremental", "sota_v3_zero_abc", "sota_v4_ppa_vcs"],
                "Synthesis execution route: stock_clean, fork_clean, fork_incremental, sota_v3_zero_abc, or opt-in sota_v4_ppa_vcs.",
                default="stock_clean",
            ),
            Variable(
                "PHOENIX_CACHE_DIR",
                str | None,
                "External persistent Yosys CAS cache directory (must reside outside disposable run step_dir).",
            ),
            Variable(
                "PHOENIX_CACHE_READONLY",
                bool,
                "Mount/read Phoenix CAS cache in read-only mode without publishing new entries.",
                default=False,
            ),
            Variable(
                "PHOENIX_MAPPER_BACKEND",
                Literal["abc", "cut_map", "abc_new"],
                "Technology mapper backend inside phoenix_hier_synth.",
                default="abc",
            ),
            Variable(
                "PHOENIX_PREV_STATE_JSON",
                str | None,
                "Optional prior synthesis stats JSON for differential yosys-asic-change-v1 manifest emission.",
            ),
            Variable(
                "PHOENIX_AUTHORITATIVE_SDC",
                Path | None,
                "Authoritative input SDC file passed through unmodified and hashed in handoff metadata.",
            ),
            Variable(
                "PHOENIX_MEM_MAX_FLOP_BITS",
                int | None,
                "Optional strict pre-lowering ASIC memory bit ceiling enforced by phoenix_mem_guard (MEM-03/07).",
            ),
            Variable(
                "SYNTH_EXCLUDED_CELL_FILE",
                Path,
                "Synthesis excluded cell list from PDK.",
                pdk=True,
            ),
            Variable(
                "PNR_EXCLUDED_CELL_FILE",
                Path,
                "PnR excluded cell list from PDK.",
                pdk=True,
            ),
            Variable(
                "SYNTH_TIEHI_CELL",
                str,
                "Tie-high cell/port from PDK.",
                pdk=True,
            ),
            Variable(
                "SYNTH_TIELO_CELL",
                str,
                "Tie-low cell/port from PDK.",
                pdk=True,
            ),
            Variable(
                "SYNTH_BUFFER_CELL",
                str,
                "Buffer cell/in/out from PDK.",
                pdk=True,
            ),
        ]
    )

    def run(self, state_in: State, **kwargs: Any) -> tuple[ViewsUpdate, MetricsUpdate]:
        yosys_bin = str(self.config["PHOENIX_YOSYS_BIN"])
        exp_sha = self.config["PHOENIX_YOSYS_EXPECTED_SHA256"]
        actual_sha, ver_str = verify_yosys_executable(yosys_bin, exp_sha)

        step_dir = StdPath(self.step_dir).resolve()
        run_dir = step_dir.parent.resolve()
        design_name = str(self.config["DESIGN_NAME"])
        requested_mode = str(self.config["PHOENIX_SYNTH_MODE"])

        # OLN-06: Automatic safe fallback if incremental mode is requested on a stock binary
        has_phoenix = binary_supports_pass(yosys_bin, "phoenix_hier_synth")
        has_mem_guard = binary_supports_pass(yosys_bin, "phoenix_mem_guard")
        effective_mode = requested_mode
        fallback_reason: str | None = None
        if requested_mode in ("fork_clean", "fork_incremental") and not has_phoenix:
            effective_mode = "stock_clean"
            fallback_reason = "FALLBACK_PHOENIX_PASS_UNAVAILABLE_ON_SELECTED_BINARY"
            warn(f"Phoenix.YosysSynthesis: {fallback_reason}; falling back to stock_clean recipe.")
        elif requested_mode == "sota_v3_zero_abc" and not binary_supports_pass(yosys_bin, "phoenix_mch_map"):
            effective_mode = "stock_clean"
            fallback_reason = "FALLBACK_SOTA_V3_PASS_UNAVAILABLE_ON_SELECTED_BINARY"
            warn(f"Phoenix.YosysSynthesis: {fallback_reason}; falling back to stock_clean recipe.")
        elif requested_mode == "sota_v4_ppa_vcs" and not binary_supports_pass(yosys_bin, "phoenix_ispatial_closure"):
            effective_mode = "stock_clean"
            fallback_reason = "FALLBACK_SOTA_V4_PASS_UNAVAILABLE_ON_SELECTED_BINARY"
            warn(f"Phoenix.YosysSynthesis: {fallback_reason}; falling back to stock_clean recipe.")

        cache_dir_str = self.config["PHOENIX_CACHE_DIR"]
        if effective_mode == "fork_incremental":
            if not cache_dir_str:
                raise StepException("OLN-11 violation: PHOENIX_CACHE_DIR is required for fork_incremental mode.")
            cpath = StdPath(cache_dir_str).resolve()
            if cpath == step_dir or step_dir in cpath.parents or run_dir in cpath.parents:
                raise StepException(
                    f"OLN-11 violation: PHOENIX_CACHE_DIR '{cpath}' must reside OUTSIDE disposable run directory '{run_dir}'."
                )

        # Resolve synthesis Liberty for default corner
        scl_libs = self.toolbox.filter_views(self.config, self.config["CELL_LIBS"])
        if not scl_libs:
            raise StepException("No synthesis CELL_LIBS matched DEFAULT_CORNER.")
        plain_libs = [materialize_plain_liberty(str(lp), step_dir) for lp in scl_libs]
        primary_lib = plain_libs[0]
        lib_sha = sha256_file(primary_lib)

        # Collect configured hard macros (MEM-07..11)
        macros = self.config.get("MACROS") or {}
        macro_bb_files: list[str] = []
        macro_plain_libs: list[StdPath] = []
        macro_manifest_entries: list[dict[str, Any]] = []
        for m_mod, m_obj in sorted(macros.items()):
            vhs = [str(p) for p in (getattr(m_obj, "vh", None) or [])]
            lefs = [str(p) for p in (getattr(m_obj, "lef", None) or [])]
            gdss = [str(p) for p in (getattr(m_obj, "gds", None) or [])]
            macro_bb_files.extend(vhs)
            m_libs_filtered = self.toolbox.filter_views(self.config, getattr(m_obj, "lib", {}) or {})
            if not m_libs_filtered:
                for _ck, plist in (getattr(m_obj, "lib", {}) or {}).items():
                    m_libs_filtered.extend(plist)
                    break
            m_plain = [materialize_plain_liberty(str(lp), step_dir) for lp in m_libs_filtered]
            macro_plain_libs.extend(m_plain)
            inst_list = []
            for iname, idata in sorted((getattr(m_obj, "instances", {}) or {}).items()):
                loc = getattr(idata, "location", None)
                ori = getattr(idata, "orientation", None)
                inst_list.append({
                    "instance": iname,
                    "location_um": [float(loc[0]), float(loc[1])] if loc is not None else None,
                    "orientation": str(ori.name if hasattr(ori, "name") else ori) if ori is not None else None,
                })
            macro_manifest_entries.append({
                "macro_module": m_mod,
                "lef_path": lefs[0] if lefs else "",
                "lef_sha256": sha256_file(lefs[0]) if (lefs and StdPath(lefs[0]).is_file()) else "",
                "liberty_path": str(m_plain[0]) if m_plain else "",
                "liberty_sha256": sha256_file(m_plain[0]) if m_plain else "",
                "gds_path": gdss[0] if gdss else "",
                "gds_sha256": sha256_file(gdss[0]) if (gdss and StdPath(gdss[0]).is_file()) else "",
                "blackbox_verilog_path": vhs[0] if vhs else "",
                "blackbox_verilog_sha256": sha256_file(vhs[0]) if (vhs and StdPath(vhs[0]).is_file()) else "",
                "instances": inst_list,
            })

        excluded: set[str] = set()
        excluded.update(process_list_file(self.config["SYNTH_EXCLUDED_CELL_FILE"]))
        excluded.update(process_list_file(self.config["PNR_EXCLUDED_CELL_FILE"]))
        dont_use_sorted = sorted(c.strip() for c in excluded if c.strip() and "*" not in c)

        tiehi_cell, tiehi_port = str(self.config["SYNTH_TIEHI_CELL"]).split("/")
        tielo_cell, tielo_port = str(self.config["SYNTH_TIELO_CELL"]).split("/")
        buf_cell, buf_in, buf_out = str(self.config["SYNTH_BUFFER_CELL"]).split("/")
        clk_period_ps = float(Decimal(str(self.config["CLOCK_PERIOD"])) * Decimal("1000.0"))

        sdc_ref = str(self.config["PHOENIX_AUTHORITATIVE_SDC"]) if self.config["PHOENIX_AUTHORITATIVE_SDC"] else ""
        sdc_sha = sha256_file(sdc_ref) if (sdc_ref and StdPath(sdc_ref).is_file()) else ""

        out_netlist = step_dir / f"{design_name}.nl.v"
        stats_json = step_dir / "phoenix_synth_stats.json"
        mem_guard_json = step_dir / "phoenix_mem_guard.json"
        change_manifest = step_dir / "yosys_asic_change_v1.json"
        stat_json = step_dir / "yosys_stat.json"
        ys_script = step_dir / "synth.ys"

        vfiles = [str(f) for f in self.config["VERILOG_FILES"]]
        use_slang = bool(self.config["USE_SLANG"]) and binary_supports_pass(yosys_bin, "read_slang")

        lines: list[str] = []
        if use_slang:
            joined = " ".join(str(vf) for vf in (macro_bb_files + vfiles))
            lines.append(f"read_slang --keep-hierarchy --top {design_name} {joined}")
            for m_ent in macro_manifest_entries:
                lines.append(f"blackbox {m_ent['macro_module']}")
            lines.append(f'read_liberty -lib -overwrite -ignore_miss_dir "{primary_lib}"')
            for ml in macro_plain_libs:
                lines.append(f'read_liberty -lib -overwrite -ignore_miss_dir "{ml}"')
        else:
            lines.append(f'read_liberty -lib -ignore_miss_dir "{primary_lib}"')
            for ml in macro_plain_libs:
                lines.append(f'read_liberty -lib -overwrite -ignore_miss_dir "{ml}"')
            for bb_v in macro_bb_files:
                lines.append(f'read_verilog -sv -lib -overwrite "{bb_v}"')
            for vf in vfiles:
                lines.append(f'read_verilog -sv "{vf}"')

        lines.extend([
            f"hierarchy -check -top {design_name}",
            "proc",
            "memory_collect",
        ])

        max_flop_bits = self.config["PHOENIX_MEM_MAX_FLOP_BITS"]
        if has_mem_guard and (max_flop_bits is not None or macro_manifest_entries):
            mfb = int(max_flop_bits) if max_flop_bits is not None else 4096
            chk_clause = ""
            if macro_manifest_entries:
                m0 = macro_manifest_entries[0]
                if m0["lef_path"] and m0["liberty_path"] and m0["blackbox_verilog_path"]:
                    vdd_p = str(self.config.get("VDD_PIN") or "VDD")
                    gnd_p = str(self.config.get("GND_PIN") or "VSS")
                    chk_clause = (
                        f' -check_macro {m0["macro_module"]} '
                        f'-lef "{m0["lef_path"]}" -liberty "{m0["liberty_path"]}" '
                        f'-verilog "{m0["blackbox_verilog_path"]}" -vdd {vdd_p} -gnd {gnd_p}'
                    )
            strict_flag = " -strict" if max_flop_bits is not None else ""
            lines.append(
                f'phoenix_mem_guard -max_flop_bits {mfb}{strict_flag}{chk_clause} -report_json "{mem_guard_json}"'
            )

        if effective_mode == "stock_clean":
            du_args = " ".join(f"-dont_use {c}" for c in dont_use_sorted)
            lines.extend([
                f"synth -top {design_name} -noabc",
                f'dfflibmap -liberty "{primary_lib}" {du_args}',
                f'abc -liberty "{primary_lib}" -D {clk_period_ps:.1f} {du_args}',
            ])
        elif effective_mode == "sota_v3_zero_abc":
            du_args = " ".join(f"-dont_use {c}" for c in dont_use_sorted)
            lrat_out = step_dir / "sota_v3.lrat"
            lines.extend([
                "opt -fast",
                "memory",
                "opt_clean",
                "phoenix_eboost_datapath -gomil -ling",
                "phoenix_csa_share",
                f'dfflibmap -liberty "{primary_lib}" {du_args}',
                f'phoenix_mch_map -liberty "{primary_lib}" -lut_k 6 -target delay -mch -acd -dual_output_arith',
                f'phoenix_postmap_resyn -liberty "{primary_lib}" -craig -transduction -spfd_maxsat -iters 3 -lrat_out "{lrat_out}"',
                f'phoenix_diff_phy_opt -liberty "{primary_lib}" -period_ps {clk_period_ps:.1f} -steiner -verify_adjoint',
                "phoenix_seq_sodc_icg -icg -sodc -glitch_balance",
                "phoenix_ot_mbff_cvar -mbff -cvar_ssta",
            ])
        elif effective_mode == "sota_v4_ppa_vcs":
            du_args = " ".join(f"-dont_use {c}" for c in dont_use_sorted)
            lrat_out = step_dir / "sota_v4.lrat"
            def_out = step_dir / "sota_v4.def"
            lines.extend([
                "opt -fast",
                "memory",
                "opt_clean",
                f'phoenix_bitheap_datapath -liberty "{primary_lib}" -use_cmpr42 -slack_prefix -flag_cmp',
                f'dfflibmap -liberty "{primary_lib}" {du_args}',
                f'phoenix_mch_map -liberty "{primary_lib}" -sota_v4 -lut_k 8 -target delay',
                f'phoenix_tiresyn -liberty "{primary_lib}" -period_ps {clk_period_ps:.1f} -shannon -multi_node -lrat_out "{lrat_out}"',
                f'phoenix_ispatial_closure -liberty "{primary_lib}" -period_ps {clk_period_ps:.1f} -elayout -clone -pinswap -def_out "{def_out}"',
                f'phoenix_diff_phy_opt -liberty "{primary_lib}" -period_ps {clk_period_ps:.1f} -steiner',
                f'phoenix_sim_ppa_opt -liberty "{primary_lib}" -period_ps {clk_period_ps:.1f} -cycles 128 -sdf_glitches -icg_bank',
            ])
        else:
            du_args = " ".join(f"-dont_use {c}" for c in dont_use_sorted)
            mapper_backend = str(self.config["PHOENIX_MAPPER_BACKEND"])
            sdc_arg = f'-sdc "{sdc_ref}"' if sdc_ref else ""
            if effective_mode == "fork_clean":
                cache_args = f'-disable_cache -cache_dir "{step_dir / "unused_disabled_cache"}"'
            else:
                ro_flag = "-read_only" if bool(self.config["PHOENIX_CACHE_READONLY"]) else ""
                prev_arg = (
                    f'-prev_state_json "{self.config["PHOENIX_PREV_STATE_JSON"]}"'
                    if self.config["PHOENIX_PREV_STATE_JSON"]
                    else ""
                )
                cache_args = (
                    f'-cache_dir "{cache_dir_str}" {ro_flag} {prev_arg} '
                    f'-change_manifest "{change_manifest}"'
                )
            lines.extend([
                "opt -fast",
                "memory",
                "opt_clean",
                (
                    f'phoenix_hier_synth -top {design_name} -liberty "{primary_lib}" '
                    f"-mapper {mapper_backend} -D {clk_period_ps:.1f} {du_args} {sdc_arg} "
                    f'{cache_args} -stats_json "{stats_json}"'
                ),
            ])

        stat_lib_args = f'-liberty "{primary_lib}" ' + " ".join(f'-liberty "{ml}"' for ml in macro_plain_libs)
        lines.extend([
            "flatten",
            "setundef -zero",
            f"hilomap -hicell {tiehi_cell} {tiehi_port} -locell {tielo_cell} {tielo_port}",
            "splitnets",
            "opt_clean -purge",
            f"insbuf -buf {buf_cell} {buf_in} {buf_out}",
            "check -noinit",
            f'tee -q -o "{stat_json}" stat -json {stat_lib_args}',
            f'write_verilog -noattr -noexpr -nohex -nodec "{out_netlist}"',
        ])
        ys_script.write_text("\n".join(lines) + "\n", encoding="utf-8")

        info(f"Phoenix.YosysSynthesis: bin={yosys_bin} sha256={actual_sha[:16]} mode={effective_mode}")
        t0 = time.perf_counter()
        self.run_subprocess([yosys_bin, "-Q", "-s", str(ys_script)])
        wall_ms = (time.perf_counter() - t0) * 1000.0

        if not out_netlist.is_file():
            raise StepException("Phoenix.YosysSynthesis failed to produce output mapped Verilog netlist.")
        netlist_sha = sha256_file(out_netlist)

        stat_data = json.loads(stat_json.read_text(encoding="utf-8")) if stat_json.is_file() else {}
        design_stat = stat_data.get("design", {})
        cell_count = int(design_stat.get("num_cells", 0))
        cell_area = float(design_stat.get("area", 0.0))
        unmapped_count = sum(
            int(cnt)
            for ctype, cnt in design_stat.get("num_cells_by_type", {}).items()
            if str(ctype).startswith("$")
        )

        cache_stats: dict[str, Any] = {}
        if stats_json.is_file():
            cache_stats = json.loads(stats_json.read_text(encoding="utf-8"))
        mem_guard_report: dict[str, Any] = {}
        if mem_guard_json.is_file():
            mem_guard_report = json.loads(mem_guard_json.read_text(encoding="utf-8"))

        # OLN-03, OLN-05 & MEM-07..11: Write explicit step identity & external handoff manifest
        handoff = {
            "schema": "phoenix.openlane.handoff.v1",
            "design_name": design_name,
            "requested_mode": requested_mode,
            "effective_mode": effective_mode,
            "fallback_reason": fallback_reason,
            "yosys_executable": yosys_bin,
            "yosys_binary_sha256": actual_sha,
            "yosys_version": ver_str,
            "mapped_netlist_path": str(out_netlist),
            "mapped_netlist_sha256": netlist_sha,
            "primary_liberty_path": str(primary_lib),
            "primary_liberty_sha256": lib_sha,
            "authoritative_sdc_path": sdc_ref,
            "authoritative_sdc_sha256": sdc_sha,
            "sdc_rewrite_policy": "PASS_THROUGH_UNMODIFIED",
            "macro_manifest": macro_manifest_entries,
            "mem_guard_report": mem_guard_report,
            "change_manifest_path": str(change_manifest) if change_manifest.is_file() else None,
            "synth_wall_ms": round(wall_ms, 3),
            "stdcell_count": cell_count,
            "stdcell_area_um2": round(cell_area, 4),
            "unmapped_count": unmapped_count,
            "cache_stats": cache_stats,
        }
        (step_dir / "handoff_manifest.json").write_text(json.dumps(handoff, indent=2) + "\n", encoding="utf-8")

        metrics: MetricsUpdate = {
            "phoenix__yosys__binary_sha256": actual_sha,
            "phoenix__yosys__version": ver_str,
            "phoenix__yosys__requested_mode": requested_mode,
            "phoenix__yosys__effective_mode": effective_mode,
            "phoenix__yosys__synth_wall_ms": round(wall_ms, 3),
            "phoenix__yosys__netlist_sha256": netlist_sha,
            "phoenix__yosys__liberty_sha256": lib_sha,
            "phoenix__yosys__sdc_sha256": sdc_sha,
            "phoenix__yosys__cache_hits": int(cache_stats.get("hits", 0)),
            "phoenix__yosys__cache_misses": int(cache_stats.get("misses", 0)),
            "phoenix__yosys__mapper_executions": int(cache_stats.get("mapper_executions", 1 if effective_mode == "stock_clean" else 0)),
            "phoenix__yosys__cache_fs_inspections": int(cache_stats.get("cache_fs_inspections", 0)),
            "phoenix__yosys__macro_count": len(macro_manifest_entries),
            "design__instance__count__stdcell": cell_count,
            "design__instance__area__stdcell": round(cell_area, 4),
            "design__instance_unmapped__count": unmapped_count,
        }
        return {DesignFormat.NETLIST: Path(str(out_netlist))}, metrics


def validate_state_handoff_freshness(
    prior_handoff_json: str | os.PathLike[str],
    candidate_netlist: str | os.PathLike[str],
    candidate_sdc: str | os.PathLike[str],
    candidate_liberty: str | os.PathLike[str],
) -> dict[str, Any]:
    """OLN-10: Verify whether prior physical ODB/SPEF state remains valid or MUST be invalidated."""
    prior = json.loads(StdPath(prior_handoff_json).read_text(encoding="utf-8"))
    nl_sha = sha256_file(candidate_netlist)
    sdc_sha = sha256_file(candidate_sdc)
    lib_sha = sha256_file(candidate_liberty)

    reasons: list[str] = []
    if nl_sha != prior.get("mapped_netlist_sha256"):
        reasons.append("INVALIDATE_MAPPED_NETLIST_CHANGED")
    if sdc_sha != prior.get("authoritative_sdc_sha256"):
        reasons.append("INVALIDATE_AUTHORITATIVE_SDC_CHANGED")
    if lib_sha != prior.get("primary_liberty_sha256"):
        reasons.append("INVALIDATE_LIBERTY_CHANGED")

    return {
        "physical_state_reusable": len(reasons) == 0,
        "invalidation_reasons": reasons,
        "prior_netlist_sha256": prior.get("mapped_netlist_sha256"),
        "candidate_netlist_sha256": nl_sha,
        "prior_sdc_sha256": prior.get("authoritative_sdc_sha256"),
        "candidate_sdc_sha256": sdc_sha,
        "prior_liberty_sha256": prior.get("primary_liberty_sha256"),
        "candidate_liberty_sha256": lib_sha,
    }


def extract_openroad_physical_context(
    odb_path: str | os.PathLike[str],
    out_json_path: str | os.PathLike[str],
    *,
    netlist_sha256: str,
    liberty_sha256: str,
    sdc_sha256: str,
    fidelity: Literal["PLACEMENT_EST", "GLOBAL_ROUTE_EST", "EXTRACTED_SPEF"] = "EXTRACTED_SPEF",
    spef_path: str | os.PathLike[str] | None = None,
    openroad_bin: str | None = None,
) -> dict[str, Any]:
    """PHY-01..04: Export a live OpenROAD/OpenDB `.odb` (+ optional `.spef`) checkpoint to `phoenix.phy.context.v1`."""
    resolved_or = openroad_bin or shutil.which("openroad") or "/home/antigravity/.local/bin/openroad"
    odb_p = StdPath(odb_path).resolve()
    out_p = StdPath(out_json_path).resolve()
    out_p.parent.mkdir(parents=True, exist_ok=True)
    tcl_p = out_p.with_suffix(".extract.tcl")
    raw_p = out_p.with_suffix(".raw.txt")

    tcl_script = f"""
read_db "{odb_p}"
set db [ord::get_db]
set block [[$db getChip] getBlock]
set dbu [expr {{double([$block getDbUnitsPerMicron])}}]
set die [$block getDieArea]
set core [$block getCoreArea]
set fp [open "{raw_p}" w]
puts $fp "META|$dbu|[$die xMin]|[$die yMin]|[$die xMax]|[$die yMax]|[$core xMin]|[$core yMin]|[$core xMax]|[$core yMax]"
foreach inst [$block getInsts] {{
    set iname [$inst getName]
    set mname [[$inst getMaster] getName]
    set mtype [[$inst getMaster] getType]
    set pstat [$inst getPlacementStatus]
    set ori [$inst getOrient]
    lassign [$inst getLocation] ix iy
    puts $fp "INST|$iname|$mname|$mtype|$pstat|$ori|$ix|$iy"
}}
foreach net [$block getNets] {{
    set st [$net getSigType]
    if {{$st eq "POWER" || $st eq "GROUND"}} {{ continue }}
    set nname [$net getName]
    set pins [list]
    foreach it [$net getITerms] {{
        lappend pins "[[$it getInst] getName]/[[$it getMTerm] getName]"
    }}
    foreach bt [$net getBTerms] {{
        lappend pins "PORT:[$bt getName]"
    }}
    set sorted_pins [lsort $pins]
    puts $fp "NET|$nname|[llength $sorted_pins]|[join $sorted_pins ,]"
}}
close $fp
exit
"""
    tcl_p.write_text(tcl_script, encoding="utf-8")
    proc = subprocess.run(
        [resolved_or, "-no_init", "-exit", str(tcl_p)],
        capture_output=True,
        text=True,
        check=False,
        timeout=120,
    )
    if proc.returncode != 0 or not raw_p.is_file():
        raise RuntimeError(f"OpenROAD physical-context extraction failed (rc={proc.returncode}): {proc.stdout}\n{proc.stderr}")

    spef_caps_ff: dict[str, float] = {}
    if spef_path and StdPath(spef_path).is_file():
        stxt = StdPath(spef_path).read_text(encoding="utf-8", errors="replace")
        # Parse `*NAME_MAP` + `*D_NET <id_or_name> <total_cap>` (OpenRCX SPEF defaults to pF -> * 1000 fF unless *C_UNIT 1 FF)
        cap_to_ff = 1.0 if re.search(r"\*C_UNIT\s+1(?:\.0+)?\s+FF", stxt, re.IGNORECASE) else 1000.0
        nmap: dict[str, str] = {}
        for m in re.finditer(r"(?m)^(\*\d+)\s+(\S+)\s*$", stxt):
            nmap[m.group(1)] = m.group(2).lstrip("\\")
        for m in re.finditer(r"(?m)^\*D_NET\s+(\S+)\s+([0-9eE+\-\.]+)", stxt):
            raw_id = m.group(1)
            nname = nmap.get(raw_id, raw_id.lstrip("\\"))
            spef_caps_ff[nname] = round(float(m.group(2)) * cap_to_ff, 4)

    dbu = 1000.0
    die_um = [0.0, 0.0, 0.0, 0.0]
    core_um = [0.0, 0.0, 0.0, 0.0]
    instances: list[dict[str, Any]] = []
    macros_found: list[dict[str, Any]] = []
    nets: list[dict[str, Any]] = []

    for ln in raw_p.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = ln.split("|")
        if parts[0] == "META" and len(parts) == 10:
            dbu = float(parts[1])
            die_um = [round(float(v) / dbu, 4) for v in parts[2:6]]
            core_um = [round(float(v) / dbu, 4) for v in parts[6:10]]
        elif parts[0] == "INST" and len(parts) == 8:
            _, iname, mname, mtype, pstat, ori, ix, iy = parts
            rec = {
                "inst": iname,
                "master": mname,
                "master_type": mtype,
                "status": pstat,
                "orient": ori,
                "x_um": round(float(ix) / dbu, 4),
                "y_um": round(float(iy) / dbu, 4),
            }
            instances.append(rec)
            if "BLOCK" in mtype:
                macros_found.append(rec)
        elif parts[0] == "NET" and len(parts) == 4:
            _, nname, deg_s, pin_csv = parts
            topo_sha = hashlib.sha256(pin_csv.encode("utf-8")).hexdigest()
            nets.append({
                "net": nname,
                "pin_degree": int(deg_s),
                "pin_topology_sha256": topo_sha,
                "extracted_cap_ff": spef_caps_ff.get(nname, 0.0),
            })

    tcl_p.unlink(missing_ok=True)
    raw_p.unlink(missing_ok=True)

    ctx = {
        "schema": "phoenix.phy.context.v1",
        "fidelity": fidelity,
        "odb_path": str(odb_p),
        "odb_sha256": sha256_file(odb_p),
        "spef_path": str(spef_path) if spef_path else "",
        "spef_sha256": sha256_file(spef_path) if (spef_path and StdPath(spef_path).is_file()) else "",
        "netlist_sha256": netlist_sha256,
        "liberty_sha256": liberty_sha256,
        "sdc_sha256": sdc_sha256,
        "dbu_per_um": dbu,
        "die_bbox_um": die_um,
        "core_bbox_um": core_um,
        "instance_count": len(instances),
        "macro_block_count": len(macros_found),
        "net_count": len(nets),
        "macros": macros_found,
        "instances": instances,
        "nets": nets,
    }
    out_p.write_text(json.dumps(ctx, indent=2) + "\n", encoding="utf-8")
    return ctx


@Flow.factory.register()
class PhoenixPhysicalFlow(SequentialFlow):
    """End-to-end LibreLane 3.1.1 RTL-to-GDSII flow using Phoenix.YosysSynthesis + OpenROAD + OpenSTA + KLayout (supports hard SRAM macros)."""

    Steps = [
        PhoenixJsonHeader,
        PhoenixYosysSynthesis,
        Checker.YosysUnmappedCells,
        OpenROAD.CheckSDCFiles,
        OpenROAD.CheckMacroInstances,
        OpenROAD.STAPrePNR,
        OpenROAD.Floorplan,
        Odb.SetPowerConnections,
        Odb.ManualMacroPlacement,
        OpenROAD.CutRows,
        OpenROAD.TapEndcapInsertion,
        Odb.AddPDNObstructions,
        OpenROAD.GeneratePDN,
        Odb.RemovePDNObstructions,
        Odb.AddRoutingObstructions,
        OpenROAD.IOPlacement,
        OpenROAD.GlobalPlacement,
        OpenROAD.RepairDesignPostGPL,
        OpenROAD.DetailedPlacement,
        OpenROAD.CTS,
        OpenROAD.ResizerTimingPostCTS,
        OpenROAD.GlobalRouting,
        OpenROAD.DetailedRouting,
        Odb.RemoveRoutingObstructions,
        Checker.TrDRC,
        Odb.ReportDisconnectedPins,
        Checker.DisconnectedPins,
        Odb.ReportWireLength,
        OpenROAD.FillInsertion,
        OpenROAD.RCX,
        OpenROAD.STAPostPNR,
        KLayout.StreamOut,
        KLayout.DRC,
        Checker.KLayoutDRC,
        Checker.SetupViolations,
        Checker.HoldViolations,
    ]


def _eco_generate_sim_models(liberty_text: str, netlist_text: str) -> str:
    """Emit exact behavioral Verilog models (comb + async clear/preset FFs) for cells used in netlist_text."""
    kw = {"module", "endmodule", "input", "output", "inout", "wire", "reg", "assign"}
    used = set(re.findall(r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s+(?:_|\w|\\)", netlist_text)) - kw

    def _conv(expr: str) -> str:
        e = expr.strip()
        e = e.replace("'", "") if e in ("0", "1") else e
        e = re.sub(r"([A-Za-z0-9_]+)\s*'", r"(~\1)", e)
        for _ in range(4):
            e = re.sub(r"([A-Za-z0-9_)])\s+([A-Za-z_(~!])", r"\1 & \2", e)
        e = e.replace("*", "&").replace("+", "|").replace("!", "~")
        e = re.sub(r"\b1\b", "1'b1", e)
        e = re.sub(r"\b0\b", "1'b0", e)
        return e

    mods: list[str] = []
    for m in re.finditer(r'(?m)^  cell\s*\(\s*"?([^"\s)]+)"?\s*\)\s*\{', liberty_text):
        cname = m.group(1)
        if cname not in used:
            continue
        depth, pos = 1, m.end()
        while pos < len(liberty_text) and depth > 0:
            if liberty_text[pos] == "{":
                depth += 1
            elif liberty_text[pos] == "}":
                depth -= 1
            pos += 1
        body = liberty_text[m.end():pos - 1]
        inputs: list[str] = []
        outputs: list[str] = []
        assigns: list[str] = []
        m_ff = re.search(r"\bff\s*\(\s*\"?([^\",\s)]+)\"?\s*,\s*\"?([^\"\s)]+)\"?\s*\)\s*\{([^}]*)\}", body, re.S)
        is_ff = m_ff is not None
        iq_name, iqn_name = ("IQ", "IQN")
        clk_pin, clk_neg = None, False
        next_state, clr_expr, pre_expr = None, None, None
        if m_ff:
            iq_name, iqn_name, fb = m_ff.group(1), m_ff.group(2), m_ff.group(3)
            mc = re.search(r'clocked_on\s*:\s*"([^"]+)"', fb)
            mn = re.search(r'next_state\s*:\s*"([^"]+)"', fb)
            mcl = re.search(r'clear\s*:\s*"([^"]+)"', fb)
            mpr = re.search(r'preset\s*:\s*"([^"]+)"', fb)
            if mc:
                raw_c = mc.group(1).strip()
                clk_neg = raw_c.startswith(("!", "~")) or raw_c.endswith("'")
                clk_pin = raw_c.lstrip("!~").rstrip("'").strip()
            if mn:
                next_state = _conv(mn.group(1))
            if mcl:
                clr_expr = _conv(mcl.group(1))
            if mpr:
                pre_expr = _conv(mpr.group(1))
        for pm in re.finditer(r'\bpin\s*\(\s*"?([^"\s)]+)"?\s*\)\s*\{', body):
            pname = pm.group(1)
            d, q = 1, pm.end()
            while q < len(body) and d > 0:
                if body[q] == "{":
                    d += 1
                elif body[q] == "}":
                    d -= 1
                q += 1
            pb = body[pm.end():q - 1]
            md = re.search(r'direction\s*:\s*"?(\w+)"?', pb)
            if not md:
                continue
            if md.group(1) == "input":
                inputs.append(pname)
            elif md.group(1) == "output":
                outputs.append(pname)
                mf = re.search(r'function\s*:\s*"([^"]+)"', pb)
                if mf and not is_ff:
                    assigns.append(f"  assign {pname} = {_conv(mf.group(1))};")
                elif mf and is_ff:
                    fn = mf.group(1).strip()
                    if fn == iq_name or fn == "Q":
                        assigns.append(f"  assign {pname} = iq;")
                    elif fn == iqn_name or fn == "QN" or fn == f"!{iq_name}" or fn == f"{iq_name}'":
                        assigns.append(f"  assign {pname} = ~iq;")
        ports = inputs + outputs
        lines = [f"module {cname} ({', '.join(ports)});"]
        if inputs:
            lines.append(f"  input {', '.join(inputs)};")
        if outputs:
            lines.append(f"  output {', '.join(outputs)};")
        if is_ff and clk_pin and next_state:
            lines.append("  reg iq;")
            sens = [f"{'negedge' if clk_neg else 'posedge'} {clk_pin}"]
            for expr_s in (clr_expr, pre_expr):
                if expr_s:
                    m_pin = re.search(r"~\s*\(?\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)?", expr_s)
                    if m_pin:
                        sens.append(f"negedge {m_pin.group(1)}")
                    else:
                        m_pos = re.search(r"\b([A-Za-z_][A-Za-z0-9_]*)\b", expr_s)
                        if m_pos:
                            sens.append(f"posedge {m_pos.group(1)}")
            lines.append(f"  always @({' or '.join(sens)}) begin")
            if clr_expr and pre_expr:
                lines.append(f"    if ({clr_expr}) iq <= 1'b0;")
                lines.append(f"    else if ({pre_expr}) iq <= 1'b1;")
                lines.append(f"    else iq <= {next_state};")
            elif clr_expr:
                lines.append(f"    if ({clr_expr}) iq <= 1'b0;")
                lines.append(f"    else iq <= {next_state};")
            elif pre_expr:
                lines.append(f"    if ({pre_expr}) iq <= 1'b1;")
                lines.append(f"    else iq <= {next_state};")
            else:
                lines.append(f"    iq <= {next_state};")
            lines.append("  end")
        lines.extend(assigns)
        lines.append("endmodule\n")
        mods.append("\n".join(lines))
    return "\n".join(mods)


def apply_validated_openroad_physical_eco(
    accepted_odb: str | os.PathLike[str],
    manifest_json: str | os.PathLike[str],
    revised_netlist: str | os.PathLike[str],
    out_dir: str | os.PathLike[str],
    *,
    top_module: str,
    tech_lef: str | os.PathLike[str],
    cell_lefs: list[str | os.PathLike[str]],
    liberty_tt: str | os.PathLike[str],
    sdc_path: str | os.PathLike[str],
    liberty_min: str | os.PathLike[str] | None = None,
    liberty_max: str | os.PathLike[str] | None = None,
    rcx_rules: str | os.PathLike[str] | None = None,
    b_rtl_files: list[str | os.PathLike[str]] | None = None,
    macro_lefs: list[str | os.PathLike[str]] | None = None,
    cell_gds: list[str | os.PathLike[str]] | None = None,
    klayout_drc_deck: str | os.PathLike[str] | None = None,
    rt_min_layer: str = "MET1",
    rt_max_layer: str = "MET6",
    inject_fault: Literal["none", "mid_edit", "legalize", "timing", "route"] = "none",
    extra_liberties_tt: list[str | os.PathLike[str]] | None = None,
    extra_liberties_min: list[str | os.PathLike[str]] | None = None,
    extra_liberties_max: list[str | os.PathLike[str]] | None = None,
    upf_const_pins: dict[str, int] | None = None,
    openroad_bin: str | None = None,
    sta_bin: str | None = None,
    yosys_bin: str | None = None,
) -> dict[str, Any]:
    """ECO-01..12: Reversible OpenROAD/OpenDB bounded combinational physical ECO executor.

    Preserves `accepted_odb` unconditionally (works on an isolated copy), validates manifest digests
    and envelope eligibility, applies bounded add/remove/replace/reconnect edits in OpenDB, runs
    `detailed_placement` + `check_placement`, invalidates changed-net RC, runs `global_route` +
    `detailed_route` (`0` TrDRC), extracts OpenRCX SPEF, verifies 3-corner OpenSTA timing, optionally
    runs KLayout DRC, and formally proves the post-ECO `.pnl.v` against `B` RTL via Yosys SAT.
    Any error or injected fault rolls back deterministically leaving `accepted_odb` byte-identical.
    """
    t0 = time.perf_counter()
    acc_p = StdPath(accepted_odb).resolve()
    mf_p = StdPath(manifest_json).resolve()
    rev_nl_p = StdPath(revised_netlist).resolve()
    out_p = StdPath(out_dir).resolve()
    out_p.mkdir(parents=True, exist_ok=True)
    lib_tt_p = StdPath(liberty_tt).resolve()
    sdc_p = StdPath(sdc_path).resolve()

    acc_sha_before = sha256_file(acc_p)
    rev_nl_sha = sha256_file(rev_nl_p)
    lib_sha = sha256_file(lib_tt_p)
    sdc_sha = sha256_file(sdc_p)

    resolved_or = openroad_bin or shutil.which("openroad") or "/home/antigravity/.local/bin/openroad"
    resolved_sta = sta_bin or shutil.which("sta") or "/usr/bin/sta"
    resolved_yosys = yosys_bin or str(StdPath(__file__).resolve().parents[2] / "build" / "yosys")

    def _rollback(stage: str, reason: str, action: str = "ROLLBACK_TO_ACCEPTED_A") -> dict[str, Any]:
        for cand in (out_p / "eco_final.odb", out_p / "eco_post.pnl.v", out_p / "eco.spef"):
            cand.unlink(missing_ok=True)
        acc_sha_after = sha256_file(acc_p)
        return {
            "schema": "phoenix.eco.physical_result.v1",
            "applied": False,
            "rolled_back": True,
            "action": action,
            "failure_stage": stage,
            "reason": reason,
            "inject_fault": inject_fault,
            "accepted_a_sha256_before": acc_sha_before,
            "accepted_a_sha256_after": acc_sha_after,
            "accepted_a_sha256_intact": acc_sha_before == acc_sha_after,
            "eco_wall_ms": round((time.perf_counter() - t0) * 1000.0, 3),
        }

    # 1. Validate manifest schema, envelope & digests (ECO-01, ECO-02)
    try:
        manifest = json.loads(mf_p.read_text(encoding="utf-8"))
    except Exception as exc:
        return _rollback("PRECONDITION_MANIFEST", f"Malformed manifest JSON: {exc}")

    if manifest.get("schema") != "yosys-asic-change-v1":
        return _rollback("PRECONDITION_SCHEMA", f"Unsupported schema: {manifest.get('schema')!r}")
    if not manifest.get("eco_eligible", manifest.get("physical_eco_enabled", False)) or manifest.get("unsupported_changes"):
        return _rollback(
            "PRECONDITION_ENVELOPE",
            f"Unsupported ECO scope: {manifest.get('unsupported_changes') or 'eco_eligible=false'}",
            action="FALLBACK_FULL_REBUILD",
        )
    exp_new = str(manifest.get("new_logical_digest", "")).removeprefix("sha256:")
    if exp_new and exp_new != rev_nl_sha:
        return _rollback("PRECONDITION_NETLIST_DIGEST", f"new_logical_digest mismatch: {exp_new} != {rev_nl_sha}")
    exp_phy = str(manifest.get("physical_base_digest") or "").removeprefix("sha256:")
    if exp_phy and exp_phy != acc_sha_before:
        return _rollback("PRECONDITION_ODB_DIGEST", f"physical_base_digest mismatch: {exp_phy} != {acc_sha_before}")
    exp_lib = str(manifest.get("library_digest") or "").removeprefix("sha256:")
    if exp_lib and exp_lib != lib_sha:
        return _rollback("PRECONDITION_LIB_DIGEST", f"library_digest mismatch: {exp_lib} != {lib_sha}")
    exp_sdc = str(manifest.get("constraint_digest") or "").removeprefix("sha256:")
    if exp_sdc and exp_sdc != sdc_sha:
        return _rollback("PRECONDITION_SDC_DIGEST", f"constraint_digest mismatch: {exp_sdc} != {sdc_sha}")

    # 2. Isolate work copy of accepted_a.odb (ECO-04)
    work_odb = out_p / "eco_work.odb"
    shutil.copy2(acc_p, work_odb)
    final_odb = out_p / "eco_final.odb"
    post_pnl = out_p / "eco_post.pnl.v"
    eco_spef = out_p / "eco.spef"
    drc_rpt = out_p / "eco_tr_drc.rpt"
    pre_locs_p = out_p / "pre_locs.txt"
    post_locs_p = out_p / "post_locs.txt"
    eco_tcl = out_p / "apply_eco.tcl"

    objs = manifest.get("objects") or {}
    replaced_list = objs.get("replaced") or []
    added_list = objs.get("added") or []
    removed_list = objs.get("removed") or []
    reconn_list = objs.get("reconnected") or []

    # Build OpenDB patch commands cleanly
    patch_lines: list[str] = []
    if inject_fault == "mid_edit":
        patch_lines.append('puts "PHOENIX_ECO_FAULT: injected mid_edit abort"')
        patch_lines.append("error \"INJECTED_MID_EDIT_FAILURE\"")
    for ent in removed_list:
        cname = str(ent.get("cell", ent) if isinstance(ent, dict) else ent).lstrip("\\")
        if cname:
            patch_lines.append(
                f'set _i [$block findInst "{cname}"]; if {{$_i ne "NULL"}} {{ odb::dbInst_destroy $_i }}'
            )
    for ent in added_list:
        if isinstance(ent, dict) and ent.get("cell") and ent.get("type"):
            cname = str(ent["cell"]).lstrip("\\")
            mname = str(ent["type"]).lstrip("\\")
            patch_lines.append(
                f'set _m [$db findMaster "{mname}"]; '
                f'if {{$_m ne "NULL" && [$block findInst "{cname}"] eq "NULL"}} {{ '
                f'odb::dbInst_create $block $_m "{cname}" }}'
            )
    for ent in replaced_list:
        if isinstance(ent, dict) and ent.get("cell") and ent.get("new_type"):
            cname = str(ent["cell"]).lstrip("\\")
            new_m = str(ent["new_type"]).lstrip("\\")
            patch_lines.append(
                f'set _i [$block findInst "{cname}"]; set _m [$db findMaster "{new_m}"]; '
                f'if {{$_i ne "NULL" && $_m ne "NULL"}} {{ $_i swapMaster $_m; '
                f'foreach _it [$_i getITerms] {{ set _n [$_it getNet]; if {{$_n ne "NULL" && [$_n getSigType] eq "SIGNAL"}} {{ lappend _dirty_nets $_n }} }} }}'
            )
    for ent in reconn_list:
        if isinstance(ent, dict) and ent.get("net"):
            nname = str(ent["net"]).lstrip("\\")
            patch_lines.append(
                f'set _n [$block findNet "{nname}"]; if {{$_n ne "NULL"}} {{ lappend _dirty_nets $_n }}'
            )

    if inject_fault == "legalize":
        # Place an invalid out-of-core fixed instance or overlap to trigger check_placement failure
        patch_lines.append(
            'set _fm [lindex [$db getLibs] 0]; '
            'set _cm ""; foreach _lib [$db getLibs] { foreach _ms [$_lib getMasters] { '
            'if {[$_ms getType] eq "CORE" && ![$_ms isFiller]} { set _cm $_ms; break } }; if {$_cm ne ""} { break } }; '
            'if {$_cm ne ""} { set _fi [odb::dbInst_create $block $_cm "phx_bad_legalize_inst"]; '
            '$_fi setLocation -50000 -50000; $_fi setPlacementStatus FIRM }'
        )

    rcx_block = ""
    if rcx_rules and StdPath(rcx_rules).is_file():
        rcx_block = f"""
extract_parasitics -ext_model_file "{StdPath(rcx_rules).resolve()}" -max_res 0 -coupling_threshold 0.1
write_spef "{eco_spef}"
"""
    timing_fault_cmd = 'error "INJECTED_TIMING_FAILURE"' if inject_fault == "timing" else ""
    route_fault_cmd = 'error "INJECTED_ROUTE_FAILURE"' if inject_fault == "route" else ""

    extra_tt_paths = [StdPath(p).resolve() for p in (extra_liberties_tt or []) if StdPath(p).is_file()]
    tcl = "\n".join([
        f'read_liberty "{lib_tt_p}"',
        *[f'read_liberty "{ep}"' for ep in extra_tt_paths],
        f'read_db "{work_odb}"',
        f'read_sdc "{sdc_p}"',
        "set db [ord::get_db]",
        "set block [[$db getChip] getBlock]",
        "set _dirty_nets [list]",
        f'set fp_pre [open "{pre_locs_p}" w]',
        "foreach _inst [$block getInsts] {",
        '    set _mn [[$_inst getMaster] getName]',
        '    if {[$_inst isPlaced] && ![[$_inst getMaster] isFiller] && ![string match "FILLER_*" [$_inst getName]] && ![regexp -nocase {^FILL[0-9_]} $_mn]} {',
        "        lassign [$_inst getLocation] _x _y",
        '        puts $fp_pre "[$_inst getName]|[$_inst getOrient]|$_x|$_y|$_mn"',
        "    }",
        "}",
        "close $fp_pre",
        # Strip all fillers (including CLASS CORE FILL32..FILL1 masters that lack isFiller) before ECO legalization
        "set _filler_masters [list]",
        "foreach _lib [$db getLibs] {",
        "    foreach _ms [$_lib getMasters] {",
        '        if {[$_ms isFiller] || [regexp -nocase {^FILL[0-9_]} [$_ms getName]]} { lappend _filler_masters [$_ms getName] }',
        "    }",
        "}",
        "foreach _fi [$block getInsts] {",
        '    set _fmn [[$_fi getMaster] getName]',
        '    if {[[$_fi getMaster] isFiller] || [string match "FILLER_*" [$_fi getName]] || [regexp -nocase {^FILL[0-9_]} $_fmn]} { odb::dbInst_destroy $_fi }',
        "}",
        # Apply bounded ECO patch ops (ECO-04)
        *patch_lines,
        # Local legalization preserving unaffected cells (ECO-05)
        "detailed_placement -disallow_one_site_gaps",
        "check_placement -verbose",
        # Invalidate changed-net routing / parasitics (ECO-06)
        "set _invalidated_rc_nets 0",
        "foreach _dn $_dirty_nets {",
        "    set _w [$_dn getWire]",
        '    if {$_w ne "NULL"} { odb::dbWire_destroy $_w; incr _invalidated_rc_nets }',
        "}",
        "puts \"PHOENIX_ECO_INVALIDATED_RC_NETS=$_invalidated_rc_nets\"",
        "estimate_parasitics -placement",
        # Timing check/repair (ECO-07)
        timing_fault_cmd,
        "repair_timing -setup -hold -setup_margin 0.0 -hold_margin 0.0 -repair_tns 100",
        # Re-legalize, clamp routing layers, route & re-insert fillers (ECO-07)
        route_fault_cmd,
        "detailed_placement -disallow_one_site_gaps",
        # Clear stale non-special dbWire segments from pre-ECO positions so displaced neighbor pins never cause checkConnectivity breaks
        "foreach _n [$block getNets] {",
        "    if {![$_n isSpecial]} {",
        "        set _w [$_n getWire]",
        '        if {$_w ne "NULL"} { odb::dbWire_destroy $_w }',
        "    }",
        "}",
        f"set_routing_layers -signal {rt_min_layer}-{rt_max_layer} -clock {rt_min_layer}-{rt_max_layer}",
        "global_route -congestion_iterations 20 -allow_congestion",
        f'detailed_route -output_drc "{drc_rpt}" -drc_report_iter_step 1 -verbose 0',
        "if {[llength $_filler_masters] > 0} { filler_placement $_filler_masters; global_connect }",
        rcx_block,
        f'set fp_post [open "{post_locs_p}" w]',
        "foreach _inst [$block getInsts] {",
        '    set _mn [[$_inst getMaster] getName]',
        '    if {[$_inst isPlaced] && ![[$_inst getMaster] isFiller] && ![string match "FILLER_*" [$_inst getName]] && ![regexp -nocase {^FILL[0-9_]} $_mn]} {',
        "        lassign [$_inst getLocation] _x _y",
        '        puts $fp_post "[$_inst getName]|[$_inst getOrient]|$_x|$_y|$_mn"',
        "    }",
        "}",
        "close $fp_post",
        f'write_db "{final_odb}"',
        f'write_verilog "{post_pnl}"',
        "exit",
    ])
    eco_tcl.write_text(tcl + "\n", encoding="utf-8")

    # 2b. When UPF multi-domain pins are active, use OpenROAD Python API to preserve
    # exact PMK FIRM status, exact filler positions, and copied dbAccessPoints for equal-width
    # functional cell replacements (avoids STA-1000 swapMaster rejection and slow PA re-run).
    use_upf_py_eco = bool(upf_const_pins)
    if use_upf_py_eco:
        eco_py = out_p / "apply_eco.py"
        eco_guide = out_p / "eco.guide"
        eco_clean_guide = out_p / "eco_clean.guide"
        all_tt_list = [str(lib_tt_p), *[str(ep) for ep in extra_tt_paths]]
        rcx_resolved = str(StdPath(rcx_rules).resolve()) if (rcx_rules and StdPath(rcx_rules).is_file()) else ""
        eco_cfg = {
            "work_odb": str(work_odb),
            "final_odb": str(final_odb),
            "post_pnl": str(post_pnl),
            "eco_spef": str(eco_spef),
            "drc_rpt": str(drc_rpt),
            "pre_locs_p": str(pre_locs_p),
            "post_locs_p": str(post_locs_p),
            "eco_guide": str(eco_guide),
            "eco_clean_guide": str(eco_clean_guide),
            "sdc_p": str(sdc_p),
            "libs_tt": all_tt_list,
            "rcx_rules": rcx_resolved,
            "rt_min_layer": rt_min_layer,
            "rt_max_layer": rt_max_layer,
            "inject_fault": inject_fault,
            "removed": removed_list,
            "added": added_list,
            "replaced": replaced_list,
            "reconnected": reconn_list,
        }
        eco_cfg_p = out_p / "eco_cfg.json"
        eco_cfg_p.write_text(json.dumps(eco_cfg, indent=2) + "\n", encoding="utf-8")
        eco_py.write_text(
            f"""import json
import sys
from pathlib import Path
import odb
from openroad import Design, Tech

cfg = json.loads(Path({str(eco_cfg_p)!r}).read_text(encoding="utf-8"))
tech = Tech()
for lp in cfg["libs_tt"]:
    tech.readLiberty(lp)
design = Design(tech)
design.readDb(cfg["work_odb"])
design.evalTclString('set_thread_count 4; read_sdc "' + cfg["sdc_p"] + '"')

db = design.getTech().getDB()
block = design.getBlock()
ot = db.getTech()

def _is_filler(inst):
    ms = inst.getMaster()
    mn = ms.getName()
    return ms.isFiller() or inst.getName().startswith("FILLER_") or mn.upper().startswith("FILL")

def _dump_locs(path_s):
    lines = []
    for inst in block.getInsts():
        if inst.isPlaced() and not _is_filler(inst):
            x, y = inst.getLocation()
            lines.append(f"{{inst.getName()}}|{{inst.getOrient()}}|{{x}}|{{y}}|{{inst.getMaster().getName()}}")
    Path(path_s).write_text("\\n".join(lines) + "\\n", encoding="utf-8")

_dump_locs(cfg["pre_locs_p"])

if cfg["inject_fault"] == "mid_edit":
    print("PHOENIX_ECO_FAULT: injected mid_edit abort", flush=True)
    raise RuntimeError("INJECTED_MID_EDIT_FAILURE")

filler_masters = []
for lib in db.getLibs():
    for ms in lib.getMasters():
        nm = ms.getName()
        if ms.isFiller() or nm.upper().startswith("FILL"):
            filler_masters.append(nm)

saved_fillers = []
for inst in list(block.getInsts()):
    mn = inst.getMaster().getName()
    if _is_filler(inst):
        saved_fillers.append((inst.getName(), mn, inst.getLocation(), inst.getOrient()))
        odb.dbInst.destroy(inst)
    elif "pmk" in mn.lower():
        inst.setPlacementStatus("FIRM")

dirty_nets = []
width_changed = False
for ent in cfg["removed"]:
    cname = str(ent.get("cell", ent) if isinstance(ent, dict) else ent).lstrip("\\\\")
    inst = block.findInst(cname) if cname else None
    if inst is not None:
        for it in inst.getITerms():
            n = it.getNet()
            if n is not None and n.getSigType() == "SIGNAL":
                dirty_nets.append(n)
        odb.dbInst.destroy(inst)

for ent in cfg["added"]:
    if isinstance(ent, dict) and ent.get("cell") and ent.get("type"):
        cname = str(ent["cell"]).lstrip("\\\\")
        mname = str(ent["type"]).lstrip("\\\\")
        ms = db.findMaster(mname)
        if ms is not None and block.findInst(cname) is None:
            odb.dbInst.create(block, ms, cname)
            width_changed = True

for ent in cfg["replaced"]:
    if isinstance(ent, dict) and ent.get("cell") and ent.get("new_type"):
        cname = str(ent["cell"]).lstrip("\\\\")
        new_mname = str(ent["new_type"]).lstrip("\\\\")
        old_i = block.findInst(cname)
        new_m = db.findMaster(new_mname)
        if old_i is None or new_m is None:
            raise RuntimeError(f"ECO replace missing inst={{cname}} or master={{new_mname}}")
        old_w = old_i.getMaster().getWidth()
        if new_m.getWidth() != old_w:
            width_changed = True
        lx, ly = old_i.getLocation()
        lo = old_i.getOrient()
        ls = old_i.getPlacementStatus()
        conns = []
        old_aps = {{}}
        for it in old_i.getITerms():
            pn = it.getMTerm().getName()
            net = it.getNet()
            if net is not None:
                conns.append((pn, net))
                if net.getSigType() == "SIGNAL":
                    dirty_nets.append(net)
            aps = it.getPrefAccessPoints()
            if aps:
                ap = aps[0]
                _dirs = [_d for _d in ("EAST", "WEST", "NORTH", "SOUTH", "UP", "DOWN") if ap.hasAccess(_d)]
                old_aps[pn] = (ap.getPoint(), ap.getLayer().getName(), ap.getLowType(), ap.getHighType(), _dirs)
        odb.dbInst.destroy(old_i)
        ni = odb.dbInst.create(block, new_m, cname)
        ni.setOrient(lo)
        ni.setLocation(lx, ly)
        ni.setPlacementStatus(ls)
        for pn, net in conns:
            nit = ni.findITerm(pn)
            if nit is not None:
                nit.connect(net)
        for it in ni.getITerms():
            mt = it.getMTerm()
            pn = mt.getName()
            if pn in old_aps:
                pt, lyr_n, lt, ht, _dirs = old_aps[pn]
                mp = mt.getMPins()[0]
                nap = odb.dbAccessPoint.create(block, mp, 0)
                nap.setPoint(odb.Point(pt[0], pt[1]))
                nap.setLayer(ot.findLayer(lyr_n))
                nap.setLowType(lt)
                nap.setHighType(ht)
                for _d in _dirs:
                    nap.setAccess(True, _d)
                for tv in ot.getVias():
                    if tv.getBottomLayer().getName() == lyr_n:
                        nap.addTechVia(1, tv)
                        break
                it.setAccessPoint(mp, nap)

for ent in cfg["reconnected"]:
    if isinstance(ent, dict) and ent.get("net"):
        n = block.findNet(str(ent["net"]).lstrip("\\\\"))
        if n is not None:
            dirty_nets.append(n)

if cfg["inject_fault"] == "legalize":
    raise RuntimeError("INJECTED_LEGALIZE_FAILURE")

if width_changed:
    design.evalTclString("set_placement_padding -global -left 0 -right 0; detailed_placement; check_placement -verbose")
else:
    design.evalTclString("check_placement -verbose")

inv_rc = 0
seen_dn = set()
for dn in dirty_nets:
    if dn.getName() not in seen_dn:
        seen_dn.add(dn.getName())
        if dn.getWire() is not None:
            inv_rc += 1
print(f"PHOENIX_ECO_INVALIDATED_RC_NETS={{inv_rc}}", flush=True)

if cfg["inject_fault"] == "timing":
    raise RuntimeError("INJECTED_TIMING_FAILURE")
if cfg["inject_fault"] == "route":
    raise RuntimeError("INJECTED_ROUTE_FAILURE")

# Clear signal wires so detailed_route routes cleanly from fresh guides
for net in block.getNets():
    if not net.isSpecial():
        w = net.getWire()
        if w is not None:
            odb.dbWire.destroy(w)

is_m_naming = ot.findLayer("M2") is not None
if is_m_naming:
    grt_bot = "M2"
    top_l = cfg["rt_max_layer"] if ot.findLayer(cfg["rt_max_layer"]) is not None else "M8"
    drt_bot = "M1" if ot.findLayer("M0") is not None else "M2"
else:
    grt_bot = "MET2"
    top_l = cfg["rt_max_layer"] if ot.findLayer(cfg["rt_max_layer"]) is not None else "MET5"
    drt_bot = "MET1"

design.evalTclString(
    f'set_routing_layers -signal {{grt_bot}}-{{top_l}} -clock {{grt_bot}}-{{top_l}}; '
    f'global_route -guide_file "{{cfg["eco_guide"]}}" -congestion_iterations 20 -allow_congestion'
)
gtxt = Path(cfg["eco_guide"]).read_text(encoding="utf-8").splitlines()
Path(cfg["eco_clean_guide"]).write_text(
    "\\n".join(ln for ln in gtxt if not ln.endswith((" BPR", " M0"))) + "\\n",
    encoding="utf-8",
)

top_layer_obj = ot.findLayer(top_l)
top_rlev = top_layer_obj.getRoutingLevel() if top_layer_obj is not None else 999
for lyr in ot.getLayers():
    if lyr.getType() == "ROUTING" and lyr.getRoutingLevel() > top_rlev:
        tg = block.findTrackGrid(lyr)
        if tg is not None:
            odb.dbTrackGrid.destroy(tg)
    elif lyr.getName() in ("RDL", "Pad"):
        tg = block.findTrackGrid(lyr)
        if tg is not None:
            odb.dbTrackGrid.destroy(tg)

all_have_aps = True
for inst in block.getInsts():
    if _is_filler(inst):
        continue
    for it in inst.getITerms():
        n = it.getNet()
        if n is not None and not n.isSpecial() and n.getSigType() in ("SIGNAL", "CLOCK"):
            if len(it.getPrefAccessPoints()) == 0:
                all_have_aps = False
                break
    if not all_have_aps:
        break

if is_m_naming and ot.findLayer("M0") is None:
    saved_tgs = []
    for lyr in ot.getLayers():
        if lyr.getType() == "ROUTING" and (lyr.getRoutingLevel() > 3 or lyr.getName() in ("BPR", "M0")):
            tg = block.findTrackGrid(lyr)
            if tg is not None:
                if lyr.getRoutingLevel() <= top_rlev and lyr.getName() not in ("BPR", "M0", "RDL", "Pad"):
                    xs = [tg.getGridPatternX(i) for i in range(tg.getNumGridPatternsX())]
                    ys = [tg.getGridPatternY(i) for i in range(tg.getNumGridPatternsY())]
                    saved_tgs.append((lyr, xs, ys))
                odb.dbTrackGrid.destroy(tg)
    design.evalTclString(f'pin_access -bottom_routing_layer {{drt_bot}} -top_routing_layer M3 -min_access_points 1')
    for lyr, xs, ys in saved_tgs:
        ntg = odb.dbTrackGrid.create(block, lyr)
        for o, c, s in xs:
            ntg.addGridPatternX(o, c, s)
        for o, c, s in ys:
            ntg.addGridPatternY(o, c, s)
    _pa_odb = str(Path(cfg["final_odb"]).parent / "eco_pa.odb")
    _fl_json = str(Path(cfg["final_odb"]).parent / "eco_fillers.json")
    Path(_fl_json).write_text(
        json.dumps({{
            "saved_fillers": saved_fillers,
            "width_changed": width_changed,
            "filler_masters": filler_masters,
            "drt_bot": drt_bot,
            "top_l": top_l,
        }}),
        encoding="utf-8",
    )
    design.evalTclString(f'write_db "{{_pa_odb}}"')
    print("PHOENIX_PY_ECO_PA_DONE", flush=True)
    raise SystemExit(0)

no_pa_flag = "-no_pin_access " if (is_m_naming and all_have_aps and not width_changed) else ""
design.evalTclString(
    f'read_guides "{{cfg["eco_clean_guide"]}}"; '
    f'detailed_route {{no_pa_flag}}-bottom_routing_layer {{drt_bot}} -top_routing_layer {{top_l}} '
    f'-output_drc "{{cfg["drc_rpt"]}}" -droute_end_iter 24 -verbose 0'
)

if not width_changed:
    for fname, fmn, (fx, fy), fori in saved_fillers:
        fm = db.findMaster(fmn)
        if fm is not None:
            fi = odb.dbInst.create(block, fm, fname)
            fi.setOrient(fori)
            fi.setLocation(fx, fy)
            fi.setPlacementStatus("PLACED")
elif filler_masters:
    design.evalTclString("filler_placement {{" + " ".join(filler_masters) + "}}")

if cfg["rcx_rules"]:
    design.evalTclString(
        f'extract_parasitics -ext_model_file "{{cfg["rcx_rules"]}}" -max_res 0 -coupling_threshold 0.1; '
        f'write_spef "{{cfg["eco_spef"]}}"'
    )

_dump_locs(cfg["post_locs_p"])
design.evalTclString(f'write_db "{{cfg["final_odb"]}}"; write_verilog "{{cfg["post_pnl"]}}"')
print("PHOENIX_PY_ECO_DONE", flush=True)
""",
            encoding="utf-8",
        )
        eco_drt_py = out_p / "apply_eco_drt.py"
        eco_drt_py.write_text(
            f"""import json
from pathlib import Path
import odb
from openroad import Design, Tech

cfg = json.loads(Path({str(eco_cfg_p)!r}).read_text(encoding="utf-8"))
pa_dir = Path(cfg["final_odb"]).parent
st = json.loads((pa_dir / "eco_fillers.json").read_text(encoding="utf-8"))
tech = Tech()
for lp in cfg["libs_tt"]:
    tech.readLiberty(lp)
design = Design(tech)
design.readDb(str(pa_dir / "eco_pa.odb"))
design.evalTclString('set_thread_count 4; read_sdc "' + cfg["sdc_p"] + '"')
db = design.getTech().getDB()
block = design.getBlock()

def _is_filler(inst):
    ms = inst.getMaster()
    mn = ms.getName()
    return ms.isFiller() or inst.getName().startswith("FILLER_") or mn.upper().startswith("FILL")

def _dump_locs(path_s):
    lines = []
    for inst in block.getInsts():
        if inst.isPlaced() and not _is_filler(inst):
            lx, ly = inst.getLocation()
            lines.append(f"{{inst.getName()}}|{{inst.getOrient()}}|{{lx}}|{{ly}}|{{inst.getMaster().getName()}}")
    Path(path_s).write_text("\\n".join(lines) + ("\\n" if lines else ""), encoding="utf-8")

no_pa_flag = "-no_pin_access " if not st["width_changed"] else ""
design.evalTclString(
    f'read_guides "{{cfg["eco_clean_guide"]}}"; '
    f'detailed_route {{no_pa_flag}}-bottom_routing_layer {{st["drt_bot"]}} -top_routing_layer {{st["top_l"]}} '
    f'-output_drc "{{cfg["drc_rpt"]}}" -droute_end_iter 24 -verbose 0'
)

if not st["width_changed"]:
    for fname, fmn, (fx, fy), fori in st["saved_fillers"]:
        fm = db.findMaster(fmn)
        if fm is not None:
            fi = odb.dbInst.create(block, fm, fname)
            fi.setOrient(fori)
            fi.setLocation(fx, fy)
            fi.setPlacementStatus("PLACED")
elif st["filler_masters"]:
    design.evalTclString("filler_placement {{" + " ".join(st["filler_masters"]) + "}}")

if cfg["rcx_rules"]:
    design.evalTclString(
        f'extract_parasitics -ext_model_file "{{cfg["rcx_rules"]}}" -max_res 0 -coupling_threshold 0.1; '
        f'write_spef "{{cfg["eco_spef"]}}"'
    )

_dump_locs(cfg["post_locs_p"])
design.evalTclString(f'write_db "{{cfg["final_odb"]}}"; write_verilog "{{cfg["post_pnl"]}}"')
print("PHOENIX_PY_ECO_DONE", flush=True)
""",
            encoding="utf-8",
        )
        try:
            proc = subprocess.run(
                [resolved_or, "-no_init", "-python", "-exit", str(eco_py)],
                capture_output=True,
                text=True,
                check=False,
                timeout=240,
            )
        except subprocess.TimeoutExpired:
            return _rollback("OPENROAD_TIMEOUT", "OpenROAD Python physical ECO timed out after 240s")
        combined_out = (proc.stdout or "") + "\n" + (proc.stderr or "")
        has_or_err = any("[ERROR " in ln for ln in combined_out.splitlines())
        if proc.returncode == 0 and not has_or_err and "PHOENIX_PY_ECO_PA_DONE" in combined_out:
            try:
                proc = subprocess.run(
                    [resolved_or, "-no_init", "-python", "-exit", str(eco_drt_py)],
                    capture_output=True,
                    text=True,
                    check=False,
                    timeout=240,
                )
            except subprocess.TimeoutExpired:
                return _rollback("OPENROAD_TIMEOUT", "OpenROAD Python physical ECO DRT timed out after 240s")
            combined_out = combined_out + "\n" + (proc.stdout or "") + "\n" + (proc.stderr or "")
            has_or_err = any("[ERROR " in ln for ln in combined_out.splitlines())
        if proc.returncode != 0 or has_or_err or not final_odb.is_file() or not post_pnl.is_file() or not drc_rpt.is_file():
            f_stage = (
                "MID_EDIT" if inject_fault == "mid_edit"
                else "LEGALIZE" if inject_fault == "legalize"
                else "TIMING" if inject_fault == "timing"
                else "ROUTE" if inject_fault == "route"
                else "OPENROAD_ECO"
            )
            return _rollback(f_stage, combined_out[-1200:].strip())
    else:
        try:
            proc = subprocess.run(
                [resolved_or, "-no_init", "-exit", str(eco_tcl)],
                capture_output=True,
                text=True,
                check=False,
                timeout=240,
            )
        except subprocess.TimeoutExpired:
            return _rollback("OPENROAD_TIMEOUT", "OpenROAD physical ECO timed out after 240s")

        if proc.returncode != 0 or not final_odb.is_file() or not post_pnl.is_file():
            f_stage = (
                "MID_EDIT" if inject_fault == "mid_edit"
                else "LEGALIZE" if inject_fault == "legalize"
                else "TIMING" if inject_fault == "timing"
                else "ROUTE" if inject_fault == "route"
                else "OPENROAD_ECO"
            )
            return _rollback(f_stage, (proc.stderr or proc.stdout)[-800:].strip())

    # Count TrDRC violations
    tr_drc = 0
    if drc_rpt.is_file():
        tr_drc = len(re.findall(r"(?m)^violation type:", drc_rpt.read_text(encoding="utf-8", errors="replace")))
    if tr_drc != 0:
        return _rollback("DETAIL_ROUTE_DRC", f"Detailed route produced {tr_drc} TrDRC violations")

    # Compute placement churn (ECO-05, ECO-12)
    def _load_locs(p: StdPath) -> dict[str, tuple[str, int, int, str]]:
        out: dict[str, tuple[str, int, int, str]] = {}
        if p.is_file():
            for ln in p.read_text(encoding="utf-8", errors="replace").splitlines():
                ps = ln.split("|")
                if len(ps) == 5:
                    out[ps[0]] = (ps[1], int(ps[2]), int(ps[3]), ps[4])
        return out

    pre_locs = _load_locs(pre_locs_p)
    post_locs = _load_locs(post_locs_p)
    unchanged_insts = 0
    displaced_insts = 0
    master_swapped = 0
    for iname, pre_v in pre_locs.items():
        if iname in post_locs:
            post_v = post_locs[iname]
            if pre_v[3] != post_v[3]:
                master_swapped += 1
            if pre_v[1] == post_v[1] and pre_v[2] == post_v[2] and pre_v[0] == post_v[0]:
                unchanged_insts += 1
            else:
                displaced_insts += 1

    # 3. 3-corner OpenSTA verification on post-ECO netlist + SPEF (ECO-08)
    extra_min_paths = [StdPath(p).resolve() for p in (extra_liberties_min or []) if StdPath(p).is_file()]
    extra_max_paths = [StdPath(p).resolve() for p in (extra_liberties_max or []) if StdPath(p).is_file()]
    sta_corners: dict[str, dict[str, Any]] = {}
    corner_libs: list[tuple[str, list[StdPath]]] = [("nom_tt", [lib_tt_p, *extra_tt_paths])]
    if liberty_min and StdPath(liberty_min).is_file():
        corner_libs.append(("min_ff", [StdPath(liberty_min).resolve(), *extra_min_paths]))
    if liberty_max and StdPath(liberty_max).is_file():
        corner_libs.append(("max_ss", [StdPath(liberty_max).resolve(), *extra_max_paths]))

    if StdPath(resolved_sta).is_file():
        for cname, clibs in corner_libs:
            stcl = out_p / f"sta_{cname}.tcl"
            spef_ln = f'read_spef "{eco_spef}"' if eco_spef.is_file() else ""
            rd_libs_txt = "\n".join(f'read_liberty "{cl}"' for cl in clibs)
            stcl.write_text(
                f"""{rd_libs_txt}
read_verilog "{post_pnl}"
link_design {top_module}
read_sdc "{sdc_p}"
{spef_ln}
set wns_max [sta::worst_slack_cmd "max"]
set whs_min [sta::worst_slack_cmd "min"]
puts "PHX_STA_WNS=$wns_max"
puts "PHX_STA_WHS=$whs_min"
exit
""",
                encoding="utf-8",
            )
            sp = subprocess.run([resolved_sta, "-no_init", "-exit", str(stcl)], capture_output=True, text=True, check=False, timeout=60)
            m_w = re.search(r"PHX_STA_WNS=([\-0-9.eE+]+)", sp.stdout)
            m_h = re.search(r"PHX_STA_WHS=([\-0-9.eE+]+)", sp.stdout)
            def _to_ps(v_str: str) -> float:
                v = float(v_str)
                return round(v * 1e12 if abs(v) < 1e-4 else v * 1000.0, 3)
            sta_corners[cname] = {
                "rc": sp.returncode,
                "wns_setup_ps": _to_ps(m_w.group(1)) if m_w else None,
                "whs_hold_ps": _to_ps(m_h.group(1)) if m_h else None,
            }

    # 4. Optional real KLayout DRC check when a GDS input and DRC deck are provided (ECO-08)
    klayout_drc_violations: int | None = None
    klayout_bin = shutil.which("klayout")
    if klayout_drc_deck and cell_gds and StdPath(klayout_drc_deck).is_file() and klayout_bin:
        drc_lyrdb = out_p / "eco_klayout_drc.lyrdb"
        gds_in = StdPath(cell_gds[0]).resolve()
        kp = subprocess.run(
            [
                klayout_bin, "-b",
                "-r", str(StdPath(klayout_drc_deck).resolve()),
                "-rd", f"input={gds_in}",
                "-rd", f"top_cell={top_module}",
                "-rd", f"report={drc_lyrdb}",
            ],
            capture_output=True, text=True, check=False, timeout=120,
        )
        if kp.returncode != 0:
            return _rollback("KLAYOUT_DRC_ERROR", (kp.stderr or kp.stdout)[-800:].strip())
        if drc_lyrdb.is_file():
            klayout_drc_violations = len(re.findall(r"<item>", drc_lyrdb.read_text(encoding="utf-8", errors="replace")))
            if klayout_drc_violations != 0:
                return _rollback("KLAYOUT_DRC_FAIL", f"KLayout DRC reported {klayout_drc_violations} violations")

    # 5. Formal Yosys SAT equivalence proof: post-ECO physical netlist vs intended B RTL (ECO-08)
    formal_status = "SKIPPED_NO_RTL"
    if b_rtl_files:
        sim_v = out_p / "eco_sim_cells.v"
        all_lib_txt = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in [lib_tt_p, *extra_tt_paths])
        sim_v.write_text(
            _eco_generate_sim_models(all_lib_txt, post_pnl.read_text(encoding="utf-8", errors="replace")),
            encoding="utf-8",
        )
        has_sv = any(StdPath(rf).suffix.lower() == ".sv" for rf in b_rtl_files)
        rtl_files_joined = " ".join(str(StdPath(rf).resolve()) for rf in b_rtl_files)
        ys_eq = out_p / "eco_equiv.ys"
        if upf_const_pins:
            # Parse RTL and gate-level top-module ports so gate-only UPF ports (e.g. pd_accel_sleep_ack) tie off cleanly.
            def _parse_ansi_ports(src_txt: str, mod_name: str) -> tuple[list[tuple[str, str]], list[tuple[str, str]]]:
                ins: list[tuple[str, str]] = []
                outs: list[tuple[str, str]] = []
                mh = re.search(rf"\bmodule\s+{re.escape(mod_name)}\s*\((.*?)\)\s*;", src_txt, re.S)
                if not mh:
                    return ins, outs
                hdr = re.sub(r"//.*", "", mh.group(1))
                for dm in re.finditer(r"\b(input|output)\b(?:\s+(?:wire|reg|logic))?\s*(\[\s*\d+\s*:\s*\d+\s*\])?\s*([A-Za-z_][A-Za-z0-9_]*)", hdr):
                    dr, rng, pn = dm.group(1), (dm.group(2) or "").strip(), dm.group(3)
                    (ins if dr == "input" else outs).append((f"{rng} {pn}".strip(), pn))
                return ins, outs

            def _parse_non_ansi_ports(src_txt: str, mod_name: str) -> tuple[list[tuple[str, str]], list[tuple[str, str]]]:
                ins: list[tuple[str, str]] = []
                outs: list[tuple[str, str]] = []
                mh = re.search(rf"\bmodule\s+{re.escape(mod_name)}\s*\((.*?)\)\s*;(.*?)\bendmodule\b", src_txt, re.S)
                if not mh:
                    return ins, outs
                for dm in re.finditer(r"\b(input|output)\b(?:\s+(?:wire|reg|logic))?\s*(\[\s*\d+\s*:\s*\d+\s*\])?\s*([^;]+);", mh.group(2)):
                    dr, rng, nms = dm.group(1), (dm.group(2) or "").strip(), dm.group(3)
                    for nm in nms.split(","):
                        pn = nm.strip().lstrip("\\")
                        if pn:
                            (ins if dr == "input" else outs).append((f"{rng} {pn}".strip(), pn))
                return ins, outs

            rtl_joined_txt = "\n".join(StdPath(rf).read_text(encoding="utf-8", errors="replace") for rf in b_rtl_files)
            r_in, r_out = _parse_ansi_ports(rtl_joined_txt, top_module)
            if not r_in and not r_out:
                r_in, r_out = _parse_non_ansi_ports(rtl_joined_txt, top_module)
            pnl_txt = post_pnl.read_text(encoding="utf-8", errors="replace")
            g_in, g_out = _parse_non_ansi_ports(pnl_txt, top_module)
            if not g_in and not g_out:
                g_in, g_out = _parse_ansi_ports(pnl_txt, top_module)

            r_in_names = {p for _, p in r_in}
            r_out_names = {p for _, p in r_out}
            g_in_names = {p for _, p in g_in}
            g_out_names = {p for _, p in g_out}

            w_in = [(d, p) for d, p in r_in if p in g_in_names and p not in upf_const_pins]
            w_out = [(d, p) for d, p in r_out if p in g_out_names and p not in upf_const_pins]
            all_w_ports = [p for _, p in w_in] + [p for _, p in w_out]

            def _emit_wrapper(in_names: set[str], out_names: set[str]) -> str:
                conns: list[str] = []
                extras: list[str] = []
                for _, p in w_in + w_out:
                    conns.append(f".{p}({p})")
                for pk, pv in sorted(upf_const_pins.items()):
                    if pk in in_names:
                        conns.append(f".{pk}(1'b{int(pv)})")
                for pk in sorted(out_names - {p for _, p in w_out}):
                    extras.append(f"  wire _unconn_{pk};")
                    conns.append(f".{pk}(_unconn_{pk})")
                for pk in sorted((in_names - {p for _, p in w_in}) - set(upf_const_pins)):
                    conns.append(f".{pk}(1'b0)")
                lines = [f"module _phx_upf_eq_wrap({', '.join(all_w_ports)});"]
                lines.extend(f"  input {decl};" for decl, _ in w_in)
                lines.extend(f"  output {decl};" for decl, _ in w_out)
                lines.extend(extras)
                lines.append(f"  {top_module} u_dut({', '.join(conns)});")
                lines.append("endmodule\n")
                return "\n".join(lines)

            wrap_rtl_v = out_p / "eco_upf_wrap_rtl.v"
            wrap_gate_v = out_p / "eco_upf_wrap_gate.v"
            wrap_rtl_v.write_text(_emit_wrapper(r_in_names, r_out_names), encoding="utf-8")
            wrap_gate_v.write_text(_emit_wrapper(g_in_names, g_out_names), encoding="utf-8")
            rtl_read_cmd = (
                f"read_slang --top _phx_upf_eq_wrap {rtl_files_joined} {wrap_rtl_v}"
                if has_sv
                else f"read_verilog -sv {rtl_files_joined} {wrap_rtl_v}"
            )
            sat_cmd = (
                "sat -seq 6 -set-at 1 in_rst_n 0 -prove-skip 2 -prove trigger 0 -verify miter"
                if any(p == "rst_n" for _, p in w_in)
                else "sat -seq 6 -set-init-zero -prove trigger 0 -verify miter"
            )
            ys_eq.write_text(
                f"""{rtl_read_cmd}
hierarchy -check -top _phx_upf_eq_wrap; proc; flatten; opt; async2sync; opt_clean -purge
design -stash gold_d
read_verilog {sim_v} {post_pnl} {wrap_gate_v}
hierarchy -check -top _phx_upf_eq_wrap; proc; flatten; opt; async2sync; opt_clean -purge
rename _phx_upf_eq_wrap gate
design -copy-from gold_d -as gold _phx_upf_eq_wrap
miter -equiv -flatten -make_assert -make_outputs gold gate miter
hierarchy -top miter
opt_clean -purge
{sat_cmd}
""",
                encoding="utf-8",
            )
        else:
            rtl_cmds = " ".join(f'read_verilog -sv "{StdPath(rf).resolve()}"' for rf in b_rtl_files)
            ys_eq.write_text(
                f"""{rtl_cmds}
hierarchy -check -top {top_module}; proc; flatten; opt_clean -purge; async2sync
design -stash gold_d
read_verilog "{sim_v}" "{post_pnl}"
hierarchy -check -top {top_module}; proc; flatten; opt_clean -purge; async2sync
rename {top_module} gate
design -copy-from gold_d -as gold {top_module}
equiv_make gold gate equiv
hierarchy -top equiv
equiv_simple -undef
equiv_induct -undef
equiv_status -assert
""",
                encoding="utf-8",
            )
        ep = subprocess.run([resolved_yosys, "-Q", "-s", str(ys_eq)], capture_output=True, text=True, check=False, timeout=120)
        if ep.returncode != 0:
            return _rollback("FORMAL_EQUIV_FAIL", (ep.stderr or ep.stdout)[-800:].strip())
        formal_status = "PASS_PROVED"

    m_rc = re.search(r"PHOENIX_ECO_INVALIDATED_RC_NETS=(\d+)", proc.stdout)
    acc_sha_after = sha256_file(acc_p)
    return {
        "schema": "phoenix.eco.physical_result.v1",
        "applied": True,
        "rolled_back": False,
        "action": "ECO_COMMITTED_ISOLATED",
        "inject_fault": inject_fault,
        "accepted_a_sha256_before": acc_sha_before,
        "accepted_a_sha256_after": acc_sha_after,
        "accepted_a_sha256_intact": acc_sha_before == acc_sha_after,
        "eco_odb_path": str(final_odb),
        "eco_odb_sha256": sha256_file(final_odb),
        "eco_pnl_path": str(post_pnl),
        "eco_pnl_sha256": sha256_file(post_pnl),
        "eco_spef_path": str(eco_spef) if eco_spef.is_file() else "",
        "eco_spef_sha256": sha256_file(eco_spef) if eco_spef.is_file() else "",
        "invalidated_rc_nets": int(m_rc.group(1)) if m_rc else 0,
        "pre_placed_instances": len(pre_locs),
        "post_placed_instances": len(post_locs),
        "unaffected_preserved_instances": unchanged_insts,
        "displaced_instances": displaced_insts,
        "master_swapped_instances": master_swapped,
        "tr_drc_violations": tr_drc,
        "tritonroute_drc_violations": tr_drc,
        "klayout_drc_violations": klayout_drc_violations,
        "sta_corners": sta_corners,
        "formal_proof": formal_status,
        "lec_status": formal_status,
        "eco_wall_ms": round((time.perf_counter() - t0) * 1000.0, 3),
    }

