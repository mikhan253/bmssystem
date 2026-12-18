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
    "Pack Untertemperatur", "Die Übertemperatur", "Die Untertemperatur",
    "HW-Übertemperatur", "Kommunikationsfehler", "AFE-Zustand",
    "Diagnosefehler", "Konfigurationsfehler", "Watchdog", "Chipversorgung",
    "Busspannung ungültig", "Vorlade-Timeout", "Vorlade-I²t",
    "SW-Überstrom Laden", "SW-Überstrom Entladen", "Externer Schutz",
    "Systemfehler", "Messwert ungültig", "Gesamt-Überstrom Entladen"
  ];
  const WARN_NAMES = [
    "Zell-Differenz hoch", "Temperaturdifferenz hoch", "SOC niedrig",
    "Balancing aktiv", "SPI-Wiederholung", "Temperatur-Derating",
    "Pack-Temperatur hoch", "Pack-Temperatur niedrig", "Strom nahe Limit",
    "Ladeverbot (Zellspannung niedrig)", "Messsumme weicht ab",
    "Spannungs-Derating"
  ];
  const AFE_STATES = [
    "DISABLED", "PROBE", "CONFIGURE", "DIAGNOSE", "RUN", "FAULT"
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
    subtitle: el("subtitle"),
    globalFaults: el("globalFaults"),
    socRing: el("socRing"),
    totalSoc: el("totalSoc"),
    totalSocText: el("totalSocText"),
    totalSocBar: el("totalSocBar"),
    totalUtilText: el("totalUtilText"),
    totalUtilCharge: el("totalUtilCharge"),
    totalUtilDischarge: el("totalUtilDischarge"),
    totalDischargeLimit: el("totalDischargeLimit"),
    totalDischargeLimitText: el("totalDischargeLimitText"),
    totalDischargeLimitBar: el("totalDischargeLimitBar"),
    totalDischargeLimitMax: el("totalDischargeLimitMax"),
    busVoltage: el("busVoltage"),
    totalCurrent: el("totalCurrent"),
    totalPower: el("totalPower"),
    onlinePacks: el("onlinePacks"),
    packCount: el("packCount"),
    dataAge: el("dataAge"),
    packGrid: el("packGrid"),
    emptyState: el("emptyState"),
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

  /* Auslastung des dynamischen Stromlimits in Prozent. */
  const utilization = (current, limit) => {
    if (!isNum(current) || !isNum(limit) || limit === 0) return NaN;
    if (current * limit <= 0) return 0;
    return Math.abs(current) / Math.abs(limit) * 100;
  };

  const utilLevel = (pct, base) => {
    if (!isNum(pct)) return base;
    if (pct >= 95) return "red";
    if (pct >= 80) return "amber";
    return base;
  };

  function setUtilization(textEl, barEl, pct, base) {
    textEl.textContent = isNum(pct) ? `${pct.toFixed(1)} %` : "–";
    barEl.style.width = `${isNum(pct) ? clamp(pct, 0, 100) : 0}%`;
    barEl.className = `bar-fill ${utilLevel(pct, base)}`;
  }

  /* Gesamtbatterie: Balken von -100 % (Entladen) über 0 nach +100 % (Laden). */
  function setBipolarUtil(fillEl, pct, side, base) {
    fillEl.className = `bar-fill side-${side} ${utilLevel(pct, base)}`;
    fillEl.style.width = `${isNum(pct) ? clamp(pct, 0, 100) / 2 : 0}%`;
  }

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

  function faultChips(list, cls, emptyText, names) {
    if (!Array.isArray(list) || list.length === 0)
      return `<span class="chip ok">${escapeHtml(emptyText)}</span>`;
    return list.map((bit) => {
      const name = names[bit] || `Bit ${bit}`;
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
      voltage: q("voltage"),
      current: q("current"),
      delta: q("delta"),
      cycles: q("cycles"),
      capacity: q("capacity"),
      tempAvg: q("temp-avg"),
      chargeUtil: q("charge-util"),
      chargeBar: q("charge-bar"),
      chargeLimit: q("charge-limit"),
      dischargeUtil: q("discharge-util"),
      dischargeBar: q("discharge-bar"),
      dischargeLimit: q("discharge-limit"),
      chargePill: q("charge-pill"),
      dischargePill: q("discharge-pill"),
      prechargePill: q("precharge-pill"),
      mosHint: q("mos-hint"),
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
      pill.textContent = "AUS";
      pill.classList.add("pill-err");
    }
  }

  function renderPack(pack) {
    const card = cardCache.get(pack.id);
    if (!card) return;

    const cells = Array.isArray(pack.cells) ? pack.cells : [];
    const temps = Array.isArray(pack.temps) ? pack.temps : [];
    const validTemps = temps.filter(isNum);
    const avgTemp = validTemps.length
      ? validTemps.reduce((sum, value) => sum + value, 0) / validTemps.length
      : NaN;
    const validCells = cells.filter(isNum);
    const vmin = validCells.length ? Math.min(...validCells) : NaN;
    const vmax = validCells.length ? Math.max(...validCells) : NaN;
    const delta = isNum(vmin) && isNum(vmax) ? (vmax - vmin) * 1000 : NaN;
    const hasFault = !!pack.faults || pack.afe_state === 5 || pack.power_state === 3;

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

    card.voltage.textContent = `${fmt(pack.voltage, 3)} V`;
    card.current.textContent = `${signed(pack.current, 2)} A`;
    card.current.style.color = pack.current > 0.2 ? "var(--green)"
      : pack.current < -0.2 ? "var(--blue)" : "inherit";
    card.delta.textContent = isNum(delta) ? `${delta.toFixed(0)} mV` : "–";
    card.cycles.textContent = fmt(pack.cycles, 2);
    card.capacity.textContent =
      `${fmt(pack.available_capacity_ah, 0)} / ${fmt(pack.total_capacity_ah, 0)} Ah`;
    card.tempAvg.textContent = `${fmt(avgTemp, 1)} °C`;

    const chargeUtil = utilization(pack.current, pack.available_charge);
    const dischargeUtil = utilization(pack.current, pack.available_discharge);
    setUtilization(card.chargeUtil, card.chargeBar, chargeUtil, "green");
    setUtilization(card.dischargeUtil, card.dischargeBar, dischargeUtil, "blue");
    card.chargeLimit.textContent = `von ${fmt(pack.available_charge, 1)} A`;
    card.dischargeLimit.textContent =
      `von ${fmt(pack.available_discharge, 1)} A`;

    const powerFault = pack.power_state === 3 || pack.afe_state === 5;
    updateMosPill(card.chargePill, !!pack.charge_req, !!(pack.mos & 2), powerFault);
    updateMosPill(card.dischargePill, !!pack.discharge_req, !!(pack.mos & 1), powerFault);
    card.prechargePill.className = "pill";
    if (pack.mos & 4) {
      card.prechargePill.textContent = "EIN";
      card.prechargePill.classList.add("pill-ok");
    } else if (pack.power_state === 1) {
      card.prechargePill.textContent = "läuft";
      card.prechargePill.classList.add("pill-warn");
    } else {
      card.prechargePill.textContent = "AUS";
      card.prechargePill.classList.add("pill-err");
    }
    card.mosHint.textContent = pack.power_state === 1
      ? "Vorladung aktiv"
      : powerFault ? "Fehler: Ausgang gesperrt" : "";

    card.faults.innerHTML = faultChips(pack.fault_list, "fault",
      pack.latched ? "nur quittierbare Fehler" : "keine Fehler", FAULT_NAMES);
    card.warnings.innerHTML = faultChips(pack.warn_list, "warn",
      "keine Warnungen", WARN_NAMES);

    const maxIndex = cells.indexOf(vmax);
    const minIndex = cells.indexOf(vmin);
    for (let i = 0; i < card.cellNodes.length; i++) {
      const node = card.cellNodes[i];
      const value = cells[i];
      node.style.cssText = cellStyle(value);
      node.className = "cell";
      if (i === maxIndex) node.classList.add("max");
      if (i === minIndex) node.classList.add("min");
      if (pack.balancing && (pack.balancing & (1 << i))) node.classList.add("balancing");
      node.title = `C${i + 1}: ${fmt(value, 4)} V`;
      const val = node.querySelector(".val");
      if (val) val.textContent = fmt(value, 3);
    }
    card.cellSummary.textContent = isNum(delta)
      ? `${fmt(vmin, 3)} … ${fmt(vmax, 3)} V · Δ ${delta.toFixed(0)} mV`
      : "keine gültigen Zellen";

    const tempsHtml = temps.map((t, i) => {
      const cls = isNum(t) ? (t > 45 ? " hot" : t < 0 ? " cold" : "") : "";
      return `<div class="temp${cls}"><span>T${i + 1}</span><strong>${fmt(t, 1)} °C</strong></div>`;
    }).join("");
    const dieCls = pack.die_temp > 80 ? " hot" : "";
    card.temps.innerHTML = tempsHtml + `<div class="temp${dieCls}"><span>Die</span><strong>${fmt(pack.die_temp, 1)} °C</strong></div>`;

    card.afeDetail.textContent =
      `AFE ${AFE_STATES[pack.afe_state] || "?"} · SPI-Fehler ${pack.spi_errors || 0}` +
      ` · Diag ${pack.diag_result || 0}`;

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
    refs.totalSoc.textContent = `${fmt(total.soc, 1)} %`;
    refs.totalSocText.textContent = `${fmt(total.soc, 1)} %`;
    refs.totalSocBar.style.width = `${soc}%`;
    refs.totalSocBar.className = `bar-fill ${soc <= 15 ? "red" : soc <= 30 ? "amber" : "green"}`;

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

    const chargeLimit = validPacks.reduce(
      (sum, p) => sum + (isNum(p.available_charge) ? p.available_charge : 0), 0);
    const dischargeLimit = validPacks.reduce(
      (sum, p) => sum + (isNum(p.available_discharge) ? p.available_discharge : 0), 0);
    const totalChargeUtil = utilization(total.current, chargeLimit);
    const totalDischargeUtil = utilization(total.current, dischargeLimit);
    setBipolarUtil(refs.totalUtilCharge, totalChargeUtil, "charge", "green");
    setBipolarUtil(refs.totalUtilDischarge, totalDischargeUtil, "discharge", "blue");
    if (isNum(totalChargeUtil) && totalChargeUtil > 0.05)
      refs.totalUtilText.textContent = `Laden ${totalChargeUtil.toFixed(1)} %`;
    else if (isNum(totalDischargeUtil) && totalDischargeUtil > 0.05)
      refs.totalUtilText.textContent = `Entladen ${totalDischargeUtil.toFixed(1)} %`;
    else
      refs.totalUtilText.textContent = "0.0 %";

    /* Konfiguriertes Gesamtentladelimit: Auslastung des Summenstroms. */
    const dischargeLimitA =
      isNum(total.discharge_limit) ? total.discharge_limit : 0;
    const dischargeNow = isNum(total.current) && total.current < 0
      ? -total.current : 0;
    const totalLimitUtil = dischargeLimitA > 0
      ? dischargeNow / dischargeLimitA * 100 : NaN;
    refs.totalDischargeLimit.textContent =
      dischargeLimitA > 0 ? fmt(dischargeLimitA, 1) : "–";
    refs.totalDischargeLimitText.textContent = dischargeLimitA > 0
      ? `${fmt(dischargeNow, 1)} / ${fmt(dischargeLimitA, 1)} A · ` +
        `${isNum(totalLimitUtil) ? totalLimitUtil.toFixed(1) : "–"} %`
      : `${fmt(dischargeNow, 1)} A · kein Limit`;
    refs.totalDischargeLimitBar.style.width =
      `${isNum(totalLimitUtil) ? clamp(totalLimitUtil, 0, 100) : 0}%`;
    refs.totalDischargeLimitBar.className =
      `bar-fill ${utilLevel(totalLimitUtil, "blue")}`;
    refs.totalDischargeLimitMax.textContent =
      dischargeLimitA > 0 ? `${fmt(dischargeLimitA, 1)} A` : "–";

    const faultCount = total.packs_with_faults || 0;
    const chips = [];
    chips.push(faultCount
      ? `<span class="chip fault">${faultCount} Pack(s) mit Fehlern</span>`
      : `<span class="chip ok">Keine Fehler</span>`);
    if (!busOk) chips.push(`<span class="chip warn">Busspannung ungültig</span>`);
    if (total.discharge_tripped)
      chips.push(`<span class="chip fault">Gesamtentladestrom-Limit ausgelöst – Strings gesperrt</span>`);
    else if (isNum(totalLimitUtil) && totalLimitUtil >= 90)
      chips.push(`<span class="chip warn">Gesamtentladestrom ${totalLimitUtil.toFixed(0)} %</span>`);
    if (validPacks.length < packs.length)
      chips.push(`<span class="chip warn">${packs.length - validPacks.length} String(s) ohne Messwerte</span>`);
    refs.globalFaults.innerHTML = chips.join("");

    const precharging = packs.filter((p) => p.power_state === 1).length;
    refs.overviewHint.textContent =
      `${packs.length} Strings · ${validPacks.length} online` +
      (precharging ? ` · ${precharging} in Vorladung` : "");
    const cellCount = packs[0] && Array.isArray(packs[0].cells)
      ? packs[0].cells.length : 16;
    refs.subtitle.textContent = `${packs.length} Strings · ${cellCount} Zellen · LiFePO₄`;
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
