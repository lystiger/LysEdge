# VERDICT.md — LysEdge Independent Verification (TEST Round 5)

**Verdict: PASS / APPROVE**

**Reviewed HEAD:** `cfd1bf0fb0c647fc7756da3d3c562a6fe6f53382`  
**Branch:** `feat/lysedge-v1`  
**Firmware SHA:** `9f3c67ad9cdc6d4d0941a623974701d766b3413b`  
**Firmware version:** `9f3c67ad9cdc`  
**Review date:** 2026-11-24

Both remaining Round 4 conditions are closed. Independent canonical-hash probes passed, and the complete dashboard suite executed successfully, including its live IPv4 loopback HTTP test. The unmodified external holdout returned exit 0, `overall_pass: true`, and `errors: []`.

**Closure table**

| Item | Round 5 disposition | Verification basis |
|---|---|---|
| **R2-01 — NVS calibration** | **CLOSED under ADR-008** | Round 3 binary verification carried forward unchanged; fresh safety holdout passed. Approved one-time calibration refresh remains disclosed. |
| **R2-02 — Live/archive isolation** | **CLOSED** | Round 3/4 independent verification retained; fresh dashboard suite passed isolation and provenance scenarios. |
| **AC-10 — Contemporaneous radio evidence** | **CLOSED under ADR-005** | Unchanged Round 3 verification of continuous monitoring and contemporaneous beacon; fresh radio holdout passed. |
| **R3-01 — Duplicate live provenance/freshness** | **CLOSED** | Round 4 independent probes retained; fresh suite and Round 5 probes confirmed duplicate promotion and preserved live provenance. |
| **R4-01 — Canonical full-record hash parity** | **CLOSED** | Fresh independent probes passed both ingestion orders, reordered/whitespace-varied JSON, and post-parse mutation safety. |
| **G3-01 — Complete independent dashboard execution** | **CLOSED** | Six tests passed, exit 0, zero skips and zero errors, including live `127.0.0.1` HTTP execution. |

**Git scope and continuity**

Executed HEAD, branch, status, Round 4 diff, and firmware comparison commands. HEAD and branch matched the target. Initial and final `git status --short` output was empty.

The complete change scope from Round 4 HEAD `23b180439de8f8cf16de9bfd09002b6237aef8e7` was:

```text
 EVIDENCE.md                       |  6 +++---
 dashboard/db.py                   | 12 ++++++++++--
 dashboard/tests/test_dashboard.py | 18 ++++++++++++++++++
 evidence/pytest_dashboard.txt     |  2 +-
 4 files changed, 32 insertions(+), 6 deletions(-)
```

Only the four authorized files changed. Firmware, build scripts, raw measurements, radio/NVS evidence, UI artifacts, and rollback documentation are unchanged.

```bash
git -C /home/lystiger/Projects/products/LysEdge \
  diff 9f3c67ad9cdc6d4d0941a623974701d766b3413b HEAD \
  -- firmware scripts/build.sh
```

Output was empty.

Product and LysStack documents were independently byte-compared:

| Document | Result | SHA-256 |
|---|---|---|
| `SPEC.md` | BYTE-IDENTICAL | `1620c70367d41f923ba6db4069c97e2b4aa43f94ebcf8d4e930360d5577316ab` |
| `EVIDENCE.md` | BYTE-IDENTICAL | `b98a350b52928eab71873b0bc9c0e0a5b00e63004d10371f472f15176b38f312` |

No product, holdout, backup, or LysStack file was modified by this review. Probe scripts, SQLite databases, and pytest cache were confined to `/tmp/lysedge_codex_r5`; Python bytecode generation was disabled.

**R4-01 independent verification**

Read the exact implementation diff. At `dashboard/db.py:42`, `_canonical_frame_sha256()` hashes the complete logical record using sorted, compact JSON, excluding internal top-level underscore-prefixed keys. Parsing uses that function at line 90; ingestion recomputes it at line 187, avoiding reliance on stale `_frame_sha256`.

Executed:

```bash
PYTHONDONTWRITEBYTECODE=1 \
  python3 /tmp/lysedge_codex_r5/independent_probes.py
```

