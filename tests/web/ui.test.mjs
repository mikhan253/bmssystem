/* Headless-Tests für das bmswebd-Dashboard (index.html + cbor.js + app.js).
 *
 * Warum jsdom statt eines echten Browsers: In abgeschotteten Build-Umgebungen
 * (Sandbox/CI ohne Netzwerk-Sockets) startet Chromium nicht. jsdom führt das
 * unveränderte Frontend aus und prüft DOM, Rendering und Kommandos.
 *
 * Die Messwerte kommen aus echten CBOR-Aufzeichnungen von bmsd/bmswebd
 * (fixtures/*.cbor, erzeugt mit tests/web/gen_fixtures.sh).
 */
import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";
import { JSDOM } from "jsdom";

import { encode } from "./cbor-encode.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "../..");
const WEB = path.join(ROOT, "bmswebd", "web");

const html = readFileSync(path.join(WEB, "index.html"), "utf8");
const cborSource = readFileSync(path.join(WEB, "cbor.js"), "utf8");
const appSource = readFileSync(path.join(WEB, "app.js"), "utf8");

const sandbox = vm.createContext({});
vm.runInContext(cborSource, sandbox);
const CBOR = sandbox.CBOR;

function fixtureBytes(name) {
  const buf = readFileSync(path.join(HERE, "fixtures", `${name}.cbor`));
  return buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength);
}

function fixture(name) {
  return CBOR.decode(fixtureBytes(name));
}

const snapshots = {
  normal: fixture("normal"),
  fault: fixture("fault"),
  busInvalid: fixture("bus_invalid")
};

/* ------------------------------------------------------------------ */
/* Fake-Server: bildet /api/v1/data (CBOR) und /api/v1/command nach.   */
/* ------------------------------------------------------------------ */
function toArrayBuffer(bytes) {
  // CBOR.decode erwartet einen ArrayBuffer, keinen Buffer/Uint8Array.
  return bytes instanceof ArrayBuffer
    ? bytes
    : bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
}

class FakeServer {
  constructor(bytes, options = {}) {
    this.version = 1;
    this.etag = '"fixture-1"';
    this.bytes = toArrayBuffer(bytes);
    this.dataRequests = [];
    this.commands = [];
    this.failData = options.failData || null;
    this.commandError = null;
    this.deferCommands = false;
    this.releaseQueue = [];
    this.fetch = this.fetch.bind(this);
  }

  setSnapshot(bytes) {
    this.bytes = toArrayBuffer(bytes);
    // Neue Daten bekommen einen neuen ETag, damit der Client sie wirklich lädt.
    this.version += 1;
    this.etag = `"fixture-${this.version}"`;
  }

  fetch(url, options = {}) {
    const target = String(url);
    if (target.includes("/api/v1/command")) return this.handleCommand(options);
    if (target.includes("/api/v1/data")) return this.handleData(options);
    return Promise.reject(new Error(`unerwartete URL ${target}`));
  }

  handleData(options) {
    this.dataRequests.push(options);
    if (this.failData) return Promise.reject(new Error(this.failData));

    const headers = options.headers || {};
    if (headers["If-None-Match"] === this.etag) {
      return Promise.resolve({
        ok: false,
        status: 304,
        headers: { get: (name) => (name.toLowerCase() === "etag" ? this.etag : null) },
        arrayBuffer: async () => {
          throw new Error("304 darf keinen Body lesen");
        },
        json: async () => ({})
      });
    }

    const body = this.bytes;
    return Promise.resolve({
      ok: true,
      status: 200,
      headers: { get: (name) => (name.toLowerCase() === "etag" ? this.etag : null) },
      arrayBuffer: async () => body,
      json: async () => ({})
    });
  }

  handleCommand(options) {
    this.commands.push(JSON.parse(options.body));
    if (this.commandError) {
      const message = this.commandError;
      return Promise.resolve({
        ok: false,
        status: 500,
        headers: { get: () => null },
        json: async () => ({ ok: false, error: message })
      });
    }
    const ok = () =>
      Promise.resolve({
        ok: true,
        status: 200,
        headers: { get: () => null },
        json: async () => ({ ok: true })
      });
    if (!this.deferCommands) return ok();
    return new Promise((resolve) => this.releaseQueue.push(() => resolve(ok())));
  }

