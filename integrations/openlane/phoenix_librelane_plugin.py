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
                Literal["stock_clean", "fork_clean", "fork_incremental"],
                "Synthesis execution route: stock_clean, fork_clean (cache disabled), or fork_incremental.",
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