Result: **exit 0 — `ALL INDEPENDENT R4-01 PROBES PASS`**.

The independent encoder reversed top-level and nested dictionary key order, inserted extra JSON whitespace, and calculated CRC-32 over the resulting wire bytes.

| Probe | Observed result |
|---|---|
| Direct dictionary import at 100 → parsed-wire live ingestion at 102 | Second ingestion returned `accepted=False, duplicate=True`; `accepted_frames=1`, `seq_gaps=0`, stored frame source `live`, `received_at=102`, `last_live_at=102`; state at 103 was `ONLINE` with live telemetry. |
| Parsed-wire live ingestion at 100 → direct dictionary import at 102 | Deduplicated with `accepted=False, duplicate=True`; one accepted frame, zero gaps; source remained `live`, and reception/freshness timestamps remained 100. |
| Mutation after parsing | Changing `rec["data"]["temp_c"]` while retaining its stale `_frame_sha256` produced a distinct stored canonical hash and an accepted distinct record. Both stored hashes matched independently calculated expectations. |

The mutation probe intentionally reused the sequence number with changed content; its reported sequence gap does not affect the hash-safety result.

Results are retained in `/tmp/lysedge_codex_r5/independent_probe_results.json`.

**G3-01 complete dashboard execution**

Executed the requested command:

```bash
PYTHONDONTWRITEBYTECODE=1 TMPDIR=/tmp/lysedge_codex_r5 \
  /home/lystiger/.venv/bin/pytest \
  /home/lystiger/Projects/products/LysEdge/dashboard/tests \
  -v -o cache_dir=/tmp/lysedge_codex_r5/pytest_cache
```

| Test | Result |
|---|---|
| `test_crc_and_fault_corpus` | PASS |
| `test_malformed_types_unterminated_and_gap_integrity` | PASS |
| `test_uint32_seq_wrap_and_live_archive_isolation` | PASS |
| `test_duplicate_live_promotion_and_legacy_schema_migration` | PASS |
| `test_idempotent_reimport_security_and_413` | PASS |
| `test_frontend_xss_escaping` | PASS |

Observed summary: **`6 passed in 0.05s`**, **exit 0**, **zero skips**, **zero errors**.

The HTTP test at `dashboard/tests/test_dashboard.py:334` created and served an actual `IPv4LoopbackHTTPServer`, asserting `127.0.0.1` and `AF_INET`. It reached and passed assertions for repeated import deduplication, malformed typed import handling, archive remaining offline, forged Host/Origin returning 403, wrong Content-Type returning 415, oversized Content-Length above 16 MiB returning 413, OPTIONS returning 405, and absence of CORS headers on the checked responses.

`evidence/pytest_dashboard.txt` and `EVIDENCE.md` agree with the independent **6/6 pass** outcome and test names. The retained run’s duration differs; this is not an outcome discrepancy.

**Unmodified external holdout**

Executed:

```bash
PYTHONDONTWRITEBYTECODE=1 \
  python3 /home/lystiger/Work/holdouts/lysedge/verify_all.py
```

Result: **exit 0**, **`overall_pass: true`**, **`errors: []`**.

All 14 check groups passed: negative controls, backup integrity, static safety/reproducibility, JSONL framing/CRC, hardware/PSRAM, CoreMark, bandwidth, allocation/fragmentation, GEMM, RTOS, radio, sustained operation, CNN oracle, and Transformer oracle. The five raw files contained **316 validated frames**.

**Complete acceptance traceability**

“Carried forward” identifies unchanged independent Round 3/4 verification documented in the prior verdict. Fresh Round 5 holdout execution rechecks retained artifacts; it does not constitute fresh physical hardware measurement. No firmware rebuild, destructive rollback, physical USB fault cycle, or browser render was performed in Round 5.