  releaseCommands() {
    this.deferCommands = false;
    const queue = this.releaseQueue;
    this.releaseQueue = [];
    for (const release of queue) release();
  }
}

/* ------------------------------------------------------------------ */
/* Hilfsfunktionen                                                     */
/* ------------------------------------------------------------------ */
function createUi(bytes, options = {}) {
  const server = new FakeServer(bytes, options);
  const dom = new JSDOM(html, {
    url: "http://127.0.0.1:8080/",
    runScripts: "outside-only",
    pretendToBeVisual: true
  });
  const { window } = dom;
  const errors = [];
  window.addEventListener("error", (event) => errors.push(event.error || event.message));
  window.addEventListener("unhandledrejection", (event) => errors.push(event.reason));
  window.eval(cborSource);
  window.fetch = server.fetch;
  window.eval(appSource);

  const ui = {
    dom,
    window,
    document: window.document,
    server,
    errors,
    close: () => dom.window.close()
  };
  return ui;
}

async function settle(window, rounds = 12) {
  for (let i = 0; i < rounds; i++)
    await new Promise((resolve) => window.setTimeout(resolve, 0));
}

async function refetch(ui, bytes) {
  if (bytes) ui.server.setSnapshot(bytes);
  ui.document.dispatchEvent(new ui.window.Event("visibilitychange"));
  await settle(ui.window);
}

const cards = (document) => [...document.querySelectorAll("#packGrid .pack")];
const cardOf = (document, id) =>
  document.querySelector(`#packGrid .pack[data-pack="${id}"]`);
const role = (card, name) => card.querySelector(`[data-role="${name}"]`);
const text = (node) => (node ? node.textContent.trim() : null);

function assertNoErrors(ui) {
  assert.deepEqual(ui.errors, [], "Frontend hat Fehler geworfen");
}

