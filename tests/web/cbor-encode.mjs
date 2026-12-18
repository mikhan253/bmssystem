/* Minimaler CBOR-Encoder für die Frontend-Tests.
 *
 * Erzeugt aus einem bereits dekodierten Snapshot (siehe ui.test.mjs) wieder
 * gültiges CBOR. Damit lassen sich Randfälle testen (8 Packs, verschwindende
 * Strings, Sonderzeichen in Namen), ohne dass eine C-Seite beteiligt ist.
 * Unterstützt genau die Typen, die das BMS-Protokoll verwendet.
 */

function header(major, length) {
  if (length < 24) return Buffer.from([(major << 5) | length]);
  if (length < 0x100) return Buffer.from([(major << 5) | 24, length]);
  if (length < 0x10000) {
    const b = Buffer.alloc(3);
    b[0] = (major << 5) | 25;
    b.writeUInt16BE(length, 1);
    return b;
  }
  if (length < 0x100000000) {
    const b = Buffer.alloc(5);
    b[0] = (major << 5) | 26;
    b.writeUInt32BE(length, 1);
    return b;
  }
  const b = Buffer.alloc(9);
  b[0] = (major << 5) | 27;
  b.writeBigUInt64BE(BigInt(length), 1);
  return b;
}

function encodeValue(value) {
  if (value === null || value === undefined) return [Buffer.from([0xf6])];
  if (typeof value === "boolean") return [Buffer.from([value ? 0xf5 : 0xf4])];
  if (typeof value === "bigint") return [header(0, value)];
  if (typeof value === "number") {
    if (Number.isSafeInteger(value) && value >= 0)
      return [header(0, value)];
    const b = Buffer.alloc(9);
    b[0] = 0xfb;
    b.writeDoubleBE(value, 1);
    return [b];
  }
  if (typeof value === "string") {
    const text = Buffer.from(value, "utf8");
    return [header(3, text.length), text];
  }
  if (Array.isArray(value)) {
    const parts = [header(4, value.length)];
    for (const item of value) parts.push(...encodeValue(item));
    return parts;
  }
  if (typeof value === "object") {
    const keys = Object.keys(value);
    const parts = [header(5, keys.length)];
    for (const key of keys) {
      parts.push(...encodeValue(key), ...encodeValue(value[key]));
    }
    return parts;
  }
  throw new TypeError(`CBOR: nicht unterstützter Typ ${typeof value}`);
}

/** Kodiert einen beliebigen JS-Wert als CBOR. Gibt einen Buffer zurück. */
export function encode(value) {
  return Buffer.concat(encodeValue(value));
}