| AC | Status | Exact verification basis |
|---|---|---|
| **AC-01** | **PASS — ADR-007** | Round 3 backup size, modes, hashes, metadata, and five matching slices carried forward. Fresh Round 5 backup holdout passed with SHA-256 `971f83537c45d7fdd34eb9b05d388171f4647ff19a1075595246a933bfc05bd1`. |
| **AC-02** | **PASS — ADR-008** | Round 3 NVS/eFuse binary and safeguard verification carried forward unchanged. Fresh static-safety/negative-control holdout passed. Approved calibration-refresh boundary applies. |
| **AC-03** | **PASS** | Round 3 build/boot verification retained. Fresh firmware/build-script comparison was empty; reproducibility holdout passed. |
| **AC-04** | **PASS** | Unchanged hardware/PSRAM evidence and Round 3 verification retained; fresh hardware/PSRAM holdout passed, covering 7,864,320 unique external bytes with zero errors/leak. |
| **AC-05** | **PASS** | Round 3 timing/CRC verification retained; fresh CoreMark holdout passed, reporting 579.865/933.483 iterations/s for one/two cores. |
| **AC-06** | **PASS** | Round 3 raw-statistics verification retained; fresh bandwidth holdout passed all 12 rows. |
| **AC-07** | **PASS** | Unchanged allocation/fragmentation evidence retained; fresh allocation/fragmentation holdout passed. |
| **AC-08** | **PASS** | Round 3 matrix/CRC verification retained; fresh GEMM holdout passed all nine rows. |
| **AC-09** | **PASS** | Unchanged 500 Hz idle/loaded RTOS records and prior verification retained; fresh RTOS holdout passed. |
| **AC-10** | **PASS — ADR-005** | Round 3 verification of 85 continuous monitor samples, zero disruptions, and contemporaneous SoftAP beacon retained. Fresh radio holdout passed. OTA throughput remains explicitly outside measured scope. |
| **AC-11** | **PASS** | Prior sustained-run verification retained: 120.043 s device, 121.25 s host, zero PSRAM errors/watchdog resets. Fresh sustained holdout passed. |
| **AC-12** | **PASS — ADR-007** | Fresh CNN oracle holdout passed: direct kernels/TFLM parity; ESP-DL zero LSB against its power-of-two reference and three LSB against TFLM, within the approved four-LSB bound. Prior hardware execution retained. |
| **AC-13** | **PASS** | Prior ten-vector, zero-variance fixture, and per-stage verification retained; fresh Transformer oracle holdout passed. |
| **AC-14** | **PASS** | Fresh holdout validated all 316 raw frames; fresh dashboard CRC/fault and malformed-input tests passed. Prior metadata verification retained. |
| **AC-15** | **PASS** | Fresh full dashboard suite, live HTTP/security execution, and independent canonical-hash probes passed. Round 3 physical USB/socket evidence and Round 4 WAL/provenance verification retained. |
| **AC-16** | **PASS — carried forward** | UI source, screenshots, and report unchanged. Round 3 visual, contrast, and 375/1440px layout verification retained. Fresh XSS source assertions passed. |
| **AC-17** | **PASS — carried forward** | Build/rollback documentation and scripts unchanged; prior verification retained. Fresh static-safety holdout passed. |
| **AC-18** | **PASS** | Deliverables identified in the approved specification and prior review remain present; this independent Round 5 verdict closes the remaining approval conditions. |

**Approved boundaries**

- **ADR-005:** Host-to-device OTA Wi-Fi/BLE throughput remains explicitly `UNPROVEN` under the approved non-disruption boundary. Loopback and local-stack measurements are not represented as OTA measurements.
- **ADR-007:** Immutable backup hashes, slices, and audit metadata satisfy the approved historical-evidence boundary without destructive stdout recapture. ESP-DL must meet both its exact power-of-two reference and the approved cross-quantization tolerance.
- **ADR-008:** The disclosed one-time ESP-IDF RF calibration refresh is accepted; preserved namespaces, `cal_mac`, `cal_version`, protected flash sectors, and matching post-flash/post-runtime NVS remain required.

These are resolved acceptance boundaries, not unresolved caveats.

**All AC-01 through AC-18 are satisfied within the approved specification. Zero blocking defects and zero unresolved caveats remain. PASS / APPROVE.**