function withUi(bytes, options, fn) {
  return async () => {
    const ui = createUi(bytes, options);
    try {
      await settle(ui.window);
      await fn(ui);
      assertNoErrors(ui);
    } finally {
      ui.close();
    }
  };
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */
test("CBOR-Fixtures entsprechen dem API-Format von bmsd", () => {
  const snap = snapshots.normal;
  for (const key of [
    "v", "cycle", "pack_count", "bus_voltage", "bus_valid", "total", "packs"
  ])
    assert.ok(key in snap, `Feld ${key} fehlt im Snapshot`);
  assert.equal(snap.v, 1);
  assert.equal(snap.pack_count, 6);
  assert.equal(snap.packs.length, 6);
  assert.deepEqual(Object.keys(snap.total).sort(), [
    "current", "discharge_limit", "discharge_tripped", "packs_with_faults",
    "power", "soc"
  ]);
  assert.equal(snap.total.discharge_limit, 300);
  assert.equal(snap.total.discharge_tripped, false);
  for (const pack of snap.packs) {
    for (const key of [
      "id", "name", "afe_state", "power_state", "mos", "cells", "temps",
      "faults", "fault_list", "warn_list", "soc", "cycles", "voltage",
      "current", "charge_req", "discharge_req"
    ])
      assert.ok(key in pack, `Feld ${key} fehlt in Pack ${pack.id}`);
    assert.equal(pack.cells.length, 16);
    assert.equal(pack.temps.length, 4);
    assert.ok(!("soh" in pack), "SOH ist nicht mehr Teil des Protokolls");
    assert.ok(!("cell_soc" in pack), "SOC wird pro String geführt");
  }

  const faulted = snapshots.fault.packs[0];
  assert.deepEqual(Array.from(faulted.fault_list), [3, 7],
    "Fehlerbits des Fehler-Fixtures");
  assert.equal(snapshots.busInvalid.bus_valid, false);
});

test("Dashboard rendert Gesamtübersicht und alle 6 Strings", withUi(
  fixtureBytes("normal"), {}, async ({ document, server }) => {
    assert.equal(text(document.getElementById("connectionText")), "Verbunden");
    assert.equal(text(document.getElementById("onlinePacks")), "6");
    assert.equal(text(document.getElementById("packCount")), "6");
    assert.match(text(document.getElementById("globalFaults")), /Keine Fehler/);
    assert.match(text(document.getElementById("subtitle")), /6 Strings · 16 Zellen/);
    assert.match(text(document.getElementById("footerCycle")), /Zyklus \d+ · CBOR v1/);

    const total = snapshots.normal.total;
    const signed = (value, digits) =>
      `${value >= 0 ? "+" : ""}${value.toFixed(digits)}`;
    assert.equal(text(document.getElementById("totalSoc")), `${total.soc.toFixed(1)} %`);
    assert.equal(document.getElementById("totalSoh"), null,
      "SOH ist nicht mehr Teil der Oberfläche");
    assert.equal(text(document.getElementById("busVoltage")),
      snapshots.normal.bus_voltage.toFixed(2));
    assert.equal(text(document.getElementById("totalCurrent")),
      signed(total.current, 1));
    assert.equal(text(document.getElementById("totalPower")), total.power.toFixed(0));

    assert.equal(cards(document).length, 6);
    assert.ok(document.getElementById("emptyState").classList.contains("hidden"));

    const pack = snapshots.normal.packs[0];
    const card = cardOf(document, pack.id);
    assert.ok(card, "Karte für Pack 1 fehlt");
    assert.equal(role(card, "name").textContent, `Pack ${pack.id} · ${pack.name}`);
    assert.equal(role(card, "state").textContent, "RUN · ON");
    assert.equal(role(card, "charge-pill").textContent, "EIN");
    assert.equal(role(card, "discharge-pill").textContent, "EIN");
    assert.equal(role(card, "precharge-pill").textContent, "AUS");
    assert.ok(role(card, "precharge-pill").classList.contains("pill-err"));
    assert.equal(role(card, "voltage").textContent, `${pack.voltage.toFixed(3)} V`);
    assert.equal(role(card, "current").textContent,
      `${signed(pack.current, 2)} A`);
    assert.equal(role(card, "soc-text").textContent, `${pack.soc.toFixed(1)} %`);
    assert.equal(role(card, "soh-text"), null,
      "SOH-Balken wurde entfernt");
    assert.equal(role(card, "cycles").textContent, pack.cycles.toFixed(2));
    assert.match(role(card, "cell-summary").textContent, /Δ \d+ mV/);
    assert.match(role(card, "afe-detail").textContent, /^AFE RUN · SPI-Fehler 0/);
    assert.equal(role(card, "faults").textContent, "keine Fehler");
    assert.equal(role(card, "warnings").textContent, "Balancing aktiv",
      "Warn-Bits duerfen nicht mit Fehlernamen beschriftet werden");

    const cellNodes = card.querySelectorAll(".cell");
    assert.equal(cellNodes.length, 16);
    assert.equal(text(cellNodes[0].querySelector(".val")), pack.cells[0].toFixed(3));
    assert.equal(text(cellNodes[15].querySelector(".val")), pack.cells[15].toFixed(3));

    const temps = card.querySelectorAll(".temp");
    assert.equal(temps.length, 5, "4 NTC + Die-Temperatur");
    assert.equal(text(temps[0]),
      `T1${pack.temps[0].toFixed(1)} °C`);
    assert.match(text(temps[4]), /Die/);

    const avgTemp = pack.temps.reduce((sum, value) => sum + value, 0) / pack.temps.length;
    assert.equal(role(card, "temp-avg").textContent, `${avgTemp.toFixed(1)} °C`);
    assert.equal(document.querySelector('[data-role="i2t"]'), null,
      "Vorlade-I²t ist nicht mehr Teil der Oberfläche");

    const chargeLimit = pack.available_charge;
    const dischargeLimit = pack.available_discharge;
    const chargePct = pack.current > 0
      ? Math.abs(pack.current) / Math.abs(chargeLimit) * 100 : 0;
    const dischargePct = pack.current < 0
      ? Math.abs(pack.current) / Math.abs(dischargeLimit) * 100 : 0;
    assert.equal(role(card, "charge-util").textContent, `${chargePct.toFixed(1)} %`);
    assert.equal(role(card, "discharge-util").textContent,
      `${dischargePct.toFixed(1)} %`);
    assert.equal(role(card, "charge-limit").textContent,
      `von ${chargeLimit.toFixed(1)} A`);
    assert.equal(role(card, "discharge-limit").textContent,
      `von ${dischargeLimit.toFixed(1)} A`);

    const totalChargeLimit = snapshots.normal.packs.reduce(
      (sum, p) => sum + p.available_charge, 0);
    const totalDischargeLimit = snapshots.normal.packs.reduce(
      (sum, p) => sum + p.available_discharge, 0);
    const totalDischargePct =
      Math.abs(total.current) / Math.abs(totalDischargeLimit) * 100;
    assert.equal(text(document.getElementById("totalUtilText")),
      `Entladen ${totalDischargePct.toFixed(1)} %`);
    assert.equal(document.getElementById("totalUtilCharge").style.width, "0%");
    assert.ok(Math.abs(
      parseFloat(document.getElementById("totalUtilDischarge").style.width) -
      totalDischargePct / 2) < 0.01,
      "Entladebalken muss die halbe Breite (0…-100 %) nutzen");
    assert.ok(document.getElementById("totalUtilDischarge").classList
      .contains("side-discharge"));

    assert.equal(server.dataRequests.length, 1);
    assert.equal(server.dataRequests[0].headers["If-None-Match"], undefined);
  }
));

test("MOSFET-Buttons sind neutral, nur die Status-Pills tragen Farbe", withUi(
  fixtureBytes("normal"), {}, async ({ document }) => {
    const onOff = [...document.querySelectorAll(
      '#packGrid button[data-action$="-on"], #packGrid button[data-action$="-off"]')];
    assert.equal(onOff.length, 24, "6 Packs × 2 Richtungen × EIN/AUS");
    for (const button of onOff)
      assert.deepEqual([...button.classList], ["btn", "btn-small", "btn-outline"]);

    assert.deepEqual([...document.getElementById("allOn").classList],
      ["btn", "btn-outline"]);
    assert.equal(document.querySelectorAll(".btn-primary").length, 0,
      "keine grün gefüllten Aktionsbuttons mehr");

    const card = cardOf(document, 1);
    for (const name of ["charge-pill", "discharge-pill"]) {
      assert.equal(role(card, name).textContent, "EIN");
      assert.ok(role(card, name).classList.contains("pill-ok"),
        `${name} muss bei EIN grün sein`);
    }
    assert.equal(role(card, "precharge-pill").textContent, "AUS");
    assert.ok(role(card, "precharge-pill").classList.contains("pill-err"),
      "AUS muss rot sein");
  }
));

test("Auslastung der dynamischen Stromlimits", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document } = ui;
    const snap = structuredClone(snapshots.normal);
    for (const pack of snap.packs) {
      pack.available_charge = 125;
      pack.available_discharge = -125;
    }
    snap.packs[0].current = 120;   // 96 % Ladeauslastung
    snap.packs[1].current = -100;  // 80 % Entladeauslastung
    snap.packs[2].current = 0;     // keine Last
    snap.total.current = 740;      // 98,7 % von 6 × 125 A
    await refetch(ui, encode(snap));

    const chargeBar = role(cardOf(document, 1), "charge-bar");
    assert.equal(role(cardOf(document, 1), "charge-util").textContent, "96.0 %");
    assert.equal(chargeBar.style.width, "96%");
    assert.ok(chargeBar.classList.contains("red"),
      "hohe Auslastung muss rot markiert sein");
    assert.equal(role(cardOf(document, 1), "discharge-util").textContent, "0.0 %");

    const dischargeBar = role(cardOf(document, 2), "discharge-bar");
    assert.equal(role(cardOf(document, 2), "discharge-util").textContent, "80.0 %");
    assert.ok(dischargeBar.classList.contains("amber"),
      "80 % Auslastung muss gelb markiert sein");

    assert.equal(role(cardOf(document, 3), "charge-util").textContent, "0.0 %");
    assert.equal(role(cardOf(document, 3), "discharge-util").textContent, "0.0 %");

    assert.equal(text(document.getElementById("totalUtilText")), "Laden 98.7 %");
    const chargeFill = document.getElementById("totalUtilCharge");
    assert.ok(Math.abs(parseFloat(chargeFill.style.width) - 49.3333) < 0.01,
      "Ladebalken muss die halbe Breite (0…+100 %) nutzen");
    assert.ok(chargeFill.classList.contains("side-charge"));
    assert.ok(chargeFill.classList.contains("red"),
      "hohe Auslastung muss rot markiert sein");
    assert.equal(document.getElementById("totalUtilDischarge").style.width, "0%");

    // Richtungswechsel: entladen fuellt die linke Haelfte.
    snap.total.current = -150; // 20 % von 6 × -125 A
    await refetch(ui, encode(snap));
    assert.equal(text(document.getElementById("totalUtilText")), "Entladen 20.0 %");
    const dischargeFill = document.getElementById("totalUtilDischarge");
    assert.equal(dischargeFill.style.width, "10%");
    assert.ok(dischargeFill.classList.contains("side-discharge"));
    assert.ok(dischargeFill.classList.contains("blue"));
    assert.equal(document.getElementById("totalUtilCharge").style.width, "0%");
  }
));

