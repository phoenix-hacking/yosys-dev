# Phoenix Yosys-Dev Operator Runbook (`REL-10`)

Supported binary: `build/yosys` (C++20, `read_slang` + vendored `abc` + 34 Phoenix passes).

## 1. Quick verification & stock fallback

```bash
# Verify binary identity and all 34 Phoenix passes + read_slang
./build/yosys -V
bash tests/phoenix/run_phoenix_tests.sh
python3 -B tools/audit_asic_progress.py --selftest-negative
```

- **Stock-compatible clean fallback:** invoke `Phoenix.YosysSynthesis` with `PHOENIX_SYNTH_MODE="stock_clean"` or pass `-disable_cache` to `phoenix_hier_synth`. Disabled mode performs `0` cache filesystem inspections.
- **Wrong-binary protection:** pin `PHOENIX_YOSYS_EXPECTED_SHA256` from `docs/asic-roadmap/locks/toolchain_lock_v1.json`; mismatch aborts before synthesis.

## 2. Cache maintenance, diagnostics & corruption repair

```bash
# Audit cache integrity (read-only)
./build/yosys -q -p "phoenix_cas_audit -cache_dir /path/to/cache -report_json /tmp/cas_audit.json"

# Evict corrupted entries safely and allow clean recomputation on next run
./build/yosys -q -p "phoenix_cas_audit -cache_dir /path/to/cache -evict_bad -report_json /tmp/cas_repair.json"

# Verify release lock and schema/binary compatibility gate
./build/yosys -q -p "phoenix_rel_gate -selftest -lock_json docs/asic-roadmap/locks/toolchain_lock_v1.json -cache_dir /tmp/rel_cache -report_json /tmp/rel_gate.json"
```

Common invalidation codes:
- `INVALIDATE_MAPPED_NETLIST_CHANGED`, `INVALIDATE_AUTHORITATIVE_SDC_CHANGED`, `INVALIDATE_LIBERTY_CHANGED`: stale `.odb`/`.spef` state rejected; run clean downstream PnR or bounded ECO.
- `FALLBACK_PHOENIX_PASS_UNAVAILABLE_ON_SELECTED_BINARY`: requested fork incremental mode on stock binary; fell back to `stock_clean`.
- `UNSUPPORTED_ECO_SCOPE` / `FALLBACK_FULL_REBUILD`: ECO edits touched top-level ports, clocks, sequential elements, macros, or power domains.

## 3. Bounded physical ECO (`M7`)

Invoke `phoenix_phys_eco` to emit a `yosys-asic-change-v1` manifest, then pass it to `integrations/openlane/phoenix_librelane_plugin.py:apply_validated_openroad_physical_eco(...)`.
Any precondition mismatch, legalization error, timing failure, TrDRC/KLayout violation, or Yosys SAT failure rolls back deterministically leaving `accepted_a.odb` byte-identical.

## 4. Security & cache ownership (`REL-06`)

- Keep `PHOENIX_CACHE_DIR` outside disposable LibreLane run directories (`OLN-11`).
- Only mount trusted local cache directories owned by the build user; content digests verify integrity, not authenticity of untrusted remote writers.
- Never commit build outputs (`build/`), caches, or proprietary RTL/PDK files to git.
