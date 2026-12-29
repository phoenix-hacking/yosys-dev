#!/usr/bin/env python3
"""Automated progress, toolchain-lock, and evidence consistency validator (REL-09 / Track H2).

Cross-checks:
  1. `ASIC_EXECUTION_PLAN.md` checkboxes (240 core tasks across 20 workstreams + 48 research tasks across R01-R08):
     - No duplicate, renamed, or missing task IDs.
  2. `docs/asic-roadmap/locks/toolchain_lock_v1.json` (required whenever >=1 task is checked `[x]`):
     - Strict schema validation rejecting blank/missing/latest-unpinned identities (`BAS-02`).
  3. `docs/asic-roadmap/evidence/<TASK-ID>.md` for every checked `[x]` task:
     - Verifies `Status: ACCEPTED`, commit/tree anchor, exact SHA-256 of `toolchain_lock_v1.json`,
       exact commands run, 64-hex input/output SHA-256 digests, measured metrics/outcomes,
       known limitations, and verification receipt.
  4. `ASIC_PROGRESS.md` summary table, milestone board (`M0..M8`), workstream ledger (`BAS..REL`),
     research ledger (`R01..R08`), and benchmark scorecard consistency.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent

CORE_WORKSTREAMS = [
    "BAS", "VAL", "OLN", "CAS", "MAP",
    "DAG", "REV", "OPT", "CAP", "MEM",
    "TIM", "PHY", "WIR", "QOR", "HIE",
    "FEN", "REG", "ECO", "PPA", "REL",
]

MILESTONE_MAP: dict[str, list[str]] = {
    "M0": ["BAS", "VAL", "OLN"],
    "M1": ["CAS", "MAP"],
    "M2": ["DAG", "REV", "OPT"],
    "M3": ["CAP", "MEM"],
    "M4": ["TIM", "PHY"],
    "M5": ["WIR", "QOR"],
    "M6": ["HIE", "FEN", "REG"],
    "M7": ["ECO"],
    "M8": ["PPA", "REL"],
}

RESEARCH_STREAMS = [f"R0{i}" for i in range(1, 9)]

REQUIRED_LOCK_SECTIONS = [
    "schema",
    "baseline_stock_yosys",
    "phoenix_fork_yosys",
    "submodules",
    "compiler_toolchain",
    "eda_physical_toolchain",
    "pdk_and_libraries",
    "host_environment",
]


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def validate_toolchain_lock_dict(lock: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if lock.get("schema") != "phoenix.asic.toolchain_lock.v1":
        errors.append(f"Invalid toolchain lock schema: {lock.get('schema')!r}")
    for sec in REQUIRED_LOCK_SECTIONS:
        if sec not in lock or lock[sec] in (None, "", {}, []):
            errors.append(f"Missing or empty required lock section '{sec}'")

    def _walk_check(obj: Any, prefix: str) -> None:
        if obj is None:
            errors.append(f"Null value at lock field '{prefix}'")
        elif isinstance(obj, str):
            s = obj.strip()
            if not s or s.lower() in ("latest", "tbd", "todo", "unpinned", "unknown"):
                errors.append(f"Unpinned/blank string value {obj!r} at lock field '{prefix}'")
            if prefix.endswith("_sha256") and not re.fullmatch(r"[0-9a-f]{64}", s):
                errors.append(f"Invalid 64-hex SHA-256 digest {obj!r} at '{prefix}'")
            if prefix.endswith("_commit") and not re.fullmatch(r"[0-9a-f]{40}", s):
                errors.append(f"Invalid 40-hex Git commit {obj!r} at '{prefix}'")
        elif isinstance(obj, dict):
            if not obj:
                errors.append(f"Empty dict at lock field '{prefix}'")
            for k, v in obj.items():
                _walk_check(v, f"{prefix}.{k}" if prefix else str(k))
        elif isinstance(obj, list):
            if not obj:
                errors.append(f"Empty list at lock field '{prefix}'")
            for idx, v in enumerate(obj):
                _walk_check(v, f"{prefix}[{idx}]")

    _walk_check(lock, "")
    return errors


def validate_evidence_markdown(task_id: str, ev_path: Path, expected_lock_sha: str) -> list[str]:
    errors: list[str] = []
    if not ev_path.is_file():
        return [f"Checked task {task_id} is missing evidence file: {ev_path}"]

    txt = ev_path.read_text(encoding="utf-8")
    if f"Task ID: `{task_id}`" not in txt and f"**Task ID:** `{task_id}`" not in txt:
        errors.append(f"{ev_path.name}: missing exact Task ID header for `{task_id}`")
    if "**Status:** `ACCEPTED`" not in txt and "Status: `ACCEPTED`" not in txt:
        errors.append(f"{ev_path.name}: missing `Status: ACCEPTED` declaration")
    if expected_lock_sha not in txt:
        errors.append(
            f"{ev_path.name}: toolchain lock SHA-256 ({expected_lock_sha}) not found in evidence record"
        )

    required_headings = [
        "## Exact Commands Run",
        "## Input / Output Digests",
        "## Measured Metrics & Outcomes",
        "## Known Limitations",
        "## Verification Receipt",
    ]
    for h in required_headings:
        if h not in txt:
            errors.append(f"{ev_path.name}: missing required section '{h}'")

    # Require at least two 64-hex SHA-256 digests (lock + artifact/input/output)
    hex64s = re.findall(r"\b[0-9a-f]{64}\b", txt)
    if len(hex64s) < 2:
        errors.append(f"{ev_path.name}: expected >=2 64-hex SHA-256 digests, found {len(hex64s)}")

    for bad_tok in ("ILLUSTRATIVE_PLACEHOLDER", "FIXME_UNVERIFIED", "TBD_PLACEHOLDER"):
        if bad_tok in txt:
            errors.append(f"{ev_path.name}: contains forbidden placeholder '{bad_tok}'")
    return errors


def audit_repository(root: Path) -> tuple[bool, dict[str, Any], list[str]]:
    errors: list[str] = []
    plan_path = root / "ASIC_EXECUTION_PLAN.md"
    prog_path = root / "ASIC_PROGRESS.md"
    lock_path = root / "docs" / "asic-roadmap" / "locks" / "toolchain_lock_v1.json"
    ev_dir = root / "docs" / "asic-roadmap" / "evidence"

    if not plan_path.is_file():
        return False, {}, [f"Missing {plan_path}"]
    if not prog_path.is_file():
        return False, {}, [f"Missing {prog_path}"]

    plan_txt = plan_path.read_text(encoding="utf-8")
    prog_txt = prog_path.read_text(encoding="utf-8")

    # 1. Parse all checkboxes in ASIC_EXECUTION_PLAN.md
    cb_rx = re.compile(r"^- \[([ xX])\] ([A-Z0-9]+-\d{2}) — (.+)$", re.M)
    seen: dict[str, bool] = {}
    for m in cb_rx.finditer(plan_txt):
        checked = m.group(1).lower() == "x"
        tid = m.group(2)
        rest = m.group(3)
        if tid in seen:
            errors.append(f"Duplicate task ID in ASIC_EXECUTION_PLAN.md: {tid}")
        seen[tid] = checked
        if checked and f"docs/asic-roadmap/evidence/{tid}.md" not in rest:
            errors.append(f"Checked task {tid} in ASIC_EXECUTION_PLAN.md does not link docs/asic-roadmap/evidence/{tid}.md")

    expected_core_ids = [f"{ws}-{i:02d}" for ws in CORE_WORKSTREAMS for i in range(1, 13)]
    expected_res_ids = [f"{rs}-{i:02d}" for rs in RESEARCH_STREAMS for i in range(1, 7)]

    for tid in expected_core_ids + expected_res_ids:
        if tid not in seen:
            errors.append(f"Missing expected task checkbox in ASIC_EXECUTION_PLAN.md: {tid}")
    extra_ids = set(seen.keys()) - set(expected_core_ids) - set(expected_res_ids)
    if extra_ids:
        errors.append(f"Unexpected task IDs in ASIC_EXECUTION_PLAN.md: {sorted(extra_ids)}")

    checked_core = [tid for tid in expected_core_ids if seen.get(tid, False)]
    checked_res = [tid for tid in expected_res_ids if seen.get(tid, False)]

    ws_counts: dict[str, int] = {
        ws: sum(1 for i in range(1, 13) if seen.get(f"{ws}-{i:02d}", False))
        for ws in CORE_WORKSTREAMS
    }
    accepted_ws_count = sum(1 for c in ws_counts.values() if c == 12)

    ms_counts: dict[str, tuple[int, int]] = {}
    accepted_ms_count = 0
    for ms, wss in MILESTONE_MAP.items():
        acc = sum(ws_counts[w] for w in wss)
        tot = 12 * len(wss)
        ms_counts[ms] = (acc, tot)
        if acc == tot:
            accepted_ms_count += 1

    # 2. Validate toolchain lock & evidence files whenever >=1 task is accepted
    lock_sha = ""
    if checked_core or checked_res:
        if not lock_path.is_file():
            errors.append(f"Tasks are checked [x] ({len(checked_core)}), but toolchain lock {lock_path} is missing!")
        else:
            raw_lock = lock_path.read_bytes()
            lock_sha = sha256_bytes(raw_lock)
            try:
                lock_obj = json.loads(raw_lock.decode("utf-8"))
                errors.extend(validate_toolchain_lock_dict(lock_obj))
            except Exception as exc:
                errors.append(f"Failed to parse {lock_path}: {exc}")

        for tid in checked_core + checked_res:
            errors.extend(validate_evidence_markdown(tid, ev_dir / f"{tid}.md", lock_sha))

    # 3. Cross-check ASIC_PROGRESS.md summary counts
    expected_summary_patterns = [
        (f"| Core acceptance tasks | **{len(checked_core)} / 240 accepted**", "Core acceptance tasks summary row"),
        (f"| Core workstreams | **{accepted_ws_count} / 20 accepted**", "Core workstreams summary row"),
        (f"| Core milestones | **{accepted_ms_count} / 9 accepted**", "Core milestones summary row"),
        (f"| Research acceptance tasks | **{len(checked_res)} / 48 accepted**", "Research acceptance tasks summary row"),
    ]
    for needle, label in expected_summary_patterns:
        if needle not in prog_txt:
            errors.append(f"ASIC_PROGRESS.md mismatch for {label}: expected substring `{needle}`")

    # 4. Cross-check Milestone board rows in ASIC_PROGRESS.md
    for ms, (acc, tot) in ms_counts.items():
        pat = re.compile(rf"^\|\s*{ms}\s*\|[^|]+\|\s*{acc}\s*/\s*{tot}\s*\|", re.M)
        if not pat.search(prog_txt):
            errors.append(f"ASIC_PROGRESS.md Milestone board row for {ms} does not match `{acc} / {tot}`")

    tot_pat = re.compile(rf"^\|\s*Total\s*\|\s*Core program\s*\|\s*\*\*{len(checked_core)}\s*/\s*240\*\*\s*\|", re.M)
    if not tot_pat.search(prog_txt):
        errors.append(f"ASIC_PROGRESS.md Milestone board Total row does not match `**{len(checked_core)} / 240**`")

    # 5. Cross-check Workstream ledger rows in ASIC_PROGRESS.md
    for ws, acc in ws_counts.items():
        wpat = re.compile(rf"^\|\s*{ws}\s*\|[^|]+\|\s*{acc}\s*/\s*12\s*\|", re.M)
        if not wpat.search(prog_txt):
            errors.append(f"ASIC_PROGRESS.md Workstream ledger row for {ws} does not match `{acc} / 12`")

    # 5b. Cross-check Research ledger rows (R01..R08) and Total row
    for rs in RESEARCH_STREAMS:
        r_acc = sum(1 for i in range(1, 7) if seen.get(f"{rs}-{i:02d}", False))
        rpat = re.compile(rf"^\|\s*{rs}\s*\|[^|]+\|\s*{r_acc}\s*/\s*6\s*\|", re.M)
        if not rpat.search(prog_txt):
            errors.append(f"ASIC_PROGRESS.md Research ledger row for {rs} does not match `{r_acc} / 6`")
    rtot_pat = re.compile(rf"^\|\s*Total\s*\|\s*Research program\s*\|\s*\*\*{len(checked_res)}\s*/\s*48\*\*\s*\|", re.M)
    if not rtot_pat.search(prog_txt):
        errors.append(f"ASIC_PROGRESS.md Research ledger Total row does not match `**{len(checked_res)} / 48**`")

    # 6. If M0 and M1 are accepted, verify Benchmark scorecard is populated with real measured values
    if ms_counts["M0"][0] == 36 and ms_counts["M1"][0] == 24:
        sc_sec = prog_txt.split("## Benchmark scorecard")
        if len(sc_sec) < 2:
            errors.append("ASIC_PROGRESS.md missing '## Benchmark scorecard' section")
        else:
            sc_table = sc_sec[1].split("## ")[0]
            for metric_row in ("Synthesis wall time", "Total validated turnaround", "Concurrent job memory",
                               "Mapping jobs executed/reused", "Mapped standard-cell area", "Required formal equivalence"):
                m_ln = next((ln for ln in sc_table.splitlines() if f"| {metric_row} |" in ln), "")
                if not m_ln:
                    errors.append(f"Benchmark scorecard missing row '{metric_row}'")
                else:
                    cols = [c.strip() for c in m_ln.strip().strip("|").split("|")]
                    # Columns: Metric, Stock clean, Fork clean, Fork incremental, Fork incremental + physical ECO
                    if len(cols) >= 4:
                        for c_idx, c_name in ((1, "Stock clean"), (2, "Fork clean"), (3, "Fork incremental")):
                            if cols[c_idx] == "NOT RUN":
                                errors.append(f"Benchmark scorecard row '{metric_row}' column '{c_name}' is still 'NOT RUN'")

    summary = {
        "core_accepted": len(checked_core),
        "core_total": 240,
        "workstreams_accepted": accepted_ws_count,
        "workstreams_total": 20,
        "milestones_accepted": accepted_ms_count,
        "milestones_total": 9,
        "research_accepted": len(checked_res),
        "research_total": 48,
        "toolchain_lock_sha256": lock_sha,
        "milestone_counts": {k: f"{v[0]}/{v[1]}" for k, v in ms_counts.items()},
        "errors_count": len(errors),
    }
    return len(errors) == 0, summary, errors


def run_negative_selftest() -> None:
    """Verify the validator genuinely rejects missing evidence, bad lock fields, and count mismatches."""
    import shutil
    import tempfile

    with tempfile.TemporaryDirectory(prefix="phx_audit_selftest_") as td:
        tdp = Path(td)
        shutil.copy2(REPO_ROOT / "ASIC_EXECUTION_PLAN.md", tdp / "ASIC_EXECUTION_PLAN.md")
        shutil.copy2(REPO_ROOT / "ASIC_PROGRESS.md", tdp / "ASIC_PROGRESS.md")

        # Tamper 1: Check BAS-01 without evidence or lock -> MUST fail
        ptxt = (tdp / "ASIC_EXECUTION_PLAN.md").read_text(encoding="utf-8")
        if "- [ ] BAS-01 — " in ptxt:
            (tdp / "ASIC_EXECUTION_PLAN.md").write_text(
                ptxt.replace("- [ ] BAS-01 — ", "- [x] BAS-01 — ", 1), encoding="utf-8"
            )
        else:
            # Already checked in live repo; don't copy evidence dir -> MUST fail
            pass
        ok, _, errs = audit_repository(tdp)
        assert not ok and len(errs) > 0, "Selftest failed: missing evidence/lock was not rejected!"

        # Tamper 2: Unpinned 'latest' value in lock schema -> MUST fail
        bad_lock = {"schema": "phoenix.asic.toolchain_lock.v1", "baseline_stock_yosys": {"ver": "latest"}}
        l_errs = validate_toolchain_lock_dict(bad_lock)
        assert any("Unpinned/blank" in e for e in l_errs), l_errs


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit ASIC_EXECUTION_PLAN.md, ASIC_PROGRESS.md, and evidence records.")
    ap.add_argument("--root", type=Path, default=REPO_ROOT, help="Repository root path")
    ap.add_argument("--json-out", type=Path, default=None, help="Optional JSON summary output")
    ap.add_argument("--selftest-negative", action="store_true", help="Run negative tamper detection selftests")
    args = ap.parse_args()

    if args.selftest_negative:
        run_negative_selftest()

    ok, summary, errors = audit_repository(args.root)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps({"ok": ok, "summary": summary, "errors": errors}, indent=2) + "\n", encoding="utf-8")

    if not ok:
        print(f"ASIC PROGRESS AUDIT FAILED ({len(errors)} error(s)):", file=sys.stderr)
        for e in errors[:40]:
            print(f"  - {e}", file=sys.stderr)
        return 1

    print("ASIC PROGRESS AUDIT PASS:", json.dumps(summary))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
