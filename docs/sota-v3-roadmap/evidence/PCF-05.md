# Evidence Receipt: `PCF-05` (Y16 / M24)

- Status: ACCEPTED
- Lock SHA-256: `b08eb8c0e81fbc27d2bc8edf5cd5785e95310715a8ce98db032b0d3bbed419c4`
- Binary SHA-256 (`build/yosys`): `7291f71bd32abe14eea459e72b311eb08ad295aa4386380702028c0ed6aa0e77`
- Primary Deliverable SHA-256 (`passes/phoenix/phoenix_proof_cert.cc`): `9ffe0c2b3dc2fff27dcdb91d492e9b5a1fa6f651200b101cd7729733bfad8e39`
- Summary JSON SHA-256 (`sota_v3_8wave_benchmark_summary.json`): `28bf584946df1c31d5b75d744ef1560b00eec0b0f89da3a60a411ccccd84530e`
- Wave Title: Proof-Carrying Compilation (LRAT + PAC) & LibreLane mock55..mock3 Signoff
- Regression Tests: T62, T63

## Measured Telemetry (`Y16`)

```json
{
  "proof_bundle": {
    "schema": "phoenix.proof_bundle.v1",
    "lrat_ok": true,
    "lrat_steps": 2,
    "lrat_sha256": "fffdacaef05edd594e0ab202a0ed3ee2e718bfa28fb92a226c5f0635d8e342e7",
    "pac_ok": true,
    "pac_identities": 64,
    "pac_sha256": "c59f689f1740f6f2080bbe73794a8d26128d698de602f3e2b88aac6d3df5442d",
    "negative_lrat_rejected": true,
    "negative_pac_rejected": true,
    "chain_sha256": "5aa94865b6855dceb8d5e232cc9f2251a4cfa85bb3972c36a2cd653b28660379"
  },
  "sibling_prod_ips": {
    "b11_upf_soc": {
      "ok": true,
      "ops": 90,
      "ffs": 0,
      "input_sha256": "9f4addee6a7e622934ef50fb8d902edc70aa5e97687831581e7cfe87bbff43be"
    },
    "b12_quad_rv32imc_soc": {
      "ok": true,
      "ops": 11978,
      "ffs": 12,
      "input_sha256": "5ead08e466d66dea08ad9976fcd27cfcafce4029add2e091e359551ff976065f"
    },
    "ate_axi_write_dma": {
      "ok": true,
      "ops": 352,
      "ffs": 12,
      "input_sha256": "4e68b6f22b9ca381ba9cdb23d104990ac68cfc1d071764b08996def084be85f7"
    },
    "pcie_lcrc32_calc": {
      "ok": true,
      "ops": 5565,
      "ffs": 0,
      "input_sha256": "bd29efece6794efdf071e8b4cb6f11e83de0b933d3632b548df96c023ea72091"
    },
    "ddr5_request_queue": {
      "ok": true,
      "ops": 55,
      "ffs": 3,
      "input_sha256": "6d12b2e05dcc04403f44b7fd0ac751fce3e281139f0bb1188b68243386a252d3"
    }
  },
  "sibling_ips_passed": 5,
  "sibling_ips_total": 5
}
```