test("Gesamtentladelimit: Auslastung, Warnung und Auslösung", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document } = ui;
    const snap = structuredClone(snapshots.normal);
    const bar = document.getElementById("totalDischargeLimitBar");

    snap.total.discharge_limit = 300;
    snap.total.discharge_tripped = false;
    snap.total.current = -150;
    await refetch(ui, encode(snap));

    assert.equal(text(document.getElementById("totalDischargeLimit")), "300.0");
    assert.equal(text(document.getElementById("totalDischargeLimitText")),
      "150.0 / 300.0 A · 50.0 %");
    assert.equal(bar.style.width, "50%");
    assert.ok(bar.classList.contains("blue"));
    assert.equal(text(document.getElementById("totalDischargeLimitMax")), "300.0 A");

    // Warnung ab 90 % und volle rote Markierung oberhalb des Limits.
    snap.total.current = -285;
    await refetch(ui, encode(snap));
    assert.match(text(document.getElementById("globalFaults")),
      /Gesamtentladestrom 95 %/);

    snap.total.current = -330;
    await refetch(ui, encode(snap));
    assert.equal(text(document.getElementById("totalDischargeLimitText")),
      "330.0 / 300.0 A · 110.0 %");
    assert.equal(bar.style.width, "100%");
    assert.ok(bar.classList.contains("red"));

    // Ausgelöst: eigener Fehlerchip in der Gesamtübersicht und der neue
    // Fehlerbit-Name auf der Pack-Karte.
    snap.total.discharge_tripped = true;
    snap.packs[0].faults = 2 ** 27;
    snap.packs[0].fault_list = [27];
    await refetch(ui, encode(snap));
    assert.match(text(document.getElementById("globalFaults")),
      /Gesamtentladestrom-Limit ausgelöst/);
    assert.match(text(role(cardOf(document, 1), "faults")),
      /Gesamt-Überstrom Entladen/);

    // Kein Limit konfiguriert: nur der aktuelle Strom, kein Balken.
    snap.total.discharge_limit = 0;
    snap.total.discharge_tripped = false;
    snap.total.current = -100;
    await refetch(ui, encode(snap));
    assert.equal(text(document.getElementById("totalDischargeLimit")), "–");
    assert.equal(text(document.getElementById("totalDischargeLimitText")),
      "100.0 A · kein Limit");
    assert.equal(bar.style.width, "0%");
    assert.equal(text(document.getElementById("totalDischargeLimitMax")), "–");
  }
));

