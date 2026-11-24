(function () {
  "use strict";

  const el = (id) => document.getElementById(id);

  const ALLOWED_BADGE_CLASSES = new Set(["measured", "estimated", "theoretical", "unproven"]);

  function escHtml(val) {
    return String(val === null || val === undefined ? "" : val)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function fmt(v, digits = 2, suffix = "") {
    if (v === null || v === undefined || Number.isNaN(Number(v))) return "—";
    return Number(v).toFixed(digits) + suffix;
  }

  function badgeHtml(cls) {
    const raw = String(cls || "unproven").toLowerCase();
    const safeCls = ALLOWED_BADGE_CLASSES.has(raw) ? raw : "unproven";
    return `<span class="badge badge-${safeCls}">${escHtml(safeCls.toUpperCase())}</span>`;
  }

  function setBar(barId, valId, pct) {
    const bar = el(barId);
    const val = el(valId);
    const track = bar ? bar.parentElement : null;
    if (pct === null || pct === undefined || Number.isNaN(Number(pct))) {
      if (bar) bar.style.width = "0%";
      if (val) val.textContent = "—";
      if (track) track.setAttribute("aria-valuenow", "0");
      return;
    }
    const clamped = Math.max(0, Math.min(100, Math.round(Number(pct))));
    if (bar) bar.style.width = clamped + "%";
    if (val) val.textContent = clamped + "%";
    if (track) track.setAttribute("aria-valuenow", String(clamped));
  }

  function renderBezel(state) {
    const status = state.live_status || "OFFLINE";
    const tsrc = state.telemetry_source || "none";
    const statusLabel =
      status === "ONLINE" ? "ONLINE" :
      status === "STALE" ? "STALE" :
      (tsrc === "archive" ? "OFFLINE · ARCHIVE" : "OFFLINE");
    el("live-status-text").textContent = statusLabel;
    const led = el("live-led");
    led.className = "status-led " + (
      status === "ONLINE" ? "led-online" : status === "STALE" ? "led-stale" : "led-offline"
    );
    led.setAttribute("aria-label", "Telemetry status: " + statusLabel.toLowerCase());

    const t = state.telemetry;
    if (!t) {
      setBar("bar-core0", "val-core0", null);
      setBar("bar-core1", "val-core1", null);
      setBar("bar-psram", "val-psram", null);
      setBar("bar-flash", "val-flash", null);
      el("kpi-inference").textContent = "—";
      el("kpi-temp").textContent = "—";
      el("kpi-wifi").textContent = "—";
      return;
    }

    setBar("bar-core0", "val-core0", t.core0_pct);
    setBar("bar-core1", "val-core1", t.core1_pct);
    const psramPct = t.psram_total_bytes > 0 ? (t.psram_used_bytes / t.psram_total_bytes) * 100 : null;
    const flashPct = t.flash_total_bytes > 0 ? (t.flash_used_bytes / t.flash_total_bytes) * 100 : null;
    setBar("bar-psram", "val-psram", psramPct);
    setBar("bar-flash", "val-flash", flashPct);

    el("kpi-inference").textContent = (t.last_inference_ms !== null && t.last_inference_ms !== undefined)
      ? fmt(t.last_inference_ms, 2, " ms") : "—";
    el("kpi-temp").textContent = (t.temp_c !== null && t.temp_c > -100) ? fmt(t.temp_c, 1, "°C") : "—";
    el("kpi-wifi").textContent = t.wifi_state || "—";
  }

  function renderHardware(state) {
    const hw = state.hw_info;
    const d = state.diagnostics || {};
    const srcTag = state.telemetry_source ? String(state.telemetry_source).toUpperCase() : "NONE";
    el("diag-summary").textContent =
      `SRC ${srcTag} · FRAMES ${d.accepted_total || 0} · GAPS ${d.seq_gap_total || 0} · CRC ERR ${d.crc_error_total || 0}`;
    if (hw) {
      el("hw-soc").textContent = `${hw.chip_model} v${hw.revision_major}.${hw.revision_minor} · ${hw.cores}C @ ${hw.cpu_freq_mhz} MHz`;
      el("hw-flash").textContent = `${(hw.flash.size_bytes / (1024 * 1024)).toFixed(0)} MB ${hw.flash.mode} ${hw.flash.freq_mhz} MHz (${hw.flash.jedec_id})`;
      el("hw-psram").textContent = `${(hw.psram.size_bytes / (1024 * 1024)).toFixed(0)} MB ${hw.psram.mode} ${hw.psram.speed_mhz} MHz`;
      el("hw-idf").textContent = `${hw.firmware.idf_version} · ${hw.firmware.version || "?"} · ${hw.firmware.opt_flags}`;
      el("hw-safety").textContent = `GPIO ${hw.safety.forbidden_gpios} FORBIDDEN · ${hw.safety.efuse_writes} EFUSE WRITES`;
    }
    if (state.psram_test) {
      const pt = state.psram_test;
      el("hw-psram-test").textContent = pt.passed
        ? `PASS (${(pt.total_unique_bytes_tested / (1024 * 1024)).toFixed(1)} MB, 0 ERR)`
        : `FAIL (${pt.errors ? pt.errors.total : "?"} ERR)`;
    }
  }

  function extractBenchRow(item) {
    const d = item.data || {};
    const cls = item.classification || "unproven";
    const suite = d.suite || "";
    if (!suite) return null;

    if (suite === "coremark") {
      return {
        suite: "CoreMark",
        scope: `${d.mode} (${d.common_wall_s}s, CRC ${d.all_crc_valid ? "OK" : "FAIL"})`,
        p50: fmt(d.coremark_per_sec, 2, " it/s"),
        p95: "—", p99: "—",
        minmax: `${d.total_iterations} iters`,
        stddev: "—",
        n: String(d.num_cores),
        cls,
      };
    }
    if (suite === "mem_bandwidth") {
      const st = d.op === "copy" ? d.payload_mb_s : d.read_mb_s;
      const scope = d.op === "copy"
        ? `${d.label} (payload; bus p50=${fmt(d.bus_traffic_mb_s && d.bus_traffic_mb_s.p50, 1)} MB/s)`
        : `${d.region} read (write_sync p50=${fmt(d.write_sync_mb_s && d.write_sync_mb_s.p50, 1)} MB/s)`;
      return {
        suite: "Memory BW",
        scope,
        p50: fmt(st && st.p50, 2, " MB/s"),
        p95: fmt(st && st.p95, 2),
        p99: fmt(st && st.p99, 2),
        minmax: st ? `${fmt(st.min, 1)} / ${fmt(st.max, 1)}` : "—",
        stddev: fmt(st && st.stddev, 2),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "alloc_latency") {
      const st = d.malloc_us;
      return {
        suite: "Allocator",
        scope: `${d.region} ${d.block_bytes}B (leak=${d.leak_bytes}B)`,
        p50: fmt(st && st.p50, 2, " us"),
        p95: fmt(st && st.p95, 2),
        p99: fmt(st && st.p99, 2),
        minmax: st ? `${fmt(st.min, 1)} / ${fmt(st.max, 1)}` : "—",
        stddev: fmt(st && st.stddev, 2),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "alloc_fragmentation") {
      return {
        suite: "Fragmentation",
        scope: `${d.region} ${d.block_bytes}B x${d.allocated_blocks} (leak=${d.leak_bytes}B)`,
        p50: fmt(d.largest_to_free_ratio_fragmented, 3, " ratio"),
        p95: "—", p99: "—",
        minmax: `${(d.largest_fragmented / 1024).toFixed(0)}K / ${(d.free_fragmented / 1024).toFixed(0)}K`,
        stddev: "—", n: String(d.allocated_blocks), cls,
      };
    }
    if (suite === "gemm") {
      const st = d.opt_us;
      return {
        suite: `GEMM ${String(d.dtype || "").toUpperCase()}`,
        scope: `${d.dim}x${d.dim} ${d.placement} (${fmt(d.speedup_p50, 2, "x")} vs scalar)`,
        p50: fmt(st && st.p50, 1, " us"),
        p95: fmt(st && st.p95, 1),
        p99: fmt(st && st.p99, 1),
        minmax: st ? `${fmt(st.min, 0)} / ${fmt(st.max, 0)}` : "—",
        stddev: fmt(st && st.stddev, 1),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "rtos_latency") {
      const st = d.latency_us;
      const hz = d.alarm_hz ? `${d.alarm_hz}Hz` : "500Hz";
      return {
        suite: "FreeRTOS ISR",
        scope: `${d.mode} (${hz}, C1=${fmt(d.core1_busy_pct, 1)}%)`,
        p50: fmt(st && st.p50, 2, " us"),
        p95: fmt(st && st.p95, 2),
        p99: fmt(st && st.p99, 2),
        minmax: st ? `${fmt(st.min, 2)} / ${fmt(st.max, 2)}` : "—",
        stddev: fmt(st && st.stddev, 2),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "wifi_lwip_loopback") {
      const st = d.throughput_mbps;
      return {
        suite: "Wi-Fi lwIP",
        scope: `${d.protocol} ${d.scope} (${d.burst_bytes}B)`,
        p50: fmt(st && st.p50, 2, " Mbps"),
        p95: fmt(st && st.p95, 2),
        p99: fmt(st && st.p99, 2),
        minmax: st ? `${fmt(st.min, 1)} / ${fmt(st.max, 1)}` : "—",
        stddev: fmt(st && st.stddev, 2),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "wifi_sta_scan") {
      const st = d.scan_latency_ms;
      return {
        suite: "Wi-Fi STA Scan",
        scope: `active scan (${fmt(d.mean_aps_found, 1)} APs, max ${d.strongest_rssi_dbm} dBm)`,
        p50: fmt(st && st.p50, 1, " ms"),
        p95: fmt(st && st.p95, 1),
        p99: fmt(st && st.p99, 1),
        minmax: st ? `${fmt(st.min, 1)} / ${fmt(st.max, 1)}` : "—",
        stddev: fmt(st && st.stddev, 1),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "ble_nimble") {
      const st = d.adv_start_us;
      return {
        suite: "BLE NimBLE",
        scope: `${d.scope} (init ${fmt(d.init_sync_ms, 1)} ms)`,
        p50: fmt(st && st.p50, 1, " us"),
        p95: fmt(st && st.p95, 1),
        p99: fmt(st && st.p99, 1),
        minmax: st ? `${fmt(st.min, 1)} / ${fmt(st.max, 1)}` : "—",
        stddev: fmt(st && st.stddev, 1),
        n: st ? String(st.n) : "0",
        cls,
      };
    }
    if (suite === "sustained") {
      return {
        suite: "Sustained",
        scope: `${fmt(d.measured_elapsed_s, 1)}s · peak ${fmt(d.temp_peak_c, 1)}°C · drift ${fmt(d.throughput_drift_pct, 2)}% · err=${d.psram_errors}`,
        p50: fmt(d.last20s_mean_mops, 1, " MOPS"),
        p95: "—", p99: "—",
        minmax: `${fmt(d.temp_min_c, 1)} / ${fmt(d.temp_peak_c, 1)}°C`,
        stddev: "—", n: String(d.target_duration_s), cls,
      };
    }
    return {
      suite,
      scope: d.reason || d.scope || "—",
      p50: "—", p95: "—", p99: "—", minmax: "—", stddev: "—", n: "0", cls,
    };
  }

  function fmtMem(m) {
    if (!m) return "—";
    if (m.arena_used_bytes > 0 && m.arena_allocated_bytes > 0) {
      const tag = m.psram_reserved_bytes > 0 ? "P" : "S";
      return `${(m.arena_used_bytes / 1024).toFixed(1)}K / ${(m.arena_allocated_bytes / 1024).toFixed(0)}K ${tag}`;
    }
    const s = m.sram_alloc_bytes || 0;
    const p = m.psram_alloc_bytes || 0;
    if (s > 0 && p > 0) return `${(s / 1024).toFixed(1)}K S / ${(p / 1024).toFixed(1)}K P`;
    if (p > 0) return `${(p / 1024).toFixed(1)} KB P`;
    if (s > 0) return `${(s / 1024).toFixed(1)} KB S`;
    return "0.0 KB";
  }

  function fmtOracle(d) {
    if (d.verified === true && d.vectors_checked) {
      return `0 LSB (${d.vectors_checked}v)`;
    }
    if (d.scalar_vs_simd_mismatches === 0 && d.num_vectors) {
      return `0 LSB (${d.num_vectors}v)`;
    }
    if (d.class_16_correct !== undefined && d.num_vectors) {
      if (d.framework === "esp_dl_v3") {
        return `${d.class_16_correct}/16 cls (symm)`;
      }
      return `${d.class_16_correct}/16 cls (${d.num_vectors}v)`;
    }
    return "—";
  }

  function renderTables(state) {
    const results = state.results || [];
    const benchRows = [];
    const tinyRows = [];

    for (const r of results) {
      const d = r.data || {};
      if (d.model) {
        const stOpt = d.simd_us || d.latency_us || d.opt_us;
        const stRef = d.scalar_us || d.ref_us;
        const oracleText = fmtOracle(d);
        if (stRef) {
          tinyRows.push({
            name: d.model,
            variant: `${d.framework || r.profile} (scalar ref)`,
            p50: fmt(stRef.p50 / 1000, 3),
            p95: fmt(stRef.p95 / 1000, 3),
            p99: fmt(stRef.p99 / 1000, 3),
            speedup: "1.00x",
            mem: fmtMem(d.memory),
            oracle: oracleText,
            cls: r.classification,
          });
        }
        if (stOpt) {
          tinyRows.push({
            name: d.model,
            variant: `${d.framework || r.profile} (${d.variant || "optimized"})`,
            p50: fmt(stOpt.p50 / 1000, 3),
            p95: fmt(stOpt.p95 / 1000, 3),
            p99: fmt(stOpt.p99 / 1000, 3),
            speedup: d.speedup_whole_block_p50 ? fmt(d.speedup_whole_block_p50, 2, "x") : (d.speedup_p50 ? fmt(d.speedup_p50, 2, "x") : "—"),
            mem: fmtMem(d.memory),
            oracle: oracleText,
            cls: r.classification,
          });
        }
      } else {
        const br = extractBenchRow(r);
        if (br) benchRows.push(br);
      }
    }

    el("bench-count").textContent = `${benchRows.length} RECORDS`;
    el("bench-tbody").innerHTML = benchRows.length
      ? benchRows.map((b) => `<tr>
          <td>${escHtml(b.suite)}</td><td>${escHtml(b.scope)}</td><td>${escHtml(b.p50)}</td><td>${escHtml(b.p95)}</td>
          <td>${escHtml(b.p99)}</td><td>${escHtml(b.minmax)}</td><td>${escHtml(b.stddev)}</td><td>${escHtml(b.n)}</td>
          <td>${badgeHtml(b.cls)}</td></tr>`).join("")
      : `<tr><td colspan="9" class="empty-cell">No benchmark runs ingested yet.</td></tr>`;

    el("tinyml-tbody").innerHTML = tinyRows.length
      ? tinyRows.map((t) => `<tr>
          <td>${escHtml(t.name)}</td><td>${escHtml(t.variant)}</td><td>${escHtml(t.p50)}</td><td>${escHtml(t.p95)}</td>
          <td>${escHtml(t.p99)}</td><td>${escHtml(t.speedup)}</td><td>${escHtml(t.mem)}</td><td>${escHtml(t.oracle)}</td>
          <td>${badgeHtml(t.cls)}</td></tr>`).join("")
      : `<tr><td colspan="9" class="empty-cell">No TinyML results ingested yet.</td></tr>`;
  }

  let cachedRunsKey = "";
  function renderRunSelectors(runs) {
    const key = runs.map((r) => `${r.run_key}:${r.accepted_frames}:${r.complete}:${r.seq_gaps}`).join("|");
    if (key === cachedRunsKey) return;
    cachedRunsKey = key;
    const selA = el("run-a");
    const selB = el("run-b");
    const prevA = selA.value;
    const prevB = selB.value;
    const opts = runs.map((r) => {
      const tag = r.status || (r.complete ? "COMPLETE" : "INCOMPLETE");
      return `<option value="${escHtml(r.run_key)}">${escHtml(r.profile)} · ${escHtml(r.run_id)} (${escHtml(tag)})</option>`;
    }).join("");
    selA.innerHTML = opts || `<option value="">No runs</option>`;
    selB.innerHTML = opts || `<option value="">No runs</option>`;
    if (prevA && runs.some((r) => r.run_key === prevA)) selA.value = prevA;
    else if (runs.length > 0) selA.value = runs[0].run_key;
    if (prevB && runs.some((r) => r.run_key === prevB)) selB.value = prevB;
    else if (runs.length > 1) selB.value = runs[1].run_key;
    else if (runs.length > 0) selB.value = runs[0].run_key;
    updateComparison();
  }

  function extractKeyMetrics(runDetail) {
    const map = {};
    if (!runDetail) return map;
    for (const f of runDetail.frames || []) {
      const d = f.data || {};
      if (d.suite === "coremark") map[`CoreMark ${d.mode} (it/s)`] = d.coremark_per_sec;
      if (d.suite === "mem_bandwidth" && d.op === "read_write") map[`BW Read ${d.region} (MB/s)`] = d.read_mb_s && d.read_mb_s.p50;
      if (d.suite === "gemm") map[`GEMM ${d.dtype} ${d.dim} ${d.placement} opt p50 (us)`] = d.opt_us && d.opt_us.p50;
      if (d.suite === "rtos_latency") map[`RTOS ISR ${d.mode} p50 (us)`] = d.latency_us && d.latency_us.p50;
      if (d.model && (d.simd_us || d.latency_us)) {
        const st = d.simd_us || d.latency_us;
        map[`${d.model} ${d.framework || ""} p50 (us)`] = st.p50;
      }
    }
    return map;
  }

  async function updateComparison() {
    const keyA = el("run-a").value;
    const keyB = el("run-b").value;
    if (!keyA || !keyB) return;
    try {
      const [resA, resB] = await Promise.all([
        fetch(`/api/run?key=${encodeURIComponent(keyA)}`).then((r) => r.json()),
        fetch(`/api/run?key=${encodeURIComponent(keyB)}`).then((r) => r.json()),
      ]);
      const mA = extractKeyMetrics(resA);
      const mB = extractKeyMetrics(resB);
      const keys = Array.from(new Set([...Object.keys(mA), ...Object.keys(mB)])).sort();
      if (!keys.length) {
        el("compare-tbody").innerHTML = `<tr><td colspan="4" class="empty-cell">No overlapping metrics in selected runs.</td></tr>`;
        return;
      }
      el("compare-tbody").innerHTML = keys.map((k) => {
        const a = mA[k], b = mB[k];
        let delta = "—";
        if (a !== undefined && b !== undefined && a !== null && b !== null && a !== 0) {
          const pct = ((b - a) / Math.abs(a)) * 100;
          delta = `${pct >= 0 ? "+" : ""}${pct.toFixed(2)}%`;
        }
        return `<tr><td>${escHtml(k)}</td><td>${escHtml(fmt(a, 2))}</td><td>${escHtml(fmt(b, 2))}</td><td>${escHtml(delta)}</td></tr>`;
      }).join("");
    } catch (_e) {
      // ignore transient network errors
    }
  }

  async function poll() {
    try {
      const res = await fetch("/api/state", { cache: "no-store" });
      if (!res.ok) return;
      const state = await res.json();
      renderBezel(state);
      renderHardware(state);
      renderTables(state);
      renderRunSelectors(state.runs || []);
    } catch (_e) {
      el("live-status-text").textContent = "OFFLINE";
      el("live-led").className = "status-led led-offline";
    }
  }

  el("run-a").addEventListener("change", updateComparison);
  el("run-b").addEventListener("change", updateComparison);
  poll();
  setInterval(poll, 2000);
})();
