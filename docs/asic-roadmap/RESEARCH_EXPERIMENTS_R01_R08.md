# Phoenix Yosys-Dev Research Experiments (`R01–R08`)

> **Provenance:** `LITERATURE_STANDIN_PRE_SILICON` / `ESTIMATED_NOT_MEASURED` (`silicon_qualification_claimed: false`).
> **Core compiler defaults unchanged:** All 8 research passes (`34 -> 42` Phoenix passes) remain strictly opt-in; no speculative, mixed, or inconclusive experiment is promoted into default compilation.

- **Fork Anchor:** `ffd5b011164cc8ba7937c3a538b090d85baeb405` (tree `c31c3774f414ad6b5e496879e33e4fa3253f95d2`) vs Stock `435977e97008578a4532da60e70f75b5e88d076d`
- **Toolchain Lock:** [`docs/asic-roadmap/locks/toolchain_lock_v1.json`](locks/toolchain_lock_v1.json) (`4871672c91e8bc4bbcda1a131d91271e2b7c39979f805f407aa9e49658182091`)
- **Summary Bundle:** [`docs/asic-roadmap/evidence/r01_r08_research_summary.json`](evidence/r01_r08_research_summary.json) (`fdd8f6e7269d85f373846669ca6de111f8f0c3f2f4bb8d4975586dc6b1aa7e2c`)
- **Test Gate:** `tests/phoenix/run_phoenix_tests.sh` (`31/31` `T0–T30` PASS), `audit_asic_progress.py --selftest-negative` (`240/240` core, `48/48` research, `0` errors)

## Outcome Summary (`8 / 8` Experiments Concluded, `48 / 48` Tasks Accepted)

| ID | Experiment | Tasks | Honest Empirical Outcome | Production Promotion | Primary Artifact Digest |
|---|---|---:|---|---|---|
| `R01` | Persistent physically characterized implementation portfolios | `6 / 6` | `POSITIVE_BOUNDED_OPTIN` | Opt-in only (not default) | `8f46c3abd7712248…` |
| `R02` | Bounded typed equality saturation | `6 / 6` | `MIXED_BOUNDED` | No (bounded opt-in research) | `5ca5bbc347ff4551…` |
| `R03` | Learned physical candidate ranking | `6 / 6` | `MIXED_PRIORITIZATION_ONLY` | No (advisory ranking only) | `097b66fe0c9c8685…` |
| `R04` | Certified sequential retiming and resynthesis | `6 / 6` | `POSITIVE_NARROW_ENVELOPE_OPTIN` | Opt-in only (narrow single-clk envelope) | `5d2fca76b6115382…` |
| `R05` | Solver-guided local and multi-output resynthesis | `6 / 6` | `MIXED_BOUNDED` | No (skip k>4; fallback ABC) | `46f7be9cb849a79a…` |
| `R06` | Adaptive optimization action scheduling | `6 / 6` | `INCONCLUSIVE_VS_HANDTUNED` | No (inconclusive vs hand-tuned) | `dff31b9715e57e85…` |
| `R07` | Distributed content-addressed compilation | `6 / 6` | `POSITIVE_SECURITY_GATED_OPTIN` | No (requires security review) | `58ba5b744e56d8f7…` |
| `R08` | Stability-aware ECO and reusable proof composition | `6 / 6` | `POSITIVE_BOUNDED_ECO_OPTIN` | Opt-in only (separate from exact mode) | `f7787fc8caee9909…` |

## Per-Experiment Empirical Findings

### `R01` — Persistent Physically Characterized Implementation Portfolios (`POSITIVE_BOUNDED_OPTIN`)
- Evaluated cold portfolio capture on `mock28` (`154.21 ms`, retained frontier `5` Pareto entries), load/arrival/congestion re-ranking (`147.358 ms`), and held-out `mock7` cross-library isolation (`cross_lib_direct_port_rejected=True`).
- **Decision:** Opt-in only; cross-library transfer strictly requires remapping & recharacterization.

### `R02` — Bounded Typed Equality Saturation (`MIXED_BOUNDED`)
- Applied `3` width/sign-safe rewrites on `r_dsp` (`12.544 ms`), verified via Yosys `equiv_induct` (`PASS_PROVED`), rejected invalid integer-algebra counterexamples (`unsound_rewrites_rejected=True`), and verified clean early stop under tight node/iter/memory limits (`stop_reason_tight=ITER_LIMIT`).
- **Decision:** Keep as bounded opt-in research (`no` whole-chip extrapolation).

### `R03` — Learned Physical Candidate Ranking (`MIXED_PRIORITIZATION_ONLY`)
- Baseline linear ranker measured `top1_regret_ps=0.0`, triggered deterministic OOD fallback (`ood_fallback_triggered=True`), and adversarial corrupted weights authorized `0` illegal candidates.
- **Decision:** Advisory search prioritization only; unchanged formal/physical gates remain authoritative.

### `R04` — Certified Sequential Retiming and Resynthesis (`POSITIVE_NARROW_ENVELOPE_OPTIN`)
- Executed single-clock retiming on `r_seq` (`15.745 ms`), verified via `equiv_induct` (`PASS_PROVED`), emitted certificate (`1bb062bda455f752…`), and passed all negative reset/latency/clock-boundary checks (`negative_guards_passed=True`).
- **Decision:** Opt-in only inside the declared single-clock fixed-I/O-latency envelope.

### `R05` — Solver-Guided Local and Multi-Output Resynthesis (`MIXED_BOUNDED`)
- Achieved `multi_output_gate_savings=1` on `k=3` windows with warm cache hit (`warm_cache_hit=True`) and rejected stale proof on don't-care change (`dc_change_rejected_stale_proof=True`). For `k=6`, policy cleanly returned `SKIP_EXCEED_K4_FALLBACK_ABC`.
- **Decision:** No default promotion; skip `k > 4` windows and fall back to ABC.

### `R06` — Adaptive Optimization Action Scheduling (`INCONCLUSIVE_VS_HANDTUNED`)
- Verified bit-exact deterministic replay (`replay_deterministic=True`, digest `931bf477cc0ebe86…`) and intact best-known checkpoint under adversarial budget exhaustion (`checkpoint_preserved_on_adversarial=True`).
- **Decision:** **Inconclusive vs hand-tuned bounded portfolio** — NOT promoted to production.

### `R07` — Distributed Content-Addressed Compilation (`POSITIVE_SECURITY_GATED_OPTIN`)
- Local fault-injection harness passed `5/5` faults with `0` leaked temp files and rejected proprietary publish (`REJECT_CONFIDENTIALITY_POLICY`).
- **Decision:** Remains disabled for shared/remote use pending formal external security review.

### `R08` — Stability-Aware ECO and Reusable Proof Composition (`POSITIVE_BOUNDED_ECO_OPTIN`)
- Selected bounded candidate `eco_bounded_swap` under `8.0%` QoR drift cap and blocked cross-transaction composition when cutpoint assumptions changed (`stale_assumption_composition_blocked=True`).
- **Decision:** Opt-in only, kept strictly separate from exact-reproducibility compilation mode.