test("ETag: unveränderte Daten liefern 304 ohne Neu-Rendering", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    assert.equal(server.dataRequests.length, 1);

    await refetch(ui);
    assert.equal(server.dataRequests.length, 2);
    assert.equal(server.dataRequests[1].headers["If-None-Match"], server.etag);
    assert.equal(text(document.getElementById("connectionText")), "Verbunden");
    assert.equal(cards(document).length, 6);
    assert.equal(text(document.getElementById("packCount")), "6");
  }
));

test("Fehlerfall: Fehlerchips, gesperrte MOSFETs und Gesamtfehler", withUi(
  fixtureBytes("fault"), {}, async ({ document }) => {
    const pack = snapshots.fault.packs[0];
    const card = cardOf(document, pack.id);

    assert.ok(card.classList.contains("is-fault"));
    assert.equal(role(card, "state").textContent, "RUN · FAULT");
    assert.ok(role(card, "state").classList.contains("pill-err"));
    assert.equal(role(card, "charge-pill").textContent, "gesperrt");
    assert.equal(role(card, "discharge-pill").textContent, "gesperrt");
    assert.ok(role(card, "charge-pill").classList.contains("pill-err"));
    assert.equal(role(card, "mos-hint").textContent, "Fehler: Ausgang gesperrt");
    assert.match(role(card, "faults").textContent, /Zelle Überspannung/);
    assert.match(role(card, "faults").textContent, /Zell-Differenz/);
    const chips = [...role(card, "faults").querySelectorAll(".chip")];
    assert.equal(chips.length, 2);
    assert.ok(chips.every((chip) => chip.classList.contains("fault")));

    assert.match(text(document.getElementById("globalFaults")),
      /1 Pack\(s\) mit Fehlern/);

    const healthy = cardOf(document, 2);
    assert.equal(role(healthy, "faults").textContent, "keine Fehler");
    assert.ok(role(healthy, "state").classList.contains("pill-ok"));
    assert.ok(!healthy.classList.contains("is-fault"));
  }
));

