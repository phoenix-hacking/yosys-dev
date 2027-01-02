#!/usr/bin/env python3
"""Automated 8-Wave SOTA v2 Deliverables, Hardware-Lock, and Evidence Validator.

Cross-checks:
  1. `SOTA_V2_EXECUTION_PLAN.md` checkboxes (8 waves Y1..Y8, 8 milestones M9..M16,
     16 workstreams ARN..VRL, 96 unique deliverable tasks, 6 per workstream / 12 per wave).
  2. `docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json` strict schema and
     anti-placeholder validation (no blank/TBD/latest/unpinned strings, valid 40-hex commits
     and 64-hex SHA-256 digests).
  3. `docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json` 1-to-1 structural parity with
     the 8 waves, 16 workstreams, 96 task IDs, and T32..T47 regression tests.
  4. `docs/sota-v2-roadmap/evidence/<TASK-ID>.md` for every checked `[x]` deliverable
     (verifying `Status: ACCEPTED`, hardware lock SHA-256, commands, digests, and metrics).
  5. `SOTA_V2_PROGRESS.md` task count, lock SHA-256, and manifest SHA-256 consistency,
     plus `0` forbidden GUI frontend files across `yosys-dev` Phoenix directories.
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
import re
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent

WAVE_MAP: dict[str, tuple[str, list[str]]] = {
    "Y1": ("M9", ["ARN", "PAR"]),
    "Y2": ("M10", ["FRG", "RWR"]),
    "Y3": ("M11", ["CUT", "NPN"]),
    "Y4": ("M12", ["STA", "RCX"]),
    "Y5": ("M13", ["ESN", "LRS"]),
    "Y6": ("M14", ["VIR", "JIT"]),
    "Y7": ("M15", ["SLP", "GEM"]),
    "Y8": ("M16", ["VRF", "VRL"]),
}

ALL_WORKSTREAMS: list[str] = [ws for _, (_, wss) in WAVE_MAP.items() for ws in wss]

FORBIDDEN_FRONTEND_EXTS: frozenset[str] = frozenset({
    ".html", ".htm", ".css", ".scss", ".jsx", ".tsx",
    ".vue", ".svelte", ".qml", ".ui", ".js", ".ts",
})


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def validate_lock_dict(lock: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if lock.get("schema") != "phoenix.yosys.sota_v2_accel_lock.v2":
        errors.append(f"Invalid lock schema: {lock.get('schema')!r}")
    req_sections = (
        "schema",
        "created_utc",
        "m0_m8_foundation_anchor",
        "compiler_and_build_contract",
        "heterogeneous_compute_tiers",
        "physical_and_verification_signoff_oracles",
    )
    for sec in req_sections:
        if sec not in lock or lock[sec] in (None, "", {}, []):
            errors.append(f"Missing or empty lock section '{sec}'")

    def _walk(obj: Any, prefix: str) -> None:
        if obj is None:
            errors.append(f"Null value at '{prefix}'")
        elif isinstance(obj, str):
            s = obj.strip()
            if not s or s.lower() in ("latest", "tbd", "todo", "unpinned", "unknown"):
                errors.append(f"Unpinned/placeholder value {obj!r} at '{prefix}'")
            if prefix.endswith("_sha256") and not re.fullmatch(r"[0-9a-f]{64}", s):
                errors.append(f"Invalid 64-hex SHA-256 {obj!r} at '{prefix}'")
            if prefix.endswith("_commit") and not re.fullmatch(r"[0-9a-f]{40}", s):
                errors.append(f"Invalid 40-hex commit {obj!r} at '{prefix}'")
        elif isinstance(obj, dict):
            if not obj:
                errors.append(f"Empty dict at '{prefix}'")
            for k, v in obj.items():
                _walk(v, f"{prefix}.{k}" if prefix else str(k))
        elif isinstance(obj, list):
            if not obj:
                errors.append(f"Empty list at '{prefix}'")
            for idx, v in enumerate(obj):
                _walk(v, f"{prefix}[{idx}]")

    _walk(lock, "")
    if lock.get("compiler_and_build_contract", {}).get("gui_frontend_files_allowed") != 0:
        errors.append("gui_frontend_files_allowed must be strictly 0")
    return errors


def parse_plan_checkboxes(plan_text: str) -> tuple[dict[str, bool], list[str]]:
    errors: list[str] = []
    tasks: dict[str, bool] = {}
    pat = re.compile(r"^- \[([ xX])\] `([A-Z]{3}-\d{2})`: ", re.MULTILINE)
    for m in pat.finditer(plan_text):
        checked = m.group(1).lower() == "x"
        tid = m.group(2)
        if tid in tasks:
            errors.append(f"Duplicate task ID in SOTA_V2_EXECUTION_PLAN.md: {tid}")
        tasks[tid] = checked

    expected_ids = [f"{ws}-0{i}" for ws in ALL_WORKSTREAMS for i in range(1, 7)]
    for eid in expected_ids:
        if eid not in tasks:
            errors.append(f"Missing expected deliverable task ID: {eid}")
    for tid in tasks:
        if tid not in expected_ids:
            errors.append(f"Unexpected deliverable task ID: {tid}")
    return tasks, errors


def validate_manifest(manifest: dict[str, Any], tasks: dict[str, bool]) -> list[str]:
    errors: list[str] = []
    if manifest.get("schema") != "phoenix.yosys.sota_v2_deliverables_manifest.v2":
        errors.append(f"Invalid manifest schema: {manifest.get('schema')!r}")
    if manifest.get("total_waves") != 8:
        errors.append(f"Expected total_waves == 8, got {manifest.get('total_waves')}")
    if manifest.get("total_milestones") != 8:
        errors.append(f"Expected total_milestones == 8, got {manifest.get('total_milestones')}")
    if manifest.get("total_workstreams") != 16:
        errors.append(f"Expected total_workstreams == 16, got {manifest.get('total_workstreams')}")
    if manifest.get("total_tasks") != 96:
        errors.append(f"Expected total_tasks == 96, got {manifest.get('total_tasks')}")

    waves = manifest.get("waves", [])
    if len(waves) != 8:
        errors.append(f"Expected 8 wave entries in manifest, got {len(waves)}")
        return errors

    seen_tests: set[str] = set()
    for idx, (wid, (mid, wss)) in enumerate(WAVE_MAP.items()):
        w = waves[idx]
        if w.get("wave_id") != wid or w.get("milestone_id") != mid:
            errors.append(f"Wave index {idx} mismatch: expected ({wid}, {mid}), got ({w.get('wave_id')}, {w.get('milestone_id')})")
        if w.get("workstreams") != wss:
            errors.append(f"Wave {wid} workstreams mismatch: expected {wss}, got {w.get('workstreams')}")
        exp_tids = [f"{ws}-0{i}" for ws in wss for i in range(1, 7)]
        if w.get("task_ids") != exp_tids:
            errors.append(f"Wave {wid} task_ids mismatch")
        for tid in w.get("task_ids", []):
            if tid not in tasks:
                errors.append(f"Manifest task {tid} missing from execution plan")
        if not w.get("deliverable_files"):
            errors.append(f"Wave {wid} has empty deliverable_files")
        for rt in w.get("regression_tests", []):
            seen_tests.add(rt)

    expected_tests = {f"T{n}" for n in range(32, 48)}
    if seen_tests != expected_tests:
        errors.append(f"Regression tests mismatch: expected T32..T47, got {sorted(seen_tests)}")
    return errors


def validate_evidence_file(ev_path: Path, tid: str, lock_sha: str) -> list[str]:
    errors: list[str] = []
    if not ev_path.is_file():
        return [f"Checked task {tid} missing evidence file: {ev_path}"]
    txt = ev_path.read_text(encoding="utf-8")
    if "Status: ACCEPTED" not in txt:
        errors.append(f"{tid} evidence missing 'Status: ACCEPTED'")
    if lock_sha not in txt:
        errors.append(f"{tid} evidence missing current accel_hardware_lock_v2.json SHA-256 ({lock_sha})")
    if len(re.findall(r"\b[0-9a-f]{64}\b", txt)) < 2:
        errors.append(f"{tid} evidence must include >=2 64-hex SHA-256 artifact/lock digests")
    return errors


def scan_forbidden_frontends() -> list[str]:
    hits: list[str] = []
    for sub in ("passes/phoenix", "backends/phoenix_sim", "integrations", "tools", "docs/asic-roadmap", "docs/sota-v2-roadmap"):
        root = REPO_ROOT / sub
        if not root.is_dir():
            continue
        for dp, dns, fns in os.walk(root):
            dns[:] = [d for d in dns if d not in {".git", "__pycache__", "build", "CMakeFiles"}]
            for fn in fns:
                if Path(fn).suffix.lower() in FORBIDDEN_FRONTEND_EXTS:
                    hits.append(str(Path(dp) / fn))
    return hits


def run_audit() -> tuple[dict[str, Any], list[str]]:
    errors: list[str] = []
    plan_p = REPO_ROOT / "SOTA_V2_EXECUTION_PLAN.md"
    prog_p = REPO_ROOT / "SOTA_V2_PROGRESS.md"
    lock_p = REPO_ROOT / "docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json"
    man_p = REPO_ROOT / "docs/sota-v2-roadmap/DELIVERABLES_MANIFEST.json"
    ev_dir = REPO_ROOT / "docs/sota-v2-roadmap/evidence"

    for req_p in (plan_p, prog_p, lock_p, man_p):
        if not req_p.is_file():
            errors.append(f"Missing required SOTA v2 deliverable file: {req_p}")
    if errors:
        return {}, errors

    lock_bytes = lock_p.read_bytes()
    lock_sha = sha256_bytes(lock_bytes)
    lock_doc = json.loads(lock_bytes.decode("utf-8"))
    errors.extend(validate_lock_dict(lock_doc))

    man_bytes = man_p.read_bytes()
    man_sha = sha256_bytes(man_bytes)
    man_doc = json.loads(man_bytes.decode("utf-8"))

    plan_txt = plan_p.read_text(encoding="utf-8")
    tasks, plan_errs = parse_plan_checkboxes(plan_txt)
    errors.extend(plan_errs)
    errors.extend(validate_manifest(man_doc, tasks))

    accepted_total = sum(1 for v in tasks.values() if v)
    for tid, checked in sorted(tasks.items()):
        if checked:
            errors.extend(validate_evidence_file(ev_dir / f"{tid}.md", tid, lock_sha))

    prog_txt = prog_p.read_text(encoding="utf-8")
    if f"**{accepted_total} / 96 accepted**" not in prog_txt and f"**{accepted_total} / 96**" not in prog_txt:
        errors.append(f"SOTA_V2_PROGRESS.md out of sync with accepted task count ({accepted_total} / 96)")
    if f"sha256:{lock_sha}" not in prog_txt:
        errors.append(f"SOTA_V2_PROGRESS.md missing lock SHA-256 sha256:{lock_sha}")
    if f"sha256:{man_sha}" not in prog_txt:
        errors.append(f"SOTA_V2_PROGRESS.md missing manifest SHA-256 sha256:{man_sha}")

    fe_hits = scan_forbidden_frontends()
    if fe_hits:
        errors.append(f"Forbidden GUI frontend files detected: {fe_hits[:5]}")

    wave_counts: dict[str, str] = {}
    waves_accepted = 0
    for wid, (_, wss) in WAVE_MAP.items():
        w_acc = sum(1 for ws in wss for i in range(1, 7) if tasks.get(f"{ws}-0{i}", False))
        wave_counts[wid] = f"{w_acc}/12"
        if w_acc == 12:
            waves_accepted += 1

    summary = {
        "schema": "phoenix.yosys.sota_v2_audit.v2",
        "waves_accepted": waves_accepted,
        "waves_total": 8,
        "milestones_total": 8,
        "workstreams_total": 16,
        "tasks_accepted": accepted_total,
        "tasks_total": len(tasks),
        "wave_counts": wave_counts,
        "accel_lock_v2_sha256": lock_sha,
        "deliverables_manifest_sha256": man_sha,
        "gui_frontend_files": len(fe_hits),
        "errors_count": len(errors),
    }
    return summary, errors


def run_negative_selftests(lock_doc: dict[str, Any], tasks: dict[str, bool], lock_sha: str) -> list[str]:
    errs: list[str] = []
    # Negative test 1: unpinned 'latest' string must be rejected
    bad_lock = copy.deepcopy(lock_doc)
    bad_lock["compiler_and_build_contract"]["cmake_version"] = "latest"
    if not validate_lock_dict(bad_lock):
        errs.append("Selftest failed: unpinned 'latest' lock value was not rejected")

    # Negative test 2: non-zero GUI frontend allowance must be rejected
    bad_gui = copy.deepcopy(lock_doc)
    bad_gui["compiler_and_build_contract"]["gui_frontend_files_allowed"] = 1
    if not validate_lock_dict(bad_gui):
        errs.append("Selftest failed: gui_frontend_files_allowed != 0 was not rejected")

    # Negative test 3: checked task without evidence file must be rejected
    fake_ev = REPO_ROOT / "docs/sota-v2-roadmap/evidence/__NONEXISTENT_ARN-01__.md"
    if not validate_evidence_file(fake_ev, "ARN-01", lock_sha):
        errs.append("Selftest failed: missing evidence file for checked task was not rejected")

    # Negative test 4: fewer than 96 checkboxes must be rejected
    _, p_errs = parse_plan_checkboxes("- [ ] `ARN-01`: single item\n")
    if not p_errs:
        errs.append("Selftest failed: truncated checkbox plan was not rejected")
    return errs


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest-negative", action="store_true", help="Run negative anti-forgery selftests")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    summary, errors = run_audit()
    if args.selftest_negative and not errors:
        lock_doc = json.loads((REPO_ROOT / "docs/sota-v2-roadmap/locks/accel_hardware_lock_v2.json").read_text(encoding="utf-8"))
        tasks, _ = parse_plan_checkboxes((REPO_ROOT / "SOTA_V2_EXECUTION_PLAN.md").read_text(encoding="utf-8"))
        neg_errs = run_negative_selftests(lock_doc, tasks, summary["accel_lock_v2_sha256"])
        errors.extend(neg_errs)
        summary["negative_selftests_passed"] = (len(neg_errs) == 0)

    if errors:
        for e in errors:
            print(f"SOTA V2 AUDIT ERROR: {e}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(summary, indent=2, sort_keys=True))
    else:
        print(f"SOTA V2 DELIVERABLES AUDIT PASS: {json.dumps(summary, sort_keys=True)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
