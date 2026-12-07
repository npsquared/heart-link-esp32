// Heart Link protocol v2: the 50-byte message both radio (ESP-NOW) and the
// server (MQTT) carry. Must match struct LinkMsg in the sketches' LINK section.
//
//  off size field
//    0   2  magic    'H', '2'
//    2   1  kind     1 HELLO, 2 HEART, 3 GOT_IT
//    3   1  face     HEART: the sender's heartface (0 = classic); otherwise 0
//    4   4  group    group id (8 hex digits), little-endian
//    8   6  from     sender's MAC address
//   14   6  to       GOT_IT: the heart's sender; otherwise zeros
//   20   4  counter  per-sender, always increasing (stops replays), little-endian
//   24   2  seq      HEART: heart number; GOT_IT: the confirmed heart's number
//   26  16  name     sender's display name, ASCII, zero-padded
//   42   8  tag      first 8 bytes of HMAC-SHA256(group key, bytes 0-41)
'use strict';

const HL = (() => {
  const SIZE = 50, SIGNED = 42;
  const KIND = { HELLO: 1, HEART: 2, GOT_IT: 3 };
  const ADMIN_MAC = '02:00:00:00:00:00';

  const hexToBytes = (hex) => Uint8Array.from(hex.match(/../g).map((b) => parseInt(b, 16)));
  const bytesToHex = (bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
  const macToBytes = (mac) => hexToBytes(mac.replace(/[^0-9a-f]/gi, ''));
  const macToString = (bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join(':');
  // Device ids are "hl" + the 12 hex digits of the device's MAC address
  const macToDeviceId = (bytes) => 'hl' + bytesToHex(bytes);
  const deviceIdToMac = (id) => macToBytes(id.slice(2));

  async function hmacTag(keyHex, data) {
    const key = await crypto.subtle.importKey('raw', hexToBytes(keyHex), { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
    return new Uint8Array(await crypto.subtle.sign('HMAC', key, data)).slice(0, 8);
  }

  async function encode({ kind, group, from, to, counter, seq, name }, keyHex) {
    const buf = new Uint8Array(SIZE);
    const v = new DataView(buf.buffer);
    buf[0] = 0x48; buf[1] = 0x32; buf[2] = kind; buf[3] = 0;
    v.setUint32(4, parseInt(group, 16) >>> 0, true);
    buf.set(macToBytes(from), 8);
    if (to) buf.set(macToBytes(to), 14);
    v.setUint32(20, counter >>> 0, true);
    v.setUint16(24, seq & 0xffff, true);
    const nameBytes = new TextEncoder().encode(name).slice(0, 15);
    buf.set(nameBytes, 26);
    buf.set(await hmacTag(keyHex, buf.subarray(0, SIGNED)), SIGNED);
    return buf;
  }

  function decode(bytes) {
    if (bytes.length !== SIZE || bytes[0] !== 0x48 || bytes[1] !== 0x32) return null;
    const v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const nameEnd = bytes.subarray(26, 42).indexOf(0);
    return {
      kind: bytes[2],
      group: v.getUint32(4, true).toString(16).padStart(8, '0'),
      from: macToString(bytes.subarray(8, 14)),
      to: macToString(bytes.subarray(14, 20)),
      counter: v.getUint32(20, true),
      seq: v.getUint16(24, true),
      name: new TextDecoder().decode(bytes.subarray(26, nameEnd < 0 ? 42 : 26 + nameEnd)),
      tag: bytes.subarray(42, 50),
    };
  }

  async function verify(bytes, keyHex) {
    const expected = await hmacTag(keyHex, bytes.subarray(0, SIGNED));
    return expected.every((b, i) => b === bytes[SIGNED + i]);
  }

  return { SIZE, KIND, ADMIN_MAC, encode, decode, verify, hexToBytes, bytesToHex, macToDeviceId, deviceIdToMac, macToString };
})();