test("Ungültige Busspannung wird als Strich mit Warnung gezeigt", withUi(
  fixtureBytes("bus_invalid"), {}, async ({ document }) => {
    assert.equal(text(document.getElementById("busVoltage")), "–");
    assert.match(text(document.getElementById("globalFaults")), /Busspannung ungültig/);
    assert.equal(text(document.getElementById("totalCurrent")), "+0.0");

    const card = cardOf(document, 1);
    assert.equal(role(card, "charge-pill").textContent, "AUS");
    assert.equal(role(card, "discharge-pill").textContent, "AUS");
    assert.ok(role(card, "charge-pill").classList.contains("pill-err"));
    assert.ok(role(card, "discharge-pill").classList.contains("pill-err"));
  }
));

test("Balancierende Zellen werden farblich hervorgehoben", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document } = ui;
    const snap = structuredClone(snapshots.normal);
    for (const pack of snap.packs)
      pack.balancing = 0;
    snap.packs[0].balancing = 1 << 5;            // Zelle 6
    snap.packs[1].balancing = (1 << 0) | (1 << 15); // Zellen 1 und 16
    await refetch(ui, encode(snap));

    const flagged = (id) => [...cardOf(document, id).querySelectorAll(".cell")]
      .map((cell, index) => (cell.classList.contains("balancing") ? index + 1 : 0))
      .filter((index) => index > 0);

    assert.deepEqual(flagged(1), [6]);
    assert.deepEqual(flagged(2), [1, 16]);
    assert.deepEqual(flagged(3), [], "ohne Balancing-Maske bleibt alles neutral");

    const css = readFileSync(path.join(WEB, "style.css"), "utf8");
    assert.match(css, /--balance:\s*#[0-9a-f]{6}/i, "dunkelgelbe Farbe fehlt");
    const rule = css.match(/\.cell\.balancing\s*\{([^}]*)\}/);
    assert.ok(rule, "CSS-Regel .cell.balancing fehlt");
    assert.match(rule[1], /background:\s*var\(--balance\)/);
  }
));

test("Kommandos: Alles Aus/Ein, Einzelpacks und Fehler löschen", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    const toastText = () =>
      [...document.querySelectorAll("#toasts .toast")].map((t) => t.textContent);

    document.getElementById("allOff").click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "charge", enable: false, pack: "all" },
      { action: "discharge", enable: false, pack: "all" }
    ]);
    assert.ok(toastText().some((t) => t.includes("Laden AUS · alle Strings")));
    assert.ok(toastText().some((t) => t.includes("Entladen AUS · alle Strings")));

    server.commands = [];
    document.getElementById("allOn").click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "charge", enable: true, pack: "all" },
      { action: "discharge", enable: true, pack: "all" }
    ]);

    server.commands = [];
    cardOf(document, 3).querySelector('[data-action="charge-on"]').click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "charge", enable: true, pack: 3 }
    ]);
    assert.ok(toastText().some((t) => t.includes("Laden EIN · String 3")));

    server.commands = [];
    cardOf(document, 4).querySelector('[data-action="discharge-off"]').click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "discharge", enable: false, pack: 4 }
    ]);

    server.commands = [];
    cardOf(document, 2).querySelector('[data-action="clear"]').click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "clear", enable: false, pack: 2 }
    ]);
    assert.ok(toastText().some((t) => t.includes("Fehler gelöscht: String 2")));

    server.commands = [];
    document.getElementById("clearAll").click();
    await settle(ui.window);
    assert.deepEqual(server.commands, [
      { action: "clear", enable: false, pack: "all" }
    ]);

    // Nach jedem Kommando werden frische Daten geladen (ETag wird verworfen).
    assert.ok(server.dataRequests.length >= 6);
    assert.equal(server.dataRequests.at(-1).headers["If-None-Match"], undefined);
  }
));

