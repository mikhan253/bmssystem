/* BMS Web-Dashboard
 * Daten kommen als CBOR von /api/v1/data, Kommandos gehen als JSON an
 * /api/v1/command. Keine externen Abhängigkeiten außer cbor.js.
 */
(() => {
  "use strict";

  const FAULT_NAMES = [
    "HW-Überstrom Laden", "HW-Überstrom Entladen", "HW-Kurzschluss",
    "Zelle Überspannung", "Zelle Unterspannung", "Pack Überspannung",
    "Pack Unterspannung", "Zell-Differenz", "Pack Übertemperatur",
    "Pack Untertemperatur", "Temperaturdifferenz", "Die Übertemperatur",
    "Die Untertemperatur", "HW-Übertemperatur", "HW-Untertemperatur",
    "Kommunikationsfehler", "AFE-Zustand", "Diagnosefehler",
    "Konfigurationsfehler", "Watchdog", "Chipversorgung", "Stromsensor",
    "Busspannung ungültig", "Vorlade-Timeout", "Vorlade-I²t", "SOC ungültig",
    "Balancing-Fehler", "SW-Überstrom Laden", "SW-Überstrom Entladen",
    "Externer Schutz", "Systemfehler", "Messwert ungültig"
  ];
  const WARN_NAMES = [
    "Zell-Differenz hoch", "Temperaturdifferenz hoch", "SOC niedrig",
    "SOH niedrig", "Balancing aktiv", "Strom begrenzt", "Bus nicht bereit",
    "SPI-Wiederholung", "AFE rekonfiguriert", "Daten veraltet",
    "Temperatur-Derating", "Laden gesperrt", "Entladen gesperrt"
  ];
  const AFE_STATES = [
    "DISABLED", "PROBE", "CONFIGURE", "DIAGNOSE", "READY", "RUN", "FAULT"
  ];
  const POWER_STATES = ["OFF", "PRECHARGE", "ON", "FAULT"];

  const el = (id) => document.getElementById(id);
  const refs = {
    connection: el("connection"),
    connectionText: el("connectionText"),
    allOn: el("allOn"),
    allOff: el("allOff"),
    clearAll: el("clearAll"),
    overviewHint: el("overviewHint"),
    globalFaults: el("globalFaults"),
    socRing: el("socRing"),
    totalSoc: el("totalSoc"),
    totalSoh: el("totalSoh"),
    totalSocText: el("totalSocText"),
    totalSohText: el("totalSohText"),
    totalSocBar: el("totalSocBar"),
    totalSohBar: el("totalSohBar"),
    busVoltage: el("busVoltage"),
    totalCurrent: el("totalCurrent"),
    totalPower: el("totalPower"),
    onlinePacks: el("onlinePacks"),
    packCount: el("packCount"),
    dataAge: el("dataAge"),
    packGrid: el("packGrid"),
    emptyState: el("emptyState"),
    shmName: el("shmName"),
    footerCycle: el("footerCycle"),
    toasts: el("toasts"),
    template: el("packTemplate")
  };

  const cardCache = new Map();
  const state = {
    data: null,
    etag: null,
    lastFetch: 0,
    connected: false,
    pending: false,
    inflight: null
  };

  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, Number(v)));
  const isNum = (v) => typeof v === "number" && Number.isFinite(v);
  const fmt = (v, digits = 1, fallback = "–") =>
    isNum(v) ? v.toFixed(digits) : fallback;
  const signed = (v, digits = 2) =>
    isNum(v) ? `${v >= 0 ? "+" : ""}${v.toFixed(digits)}` : "–";

  const escapeHtml = (text) =>
    String(text ?? "").replace(/[&<>"']/g, (c) => ({
      "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
    }[c]));

  /* ---------------- Connection state ---------------- */
  function setConnection(text, kind) {
    refs.connectionText.textContent = text;
    refs.connection.className = `pill ${kind}`;
  }

  function markConnected() {
    state.connected = true;
    setConnection("Verbunden", "pill-ok");
    refs.emptyState.classList.add("hidden");
  }

  function markDisconnected(message) {
    state.connected = false;
    setConnection(message || "Keine Verbindung", "pill-err");
    if (!state.data) {
      refs.emptyState.classList.remove("hidden");
    }
    for (const card of cardCache.values())
      card.root.classList.add("is-offline");
  }

  function updateAge() {
    if (!state.lastFetch) {
      refs.dataAge.textContent = "–";
      return;
    }
    const age = Math.max(0, Date.now() - state.lastFetch);
    if (age < 1000) refs.dataAge.textContent = `${age} ms`;
    else if (age < 60000) refs.dataAge.textContent = `${(age / 1000).toFixed(1)} s`;
    else refs.dataAge.textContent = `${Math.round(age / 60000)} min`;
    if (age > 5000) {
      setConnection("Daten veraltet", "pill-warn");
      for (const card of cardCache.values())
        card.root.classList.add("is-offline");
    } else if (state.connected) {
      setConnection("Verbunden", "pill-ok");
      for (const card of cardCache.values())
        card.root.classList.remove("is-offline");
    }
  }

  /* ---------------- Helpers for colors ---------------- */
  function cellStyle(voltage) {
    const v = isNum(voltage) ? voltage : 3.2;
    const n = clamp((v - 3.0) / 0.5, 0, 1);
    const hue = Math.round(n * 128); /* rot -> grün */
    return `--cell-bg: hsl(${hue} 72% 45% / .16);` +
           `--cell-border: hsl(${hue} 72% 45% / .42);`;
  }

  function socColor(soc) {
    if (!isNum(soc)) return "var(--muted)";
    if (soc <= 15) return "var(--red)";
    if (soc <= 30) return "var(--amber)";
    return "var(--green)";
  }

  function faultChips(list, cls, emptyText) {
    if (!Array.isArray(list) || list.length === 0)
      return `<span class="chip ok">${escapeHtml(emptyText)}</span>`;
    return list.map((bit) => {
      const name = FAULT_NAMES[bit] || WARN_NAMES[bit] || `Bit ${bit}`;
      return `<span class="chip ${cls}">${escapeHtml(name)}</span>`;
    }).join("");
  }

  /* ---------------- Pack cards ---------------- */
  function createPackCard(id) {
    const fragment = refs.template.content.cloneNode(true);
    const root = fragment.querySelector(".pack");
    root.dataset.pack = String(id);
    const q = (role) => root.querySelector(`[data-role="${role}"]`);
    const card = {
      root,
      name: q("name"),
      state: q("state"),
      dot: q("dot"),
      voltCurrent: q("volt-current"),
      socText: q("soc-text"),
      socBar: q("soc-bar"),
      sohText: q("soh-text"),
      sohBar: q("soh-bar"),
      voltage: q("voltage"),
      current: q("current"),
      delta: q("delta"),
      cycles: q("cycles"),
      capacity: q("capacity"),
      i2t: q("i2t"),
      chargePill: q("charge-pill"),
      dischargePill: q("discharge-pill"),
      prechargePill: q("precharge-pill"),
      mosHint: q("mos-hint"),
      limits: q("limits"),
      faults: q("faults"),
      warnings: q("warnings"),
      cells: q("cells"),
      cellSummary: q("cell-summary"),
      temps: q("temps"),
      afeDetail: q("afe-detail"),
      cellNodes: []
    };
    for (let i = 0; i < 16; i++) {
      const cell = document.createElement("div");
      cell.className = "cell";
      cell.innerHTML = `<span class="num">C${i + 1}</span><span class="val">–</span>`;
      card.cells.appendChild(cell);
      card.cellNodes.push(cell);
    }
    refs.packGrid.appendChild(root);
    cardCache.set(id, card);
    return card;
  }

  function ensureCards(packs) {
    for (const pack of packs) {
      if (!cardCache.has(pack.id)) {
        const card = createPackCard(pack.id);
        card.root.dataset.name = pack.name || `String ${pack.id}`;
      }
    }
    for (const [id, card] of cardCache) {
      if (!packs.some((p) => p.id === id)) {
        card.root.remove();
        cardCache.delete(id);
      }
    }
  }

  function updateMosPill(pill, requested, active, powerFault) {
    pill.className = "pill";
    if (powerFault) {
      pill.textContent = "gesperrt";
      pill.classList.add("pill-err");
    } else if (requested && active) {
      pill.textContent = "EIN";
      pill.classList.add("pill-ok");
    } else if (requested && !active) {
      pill.textContent = "gesperrt";
      pill.classList.add("pill-warn");
    } else {
      pill.textContent = "aus";
    }
  }

  function renderPack(pack) {
    const card = cardCache.get(pack.id);
    if (!card) return;

    const cells = Array.isArray(pack.cells) ? pack.cells : [];
    const cellSoc = Array.isArray(pack.cell_soc) ? pack.cell_soc : [];
    const validCells = cells.filter(isNum);
    const vmin = validCells.length ? Math.min(...validCells) : NaN;
    const vmax = validCells.length ? Math.max(...validCells) : NaN;
    const delta = isNum(vmin) && isNum(vmax) ? (vmax - vmin) * 1000 : NaN;
    const hasFault = !!pack.faults || pack.afe_state === 6 || pack.power_state === 3;

    card.root.classList.toggle("is-fault", hasFault);
    card.name.textContent = `Pack ${pack.id} · ${pack.name || "String"}`;
    card.state.textContent =
      `${AFE_STATES[pack.afe_state] || "?"} · ${POWER_STATES[pack.power_state] || "?"}`;
    card.state.className = `pill ${hasFault ? "pill-err" : (pack.valid ? "pill-ok" : "pill-warn")}`;

    card.dot.className = "state-dot";
    if (hasFault) card.dot.classList.add("err");
    else if (pack.warnings || !pack.valid || pack.power_state === 0) card.dot.classList.add("warn");

    card.voltCurrent.textContent =
      `${fmt(pack.voltage, 2)} V · ${signed(pack.current, 2)} A`;

    const soc = clamp(pack.soc, 0, 100);
    card.socText.textContent = `${fmt(pack.soc, 1)} %`;
    card.socBar.style.width = `${soc}%`;
    card.socBar.className = `bar-fill ${soc <= 15 ? "red" : soc <= 30 ? "amber" : "green"}`;
    const soh = clamp(pack.soh, 0, 100);
    card.sohText.textContent = `${fmt(pack.soh, 1)} %`;
    card.sohBar.style.width = `${soh}%`;
    card.sohBar.className = `bar-fill ${soh < 70 ? "amber" : "blue"}`;

    card.voltage.textContent = `${fmt(pack.voltage, 3)} V`;
    card.current.textContent = `${signed(pack.current, 2)} A`;
    card.current.style.color = pack.current > 0.2 ? "var(--green)"
      : pack.current < -0.2 ? "var(--blue)" : "inherit";
    card.delta.textContent = isNum(delta) ? `${delta.toFixed(0)} mV` : "–";
    card.cycles.textContent = fmt(pack.cycles, 2);
    card.capacity.textContent =
      `${fmt(pack.available_capacity_ah, 0)} / ${fmt(pack.total_capacity_ah, 0)} Ah`;
    card.i2t.textContent = fmt(pack.precharge_i2t, 2);
    card.limits.textContent =
      `L ${fmt(pack.available_charge, 1)} A · E ${fmt(pack.available_discharge, 1)} A`;

    const powerFault = pack.power_state === 3 || pack.afe_state === 6;
    updateMosPill(card.chargePill, !!pack.charge_req, !!(pack.mos & 2), powerFault);
    updateMosPill(card.dischargePill, !!pack.discharge_req, !!(pack.mos & 1), powerFault);
    card.prechargePill.className = "pill";
    if (pack.mos & 4) {
      card.prechargePill.textContent = "EIN";
      card.prechargePill.classList.add("pill-warn");
    } else if (pack.power_state === 1) {
      card.prechargePill.textContent = "läuft";
      card.prechargePill.classList.add("pill-warn");
    } else {
      card.prechargePill.textContent = "aus";
    }
    card.mosHint.textContent = pack.power_state === 1
      ? "Vorladung aktiv"
      : powerFault ? "Fehler: Ausgang gesperrt" : "";

    card.faults.innerHTML = faultChips(pack.fault_list, "fault",
      pack.latched ? "nur quittierbare Fehler" : "keine Fehler");
    card.warnings.innerHTML = faultChips(pack.warn_list, "warn", "keine Warnungen");

    const maxIndex = cells.indexOf(vmax);
    const minIndex = cells.indexOf(vmin);
    for (let i = 0; i < card.cellNodes.length; i++) {
      const node = card.cellNodes[i];
      const value = cells[i];
      const socValue = cellSoc[i];
      node.style.cssText = cellStyle(value);
      node.className = "cell";
      if (i === maxIndex) node.classList.add("max");
      if (i === minIndex) node.classList.add("min");
      if (pack.balancing && (pack.balancing & (1 << i))) node.classList.add("balancing");
      node.title = `C${i + 1}: ${fmt(value, 4)} V` +
        (isNum(socValue) ? ` · SOC ${fmt(socValue, 1)} %` : "");
      const val = node.querySelector(".val");
      if (val) val.textContent = fmt(value, 3);
    }
    card.cellSummary.textContent = isNum(delta)
      ? `${fmt(vmin, 3)} … ${fmt(vmax, 3)} V · Δ ${delta.toFixed(0)} mV`
      : "keine gültigen Zellen";

    const temps = Array.isArray(pack.temps) ? pack.temps : [];
    let tempsHtml = temps.map((t, i) => {
      const cls = isNum(t) ? (t > 45 ? " hot" : t < 0 ? " cold" : "") : "";
      return `<div class="temp${cls}"><span>T${i + 1}</span><strong>${fmt(t, 1)} °C</strong></div>`;
    }).join("");
    const dieCls = pack.die_temp > 80 ? " hot" : "";
    tempsHtml += `<div class="temp${dieCls}"><span>Die</span><strong>${fmt(pack.die_temp, 1)} °C</strong></div>`;
    card.temps.innerHTML = tempsHtml;

    card.afeDetail.textContent =
      `AFE ${AFE_STATES[pack.afe_state] || "?"} · SPI-Fehler ${pack.spi_errors || 0}` +
      ` · Diag ${pack.diag_result || 0} · SOC je Zelle ${fmt(cellSoc[0], 1)} %`;

    card.root.classList.toggle("is-offline", !state.connected);
  }

  /* ---------------- Global render ---------------- */
  function render(data) {
    state.data = data;
    const total = data.total || {};
    const packs = Array.isArray(data.packs) ? data.packs.filter((p) => p.id) : [];
    const validPacks = packs.filter((p) => p.valid);
    ensureCards(packs);

    const soc = clamp(total.soc, 0, 100);
    const soh = clamp(total.soh, 0, 100);
    refs.totalSoc.textContent = `${fmt(total.soc, 1)} %`;
    refs.totalSoh.textContent = `${fmt(total.soh, 1)} %`;
    refs.totalSocText.textContent = `${fmt(total.soc, 1)} %`;
    refs.totalSohText.textContent = `${fmt(total.soh, 1)} %`;
    refs.totalSocBar.style.width = `${soc}%`;
    refs.totalSohBar.style.width = `${soh}%`;
    refs.totalSocBar.className = `bar-fill ${soc <= 15 ? "red" : soc <= 30 ? "amber" : "green"}`;
    refs.totalSohBar.className = `bar-fill ${soh < 70 ? "amber" : "blue"}`;

    const circumference = 2 * Math.PI * 52;
    refs.socRing.style.strokeDasharray = String(circumference);
    refs.socRing.style.strokeDashoffset = String(circumference * (1 - soc / 100));
    refs.socRing.style.stroke = socColor(soc);

    const busOk = !!data.bus_valid;
    refs.busVoltage.textContent = busOk ? fmt(data.bus_voltage, 2) : "–";
    refs.busVoltage.style.color = busOk ? "inherit" : "var(--red)";
    refs.totalCurrent.textContent = signed(total.current, 1);
    refs.totalCurrent.style.color = total.current > 0.2 ? "var(--green)"
      : total.current < -0.2 ? "var(--blue)" : "inherit";
    refs.totalPower.textContent = fmt(total.power, 0);
    refs.totalPower.style.color = total.power > 5 ? "var(--green)"
      : total.power < -5 ? "var(--blue)" : "inherit";
    refs.onlinePacks.textContent = String(validPacks.length);
    refs.packCount.textContent = String(data.pack_count ?? packs.length);

    const faultCount = total.packs_with_faults || 0;
    const chips = [];
    chips.push(faultCount
      ? `<span class="chip fault">${faultCount} Pack(s) mit Fehlern</span>`
      : `<span class="chip ok">Keine Fehler</span>`);
    if (!busOk) chips.push(`<span class="chip warn">Busspannung ungültig</span>`);
    if (validPacks.length < packs.length)
      chips.push(`<span class="chip warn">${packs.length - validPacks.length} String(s) ohne Messwerte</span>`);
    refs.globalFaults.innerHTML = chips.join("");

    const precharging = packs.filter((p) => p.power_state === 1).length;
    refs.overviewHint.textContent =
      `${packs.length} Strings · ${validPacks.length} online` +
      (precharging ? ` · ${precharging} in Vorladung` : "");
    refs.footerCycle.textContent = `Zyklus ${data.cycle ?? "–"} · CBOR v${data.v ?? "?"}`;

    for (const pack of packs) renderPack(pack);
    for (const card of cardCache.values()) card.root.classList.remove("is-offline");
  }

  /* ---------------- Data fetching ---------------- */
  async function fetchData() {
    if (document.hidden) return;
    if (state.inflight) state.inflight.abort();
    const controller = new AbortController();
    state.inflight = controller;
    const timeout = setTimeout(() => controller.abort(), 4000);

    try {
      const headers = {};
      if (state.etag) headers["If-None-Match"] = state.etag;
      const res = await fetch("/api/v1/data", {
        cache: "no-store",
        headers,
        signal: controller.signal
      });
      clearTimeout(timeout);
      state.lastFetch = Date.now();

      if (res.status === 304) {
        markConnected();
        updateAge();
        return;
      }
      if (!res.ok) {
        let detail = `HTTP ${res.status}`;
        try {
          const err = await res.json();
          if (err && err.error) detail = err.error;
        } catch (_) { /* ignore */ }
        throw new Error(detail);
      }

      const buffer = await res.arrayBuffer();
      state.etag = res.headers.get("ETag");
      const data = CBOR.decode(buffer);
      markConnected();
      render(data);
      updateAge();
    } catch (err) {
      clearTimeout(timeout);
      if (err && err.name === "AbortError") return;
      markDisconnected(err && err.message ? err.message : "Keine Verbindung");
      updateAge();
    } finally {
      if (state.inflight === controller) state.inflight = null;
    }
  }

  /* ---------------- Commands ---------------- */
  function toast(text, kind = "ok") {
    const node = document.createElement("div");
    node.className = `toast ${kind === "ok" ? "" : kind}`;
    node.textContent = text;
    refs.toasts.appendChild(node);
    setTimeout(() => node.remove(), 4200);
  }

  function setPending(pending) {
    state.pending = pending;
    document.querySelectorAll("button[data-action], .topbar-actions .btn")
      .forEach((button) => { button.disabled = pending; });
  }

  async function sendCommand(payload, label) {
    if (state.pending) return false;
    setPending(true);
    try {
      const res = await fetch("/api/v1/command", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload)
      });
      const body = await res.json().catch(() => ({}));
      if (!res.ok) throw new Error(body.error || `HTTP ${res.status}`);
      toast(label, "ok");
      state.etag = null;
      await fetchData();
      return true;
    } catch (err) {
      toast(err.message || "Befehl fehlgeschlagen", "err");
      return false;
    } finally {
      setPending(false);
    }
  }

  function packLabel(id) {
    return id === "all" ? "alle Strings" : `String ${id}`;
  }

  function commandLabel(action, enable, pack) {
    if (action === "clear") return `Fehler gelöscht: ${packLabel(pack)}`;
    if (action === "restart") return `AFE neu gestartet: ${packLabel(pack)}`;
    return `${action === "charge" ? "Laden" : "Entladen"} ${enable ? "EIN" : "AUS"} · ${packLabel(pack)}`;
  }

  async function runCommand(action, enable, pack) {
    return sendCommand({ action, enable, pack },
      commandLabel(action, enable, pack));
  }

  refs.allOn.addEventListener("click", async () => {
    if (await runCommand("charge", true, "all"))
      await runCommand("discharge", true, "all");
  });
  refs.allOff.addEventListener("click", async () => {
    if (await runCommand("charge", false, "all"))
      await runCommand("discharge", false, "all");
  });
  refs.clearAll.addEventListener("click", () =>
    runCommand("clear", false, "all"));

  refs.packGrid.addEventListener("click", (event) => {
    const button = event.target.closest("button[data-action]");
    if (!button) return;
    const card = button.closest(".pack");
    if (!card) return;
    const id = Number(card.dataset.pack);
    const action = button.dataset.action;
    if (action === "charge-on") runCommand("charge", true, id);
    else if (action === "charge-off") runCommand("charge", false, id);
    else if (action === "discharge-on") runCommand("discharge", true, id);
    else if (action === "discharge-off") runCommand("discharge", false, id);
    else if (action === "clear") runCommand("clear", false, id);
  });

  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) fetchData();
  });

  setInterval(fetchData, 1000);
  setInterval(updateAge, 500);
  fetchData();
})();