test("Während eines Kommandos sind alle Buttons gesperrt", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    server.deferCommands = true;
    document.getElementById("allOff").click();
    await settle(ui.window, 3);

    const buttons = [...document.querySelectorAll(
      "button[data-action], .topbar-actions .btn")];
    assert.ok(buttons.length > 20);
    assert.ok(buttons.every((button) => button.disabled));

    server.releaseCommands();
    await settle(ui.window);
    assert.ok(buttons.every((button) => !button.disabled));
  }
));

test("Fehlerhafte Kommandos erzeugen eine Fehlermeldung und geben Buttons frei",
  withUi(fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    server.commandError = "AFE gesperrt";
    document.getElementById("clearAll").click();
    await settle(ui.window);

    const toast = document.querySelector("#toasts .toast.err");
    assert.ok(toast, "Fehler-Toast fehlt");
    assert.match(toast.textContent, /AFE gesperrt/);
    assert.ok([...document.querySelectorAll(".topbar-actions .btn")]
      .every((button) => !button.disabled));
  })
);

test("Verbindungsverlust und Erholung", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    server.failData = "Netzwerk weg";
    await refetch(ui);

    assert.equal(text(document.getElementById("connectionText")), "Netzwerk weg");
    assert.ok(document.getElementById("connection").classList.contains("pill-err"));
    assert.ok(cardOf(document, 1).classList.contains("is-offline"));
    assert.equal(cards(document).length, 6, "letzte Daten bleiben sichtbar");

    server.failData = null;
    await refetch(ui);
    assert.equal(text(document.getElementById("connectionText")), "Verbunden");
    assert.ok(!cardOf(document, 1).classList.contains("is-offline"));
  }
));

test("Kaltstart ohne bmsd zeigt Hinweis und leere Übersicht", withUi(
  fixtureBytes("normal"), { failData: "Keine Verbindung" }, async ({ document }) => {
    assert.equal(text(document.getElementById("connectionText")), "Keine Verbindung");
    assert.ok(!document.getElementById("emptyState").classList.contains("hidden"));
    assert.equal(cards(document).length, 0);
    assert.equal(text(document.getElementById("dataAge")), "–");
  }
));

test("8 Packs werden ergänzt, verschwundene Packs entfernt", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document, server } = ui;
    assert.equal(cards(document).length, 6);

    const eight = structuredClone(snapshots.normal);
    for (let id = 7; id <= 8; id++) {
      const copy = structuredClone(snapshots.normal.packs[0]);
      copy.id = id;
      copy.name = `String ${id}`;
      copy.voltage = 50 + id;
      eight.packs.push(copy);
    }
    eight.pack_count = 8;

    await refetch(ui, encode(eight));
    assert.equal(cards(document).length, 8);
    assert.equal(text(document.getElementById("packCount")), "8");
    assert.equal(text(document.getElementById("onlinePacks")), "8");
    assert.ok(cardOf(document, 8));
    assert.equal(role(cardOf(document, 8), "voltage").textContent, "58.000 V");

    await refetch(ui, encode(snapshots.normal));
    assert.equal(server.dataRequests.length, 3);
    assert.equal(cards(document).length, 6);
    assert.equal(cardOf(document, 7), null);
    assert.equal(cardOf(document, 8), null);
  }
));

test("Robustheit: Sonderzeichen, leere Zellliste und NaN", withUi(
  fixtureBytes("normal"), {}, async (ui) => {
    const { document } = ui;
    const weird = structuredClone(snapshots.normal);
    weird.packs[0].name = '<img src=x onerror="alert(1)">';
    weird.packs[0].cells = [];
    weird.packs[0].temps = [];
    weird.packs[1].voltage = Number.NaN;
    weird.total.soc = null;

    await refetch(ui, encode(weird));

    assert.equal(document.querySelectorAll("#packGrid img").length, 0,
      "Pack-Namen dürfen kein HTML einschleusen");
    assert.equal(role(cardOf(document, 1), "name").textContent,
      'Pack 1 · <img src=x onerror="alert(1)">');
    assert.equal(text(role(cardOf(document, 1), "cell-summary")),
      "keine gültigen Zellen");
    assert.equal(text(role(cardOf(document, 2), "voltage")), "– V");
    assert.equal(text(document.getElementById("totalSoc")), "– %");
    assert.equal(cards(document).length, 6);
  }
));
