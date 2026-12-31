// Heart Link admin panel. Runs in the browser on the server PC (served by
// admin-panel.ps1 at http://localhost). Everything it manages lives in the
// Mosquitto broker:
//   - groups, devices and their passwords: Mosquitto's dynamic-security
//     plugin, driven by JSON commands on $CONTROL/dynamic-security/v1
//   - live device status: heartlink/v2/<group>/<device>/status (retained)
//   - activity: heartlink/v2/<group>/<device>/msg
//   - saved activity (optional): heartlink/v2/activity/recent (retained), kept by a
//     recorder running next to the broker; the panel sends its own actions to it on
//     heartlink/v2/activity/note. See "Keeping the activity list" in the README.
//   - invites: heartlink/enroll/<enrollment id> (retained, encrypted with the code)
//   - firmware updates: heartlink/v2/<group>/admin/update/<board> (the offer) and
//     .../admin/firmware/<board> (the file), both retained
//   - for a Box Home screen ("Box display"): heartlink/v2/directory (retained), the
//     groups' and devices' names, without keys. A view-only login reads it, with
//     the status and activity topics, from anywhere.
// Devices are set up over USB with Web Serial (Edge / Chrome), or with an
// invite code that the device's owner types into its Setup page.
'use strict';

const DYNSEC = '$CONTROL/dynamic-security/v1';
const GROUP_PREFIX = 'hl-';           // dynsec group  "hl-<gid>"
const ROLE_PREFIX = 'hl-group-';      // dynsec role   "hl-group-<gid>"
const ADMIN_ROLE = 'heartlink-admin'; // lets the admin send test hearts and invites
const ENROLL_ROLE = 'heartlink-enroll';
const ENROLL_PREFIX = 'heartlink/enroll/';
const VIEWER_ROLE = 'heartlink-viewer';
const DIRECTORY_TOPIC = 'heartlink/v2/directory';
const ACTIVITY_TOPIC = 'heartlink/v2/activity/recent'; // retained, from a recorder (newest first)
const NOTE_TOPIC = 'heartlink/v2/activity/note';       // the panel's own actions, for the recorder
const BOX_PREFS_KEY = 'heartlink.boxAddress';
const INVITE_ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'; // no I, L, O, U
const INVITE_ITERATIONS = 10000;
// Adding a device over USB (Web Serial) is for computers only: phones and
// tablets (touch as the main pointer) get the invite route instead.
const USB_OK = 'serial' in navigator && !matchMedia('(pointer: coarse)').matches;
document.body.classList.toggle('no-usb', !USB_OK);

const state = {
  cfg: null,
  client: null,
  connected: false,
  groups: new Map(),   // gid -> { gid, name, key, created, members: [deviceId] }
  devices: new Map(),  // login -> { id, name, board, gid, invite }
  status: new Map(),   // login -> { online, name, board, fw, id, update, at }
  offers: new Map(),   // "<gid>/<board>" -> firmware update offer { version, size, sha256, id, at }
  pending: new Map(),  // dynsec correlation id -> { resolve, reject, timer }
  history: null,       // the recorder's saved activity, until it is shown
  historyDone: false,  // shown once per page load
  loaded: false,       // groups and devices read (needed to show saved hearts)
  wizard: null,
};

// ---------------------------------------------------------------- helpers
const $ = (sel, el = document) => el.querySelector(sel);

function h(tag, attrs = {}, ...children) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (v == null || v === false) continue;
    if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (k === 'class') el.className = v;
    else el.setAttribute(k, v === true ? '' : v);
  }
  for (const c of children.flat()) if (c != null && c !== false) el.append(c.nodeType ? c : String(c));
  return el;
}

function randomHex(nBytes) {
  return HL.bytesToHex(crypto.getRandomValues(new Uint8Array(nBytes)));
}

function randomPassword(len = 24) {
  const alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789';
  const bytes = crypto.getRandomValues(new Uint8Array(len));
  return Array.from(bytes, (b) => alphabet[b % alphabet.length]).join('');
}

function parseJson(text, fallback = {}) {
  try { return JSON.parse(text); } catch { return fallback; }
}

let toastTimer;
function toast(msg, isError = false) {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast show' + (isError ? ' error' : '');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.className = 'toast'), isError ? 6000 : 3000);
}

// The activity list, newest first. Saved entries (from the recorder) go below the
// live ones; a line with the date goes above each earlier day's entries.
const dayOf = (t) => new Date(t).toDateString();

function dayLabel(day) {
  const d = new Date(day);
  const yesterday = new Date(Date.now() - 86400e3).toDateString();
  if (day === yesterday) return 'Yesterday';
  const opts = { weekday: 'short', month: 'short', day: 'numeric' };
  if (d.getFullYear() !== new Date().getFullYear()) opts.year = 'numeric';
  return d.toLocaleDateString([], opts);
}

function logItem(text, cls, at) {
  const time = new Date(at).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false });
  const li = h('li', {}, h('time', { datetime: new Date(at).toISOString() }, time), h('span', { class: cls }, text));
  li.dataset.day = dayOf(at);
  return li;
}

function dayItem(day) {
  const li = h('li', { class: 'day' }, dayLabel(day));
  li.dataset.day = day;
  return li;
}

function log(text, cls, at = Date.now()) {
  const li = logItem(text, cls, at);
  const list = $('#log');
  const first = list.firstElementChild;
  // Past midnight with the page open: label the entries below with their day
  if (first && !first.classList.contains('day') && first.dataset.day !== li.dataset.day) list.prepend(dayItem(first.dataset.day));
  list.prepend(li);
  trimLog(list);
}

// Saved entries, oldest last
function logEarlier(text, cls, at) {
  const li = logItem(text, cls, at);
  const list = $('#log');
  const last = [...list.children].reverse().find((el) => !el.classList.contains('day'));
  const lastDay = last ? last.dataset.day : dayOf(Date.now());
  if (li.dataset.day !== lastDay) list.append(dayItem(li.dataset.day));
  list.append(li);
}

function trimLog(list) {
  while (list.children.length > 300 || list.lastElementChild?.classList.contains('day')) list.lastElementChild.remove();
}

// For what the panel itself does (live traffic the recorder sees for itself): shown
// here and sent to the recorder, so it's still in the list after a refresh.
function note(text, cls) {
  log(text, cls);
  if (state.connected) state.client.publish(NOTE_TOPIC, JSON.stringify({ v: 1, t: Date.now(), text, cls: cls || '' }), { qos: 1 });
}

function ago(t) {
  if (!t) return '';
  const s = Math.round((Date.now() - t) / 1000);
  if (s < 60) return 'just now';
  if (s < 3600) return `${Math.round(s / 60)} min ago`;
  return new Date(t).toLocaleString();
}

// By login or by device id (they differ for devices that joined with an invite)
function deviceLabel(id) {
  const d = state.devices.get(id);
  if (d) return d.name;
  for (const [login, s] of state.status) {
    if (s.id === id) return state.devices.get(login)?.name || s.name || id;
  }
  return state.status.get(id)?.name || id;
}

// ---------------------------------------------------------------- invite codes
// The device turns the code into the same key and topic, so only someone with
// the code can find or read the settings. Must match the sketches' LINK section.
function newInviteCode() {
  const bytes = crypto.getRandomValues(new Uint8Array(12));
  return Array.from(bytes, (b) => INVITE_ALPHABET[b % 32]).join('');
}

function formatInvite(code) {
  return code.match(/.{1,4}/g).join('-');
}

async function sha256Hex(text) {
  return HL.bytesToHex(new Uint8Array(await crypto.subtle.digest('SHA-256', new TextEncoder().encode(text))));
}

async function enrollIdFor(code) {
  return 'e' + (await sha256Hex('heartlink-invite:' + code)).slice(0, 24);
}

async function inviteKey(code) {
  const base = await crypto.subtle.importKey('raw', new TextEncoder().encode(code), 'PBKDF2', false, ['deriveKey']);
  return crypto.subtle.deriveKey(
    { name: 'PBKDF2', hash: 'SHA-256', salt: new TextEncoder().encode('heartlink-invite-v1'), iterations: INVITE_ITERATIONS },
    base, { name: 'AES-GCM', length: 256 }, false, ['encrypt']);
}

const toBase64 = (bytes) => btoa(String.fromCharCode(...bytes));

async function sealInvite(code, config) {
  const iv = crypto.getRandomValues(new Uint8Array(12));
  const plain = new TextEncoder().encode(JSON.stringify(config));
  const ct = new Uint8Array(await crypto.subtle.encrypt({ name: 'AES-GCM', iv }, await inviteKey(code), plain));
  return JSON.stringify({ v: 1, iv: toBase64(iv), ct: toBase64(ct) });
}

function publishRetained(topic, payload) {
  return new Promise((resolve, reject) => state.client.publish(topic, payload, { qos: 1, retain: true },
    (err) => (err ? reject(err) : resolve())));
}

// ---------------------------------------------------------------- broker
async function start() {
  const token = new URLSearchParams(location.search).get('t');
  try {
    const r = await fetch('/config.json?t=' + encodeURIComponent(token || ''), { cache: 'no-store' });
    // The link changes each time the panel starts, e.g. after the PC restarts
    if (!r.ok) throw new Error(r.status === 403 ? 'this link is out of date. Open the panel with the "Heart Link Admin" shortcut (or admin-panel.ps1).' : 'HTTP ' + r.status);
    state.cfg = await r.json();
  } catch (e) {
    setConn('bad', 'Not connected: ' + e.message);
    $('#groups').replaceChildren(h('p', { class: 'empty' }, 'Open the panel with the "Heart Link Admin" shortcut on the server PC.'));
    return;
  }
  connect();
}

function setConn(kind, text) {
  $('#conn').className = 'conn ' + kind;
  $('#connText').textContent = text;
}

function connect() {
  const { cfg } = state;
  const url = `ws://127.0.0.1:${cfg.wsPort}`;
  const client = mqtt.connect(url, {
    username: cfg.adminUser,
    password: cfg.adminPassword,
    clientId: 'heartlink-admin-' + randomHex(4),
    protocolVersion: 4,
    reconnectPeriod: 3000,
    clean: true,
  });
  state.client = client;

  client.on('connect', async () => {
    state.connected = true;
    setConn('ok', `Connected to ${cfg.host}`);
    $('#newGroupBtn').disabled = false;
    client.subscribe([DYNSEC + '/response', 'heartlink/v2/+/+/status', 'heartlink/v2/+/+/msg',
      'heartlink/v2/+/admin/update/+', ...(state.historyDone ? [] : [ACTIVITY_TOPIC])], { qos: 1 });
    try {
      await bootstrap();
    } catch (e) {
      log('Could not give the admin account the right to send test hearts: ' + e.message, 'bad');
    }
    try {
      await refresh();
    } catch (e) {
      toast('Could not read groups: ' + e.message, true);
    }
    state.loaded = true;
    showHistory();
  });
  client.on('close', () => {
    if (state.connected) log('Lost the connection to the broker; retrying', 'bad');
    state.connected = false;
    setConn('bad', 'Not connected to the broker (retrying)');
    $('#newGroupBtn').disabled = true;
  });
  client.on('error', (e) => setConn('bad', 'Broker error: ' + e.message));
  client.on('message', onMessage);
}

// Send dynamic-security commands; resolves with one response per command.
let corrCounter = 0;
function dynsec(commands, { allowErrors = [] } = {}) {
  return new Promise((resolve, reject) => {
    const id = 'adm' + Date.now().toString(36) + (++corrCounter);
    commands.forEach((c, i) => (c.correlationData = `${id}:${i}`));
    const timer = setTimeout(() => {
      state.pending.delete(id);
      reject(new Error('the broker did not answer'));
    }, 8000);
    state.pending.set(id, { resolve, reject, timer, allowErrors, count: commands.length });
    state.client.publish(DYNSEC, JSON.stringify({ commands }), { qos: 1 });
  });
}

function onDynsecResponse(payload) {
  const msg = parseJson(payload, null);
  if (!msg?.responses?.length) return;
  const id = String(msg.responses[0].correlationData || '').split(':')[0];
  const p = state.pending.get(id);
  if (!p) return;
  clearTimeout(p.timer);
  state.pending.delete(id);
  const failed = msg.responses.find((r) => r.error && !p.allowErrors.some((a) => r.error.includes(a)));
  if (failed) p.reject(new Error(`${failed.command}: ${failed.error}`));
  else p.resolve(msg.responses);
}

// Make sure the admin account may publish test hearts and invites, and that the
// login devices use with an invite code exists. Safe to repeat.
async function bootstrap() {
  const adminAcls = [
    { acltype: 'publishClientSend', topic: 'heartlink/v2/#', priority: 0, allow: true },
    { acltype: 'publishClientSend', topic: ENROLL_PREFIX + '#', priority: 0, allow: true },
  ];
  await dynsec([{ command: 'createRole', rolename: ADMIN_ROLE, textname: 'Heart Link admin', acls: adminAcls }],
    { allowErrors: ['already', 'exists'] });
  // A role made by an older panel lacks the invite topic
  const [role] = await dynsec([{ command: 'getRole', rolename: ADMIN_ROLE }]);
  const has = role.data?.role?.acls || [];
  for (const acl of adminAcls) {
    if (!has.some((a) => a.acltype === acl.acltype && a.topic === acl.topic)) {
      await dynsec([{ command: 'addRoleACL', rolename: ADMIN_ROLE, ...acl }], { allowErrors: ['already exists'] });
    }
  }
  // Only add the role if the admin doesn't have it yet: Mosquitto 2.1 answers a
  // repeated addClientRole with "Internal error" rather than "already exists"
  const [admin] = await dynsec([{ command: 'getClient', username: state.cfg.adminUser }]);
  const roles = admin.data?.client?.roles || [];
  if (!roles.some((r) => r.rolename === ADMIN_ROLE)) {
    await dynsec([{ command: 'addClientRole', username: state.cfg.adminUser, rolename: ADMIN_ROLE, priority: 0 }]);
  }
  await bootstrapEnroll();
  await bootstrapViewer();
}

// The view-only login for a Box Home screen: it can read who's in which group,
// their status, and the hearts going by. It can't send, change, or read keys.
async function bootstrapViewer() {
  const { viewerUser: user, viewerPassword: password } = state.cfg;
  if (!user || !password) return;
  const acls = ['heartlink/v2/+/+/status', 'heartlink/v2/+/+/msg', DIRECTORY_TOPIC]
    .map((topic) => ({ acltype: 'subscribePattern', topic, priority: 0, allow: true }));
  await dynsec([{ command: 'createRole', rolename: VIEWER_ROLE, textname: 'Heart Link view-only (Box Home)', acls }],
    { allowErrors: ['already', 'exists'] });
  const passwordId = (await sha256Hex('heartlink-viewer:' + password)).slice(0, 16);
  const [existing] = await dynsec([{ command: 'getClient', username: user }], { allowErrors: ['not found'] });
  const client = existing.data?.client;
  if (!client) {
    await dynsec([{
      command: 'createClient', username: user, password, textname: 'Box Home screens (view only)',
      textdescription: JSON.stringify({ passwordId }), roles: [{ rolename: VIEWER_ROLE, priority: 0 }],
    }]);
  } else if (parseJson(client.textdescription || '{}').passwordId !== passwordId) {
    await dynsec([
      { command: 'setClientPassword', username: user, password },
      { command: 'modifyClient', username: user, textdescription: JSON.stringify({ passwordId }) },
    ]);
  }
  if (client && !(client.roles || []).some((r) => r.rolename === VIEWER_ROLE)) {
    await dynsec([{ command: 'addClientRole', username: user, rolename: VIEWER_ROLE, priority: 0 }]);
  }
  $('#boxBtn').disabled = false;
}

// Groups and device names for Box Home screens (no keys, no invite codes)
async function publishDirectory() {
  const groups = [...state.groups.values()].sort((a, b) => a.name.localeCompare(b.name)).map((g) => ({
    gid: g.gid, name: g.name,
    devices: g.members.map((id) => state.devices.get(id)).filter(Boolean)
      .map((d) => ({ id: d.id, name: d.name, board: d.board || '', invite: !!d.invite })),
  }));
  await publishRetained(DIRECTORY_TOPIC, JSON.stringify({ v: 1, at: new Date().toISOString(), groups }));
}

// The shared login in every sketch (heartlink_server.h). %c is the MQTT client id,
// which the device makes from its invite code: so it can only read its own invite.
async function bootstrapEnroll() {
  const { enrollUser: user, enrollPassword: password } = state.cfg;
  if (!user || !password) return;
  await dynsec([{
    command: 'createRole', rolename: ENROLL_ROLE, textname: 'Heart Link invite codes',
    acls: [{ acltype: 'subscribePattern', topic: ENROLL_PREFIX + '%c', priority: 0, allow: true }],
  }], { allowErrors: ['already', 'exists'] });
  const passwordId = (await sha256Hex('heartlink-enroll:' + password)).slice(0, 16);
  const [existing] = await dynsec([{ command: 'getClient', username: user }], { allowErrors: ['not found'] });
  const client = existing.data?.client;
  if (!client) {
    await dynsec([{
      command: 'createClient', username: user, password, textname: 'Devices joining with an invite code',
      textdescription: JSON.stringify({ passwordId }), roles: [{ rolename: ENROLL_ROLE, priority: 0 }],
    }]);
  } else if (parseJson(client.textdescription || '{}').passwordId !== passwordId) {
    // setup-server.ps1 made a new password (or the account was made by hand)
    await dynsec([
      { command: 'setClientPassword', username: user, password },
      { command: 'modifyClient', username: user, textdescription: JSON.stringify({ passwordId }) },
    ]);
  }
  if (client && !(client.roles || []).some((r) => r.rolename === ENROLL_ROLE)) {
    await dynsec([{ command: 'addClientRole', username: user, rolename: ENROLL_ROLE, priority: 0 }]);
  }
}

async function refresh() {
  const [groupsResp, clientsResp] = await dynsec([
    { command: 'listGroups', verbose: true, count: -1, offset: 0 },
    { command: 'listClients', verbose: true, count: -1, offset: 0 },
  ]);
  state.groups.clear();
  state.devices.clear();
  for (const g of groupsResp.data?.groups || []) {
    if (!g.groupname.startsWith(GROUP_PREFIX)) continue;
    const gid = g.groupname.slice(GROUP_PREFIX.length);
    const meta = parseJson(g.textdescription || '{}');
    // (members are filled in from listClients below: listGroups leaves them out)
    state.groups.set(gid, { gid, name: g.textname || gid, key: meta.key, created: meta.created, members: [] });
  }
  for (const c of clientsResp.data?.clients || []) {
    const group = (c.groups || []).find((g) => g.groupname.startsWith(GROUP_PREFIX));
    if (!group) continue;
    const meta = parseJson(c.textdescription || '{}');
    const gid = group.groupname.slice(GROUP_PREFIX.length);
    state.devices.set(c.username, {
      id: c.username, name: c.textname || c.username, board: meta.board || '', gid, invite: meta.invite || null,
    });
    state.groups.get(gid)?.members.push(c.username);
  }
  render();
  for (const d of state.devices.values()) if (d.invite && state.status.has(d.id)) claimInvite(d);
  publishDirectory().catch((e) => log('Could not update the list for Box Home screens: ' + e.message, 'bad'));
}

// ---------------------------------------------------------------- live traffic
function onMessage(topic, payload, packet) {
  if (topic === DYNSEC + '/response') return onDynsecResponse(payload.toString());
  if (topic === ACTIVITY_TOPIC) return packet?.retain && onHistory(payload);
  if (topic === NOTE_TOPIC) return;
  const parts = topic.split('/'); // heartlink/v2/<gid>/<device>/<status|msg>
  if (parts.length === 6 && parts[3] === 'admin' && parts[4] === 'update') return onOffer(parts[2], parts[5], payload);
  if (parts.length !== 5) return;
  const [, , gid, dev, kind] = parts;
  if (kind === 'status') return onStatus(gid, dev, payload);
  if (kind === 'msg') return onHeartMsg(gid, dev, payload);
}

function onStatus(gid, dev, payload) {
  if (!payload.length) { state.status.delete(dev); render(); return; }
  const s = parseJson(payload.toString(), null);
  if (!s) return;
  const prev = state.status.get(dev);
  state.status.set(dev, { ...s, at: Date.now() });
  if (prev && prev.online !== s.online) log(`${s.name || dev} is ${s.online ? 'online' : 'offline'}`);
  const d = state.devices.get(dev);
  if (d?.invite) claimInvite(d);
  render();
}

// A device that joined with an invite code has used it up: remove its settings
// from the server, and remember which board it is.
const claiming = new Set();
async function claimInvite(d) {
  if (claiming.has(d.id)) return;
  claiming.add(d.id);
  try {
    await publishRetained(ENROLL_PREFIX + d.invite.enroll, '');
    const s = state.status.get(d.id) || {};
    await dynsec([{
      command: 'modifyClient', username: d.id,
      textdescription: JSON.stringify({ board: s.board || '', joined: new Date().toISOString() }),
    }]);
    d.invite = null;
    d.board = s.board || '';
    note(`${d.name} joined with its invite code`);
    render();
    publishDirectory().catch(() => {});
  } catch (e) {
    log(`Could not finish ${d.name}'s invite: ${e.message}`, 'bad');
  } finally {
    claiming.delete(d.id);
  }
}

async function onHeartMsg(gid, dev, payload) {
  const line = await describeHeartMsg(gid, dev, new Uint8Array(payload));
  if (line) log(...line);
}

// [text, class] for the activity list, or null for messages it leaves out
async function describeHeartMsg(gid, dev, bytes) {
  const m = HL.decode(bytes);
  if (!m) return [`Unreadable message from ${dev}`, 'bad'];
  if (m.from === HL.ADMIN_MAC) return null; // our own test heart, already logged
  const group = state.groups.get(gid);
  const valid = group?.key ? await HL.verify(bytes, group.key) : false;
  const from = m.name || deviceLabel(dev);
  const where = group ? ` (${group.name})` : '';
  const bad = valid ? '' : ' - bad signature!';
  if (m.kind === HL.KIND.HEART) return [`♥ ${from} sent heart #${m.seq}${where}${bad}`, valid ? '' : 'bad'];
  if (m.kind === HL.KIND.GOT_IT) {
    const to = m.to === HL.ADMIN_MAC ? 'your test heart' : `heart #${m.seq} from ${deviceLabel('hl' + m.to.replace(/:/g, ''))}`;
    return [`✓ ${from} got ${to}${bad}`, valid ? '' : 'bad'];
  }
  return null;
}

// ---------------------------------------------------------------- saved activity
// A recorder next to the broker keeps what happened while no panel was open, and
// publishes the latest entries, retained, newest first:
//   { v: 1, entries: [ { t: <ms>, k: 'm', gid, dev, p: <message, base64> }   a heart or "got it"
//                      { t, k: 's', gid, dev, name, on: true|false }         online / offline
//                      { t, k: 'n', text, cls } ] }                          the panel's own note
// A note goes to the recorder as { v: 1, t, text, cls } on heartlink/v2/activity/note.
// The panel shows them once, under what it has seen live since it opened: what
// arrives later, it sees live too. So only the retained copy, which comes as soon
// as the panel subscribes, counts: a later one would repeat what's already shown.
function onHistory(payload) {
  if (state.historyDone || !payload.length) return;
  const data = parseJson(payload.toString(), null);
  if (!Array.isArray(data?.entries)) return;
  state.history = data.entries;
  showHistory();
}

async function showHistory() {
  if (state.historyDone || !state.loaded) return;
  // Groups are read by now, and the retained copy (if there is a recorder) came before them
  state.historyDone = true;
  state.client.unsubscribe(ACTIVITY_TOPIC);
  if (!state.history) return;
  const entries = state.history;
  state.history = null;
  const lines = [];
  for (const e of entries) {
    const t = Number(e.t);
    if (!t) continue;
    let line = null;
    if (e.k === 'n' && e.text) line = [String(e.text), e.cls === 'bad' ? 'bad' : ''];
    else if (e.k === 's') line = [`${e.name || deviceLabel(e.dev)} is ${e.on ? 'online' : 'offline'}`, ''];
    else if (e.k === 'm' && e.p) {
      try { line = await describeHeartMsg(e.gid, e.dev, Uint8Array.from(atob(e.p), (c) => c.charCodeAt(0))); } catch { line = null; }
    }
    if (line) lines.push([...line, t]);
  }
  const list = $('#log');
  for (const [text, cls, t] of lines) {
    if (list.children.length >= 300) break;
    logEarlier(text, cls, t);
  }
}

// ---------------------------------------------------------------- rendering
function render() {
  const box = $('#groups');
  if (!state.connected && !state.groups.size) return;
  if (!state.groups.size) {
    box.replaceChildren(h('p', { class: 'empty' }, 'No groups yet. Create one, then add devices to it.'));
    return;
  }
  const cards = [...state.groups.values()]
    .sort((a, b) => a.name.localeCompare(b.name))
    .map(renderGroup);
  box.replaceChildren(...cards);
}

function renderGroup(g) {
  const members = g.members.map((id) => state.devices.get(id) || { id, name: id, board: '' });
  const online = members.filter((d) => state.status.get(d.id)?.online).length;
  const rows = members.map((d) => {
    const s = state.status.get(d.id);
    const pending = d.invite && !s;
    const cls = pending ? 'invite' : !s ? 'never' : s.online ? 'online' : 'offline';
    const label = pending ? 'Invite not used yet'
      : !s ? 'Not connected yet' : s.online ? 'Online' : `Offline${s.at ? ' (seen ' + ago(s.at) + ')' : ''}`;
    const board = s?.board || d.board;
    // data-label: the column name, shown beside the value when the table
    // turns into one card per device on a phone (see style.css)
    return h('tr', {},
      h('td', { class: 'm-name' }, h('strong', {}, d.name)),
      h('td', { class: 'm-board', 'data-label': 'Board' }, board ? boardName(board) : '-'),
      h('td', { class: 'm-fw', 'data-label': 'Firmware' }, s?.fw || '-', s?.update && h('div', { class: 'fw-note' }, s.update)),
      h('td', { class: 'm-state' }, h('span', { class: 'state ' + cls }, h('span', { class: 'dot' }), label)),
      h('td', { class: 'm-id mono', 'data-label': pending ? 'Invite code' : 'Device id' },
        pending ? formatInvite(d.invite.code) : s?.id || d.id),
      h('td', { class: 'm-actions right' },
        pending && h('button', { class: 'ghost small', onclick: () => showGiftCards(g, [d]) }, 'Gift card'),
        h('button', { class: 'ghost small danger', onclick: () => removeDevice(g, d) }, pending ? 'Cancel' : 'Remove')));
  });
  return h('article', { class: 'group' },
    h('div', { class: 'group-head' },
      h('div', { class: 'group-title' },
        h('h2', {}, g.name),
        h('span', { class: 'group-meta' },
          `${members.length} device${members.length === 1 ? '' : 's'}, ${online} online · id `,
          h('span', { class: 'mono' }, g.gid)),
        ...offersFor(g.gid).map(([board, o]) => h('span', { class: 'group-offer' },
          `Firmware ${o.version} offered to ${boardName(board)} devices `,
          h('button', { class: 'ghost small', onclick: () => withdrawOffer(g, board) }, 'Stop offering')))),
      h('div', { class: 'group-actions' },
        USB_OK && h('button', { class: 'primary small', onclick: () => openWizard(g) }, 'Add device'),
        h('button', { class: USB_OK ? 'small' : 'primary small', onclick: () => openInvite(g) }, 'Invite devices'),
        h('button', { class: 'small', onclick: () => sendTestHeart(g), disabled: !members.length }, 'Send test heart'),
        h('button', { class: 'small', onclick: () => openUpdate(g), disabled: !members.length }, 'Update firmware'),
        h('button', { class: 'ghost small danger', onclick: () => deleteGroup(g) }, 'Delete group'))),
    members.length
      ? h('table', { class: 'members' },
          h('thead', {}, h('tr', {}, h('th', {}, 'Name'), h('th', {}, 'Board'), h('th', {}, 'Firmware'), h('th', {}, 'Status'), h('th', {}, 'Device id / invite code'), h('th', {}))),
          h('tbody', {}, rows))
      : h('p', { class: 'no-members' },
          USB_OK ? 'No devices yet. Plug one in and choose "Add device", or "Invite devices" for devices you give away.'
            : 'No devices yet. Choose "Invite devices" to make invite codes, or add devices over USB from a computer.'));
}

// ---------------------------------------------------------------- actions
function confirmAction(title, text, okLabel = 'Delete') {
  const d = $('#confirmDialog');
  $('#confirmTitle').textContent = title;
  $('#confirmText').textContent = text;
  $('#confirmOk').textContent = okLabel;
  d.returnValue = '';
  d.showModal();
  return new Promise((res) => d.addEventListener('close', () => res(d.returnValue === 'ok'), { once: true }));
}

async function createGroup(name) {
  const gid = randomHex(4);
  const key = randomHex(32);
  await dynsec([
    {
      command: 'createRole', rolename: ROLE_PREFIX + gid, textname: `Heart Link group ${name}`,
      acls: [
        { acltype: 'subscribePattern', topic: `heartlink/v2/${gid}/#`, priority: 0, allow: true },
        // %u = the device's own username: a device can only send as itself
        { acltype: 'publishClientSend', topic: `heartlink/v2/${gid}/%u/#`, priority: 0, allow: true },
      ],
    },
    {
      command: 'createGroup', groupname: GROUP_PREFIX + gid, textname: name,
      textdescription: JSON.stringify({ key, created: new Date().toISOString() }),
      roles: [{ rolename: ROLE_PREFIX + gid, priority: 0 }],
    },
  ]);
  note(`Created group "${name}"`);
  await refresh();
}

async function clearStatus(gid, deviceId) {
  // Remove the retained status so the device stops showing up
  state.client.publish(`heartlink/v2/${gid}/${deviceId}/status`, '', { qos: 1, retain: true });
  state.status.delete(deviceId);
}

async function clearInvite(d) {
  if (d.invite?.enroll) await publishRetained(ENROLL_PREFIX + d.invite.enroll, '');
}

async function removeDevice(g, d) {
  const pending = d.invite && !state.status.has(d.id);
  const ok = pending
    ? await confirmAction(`Cancel ${d.name}'s invite?`,
      `The invite code ${formatInvite(d.invite.code)} will stop working.`, 'Cancel invite')
    : await confirmAction(`Remove ${d.name}?`,
      `${d.name} will be disconnected and can no longer send or receive hearts over the internet. ` +
      `To use it again, add it to a group with "Add device" or "Invite devices".`, 'Remove');
  if (!ok) return;
  try {
    await dynsec([{ command: 'deleteClient', username: d.id }]);
    await clearInvite(d);
    await clearStatus(g.gid, d.id);
    note(`Removed ${d.name} from "${g.name}"`);
    await refresh();
  } catch (e) { toast('Could not remove: ' + e.message, true); }
}

async function deleteGroup(g) {
  if (!await confirmAction(`Delete "${g.name}"?`,
    `All ${g.members.length} device(s) in it will be removed and disconnected. This can't be undone.`)) return;
  try {
    const cmds = g.members.map((id) => ({ command: 'deleteClient', username: id }));
    cmds.push({ command: 'deleteGroup', groupname: GROUP_PREFIX + g.gid }, { command: 'deleteRole', rolename: ROLE_PREFIX + g.gid });
    await dynsec(cmds, { allowErrors: ['not found'] });
    for (const id of g.members) {
      const d = state.devices.get(id);
      if (d) await clearInvite(d);
      await clearStatus(g.gid, id);
    }
    for (const [board] of offersFor(g.gid)) await clearOffer(g.gid, board);
    note(`Deleted group "${g.name}"`);
    await refresh();
  } catch (e) { toast('Could not delete: ' + e.message, true); }
}

async function sendTestHeart(g) {
  if (!g.key) return toast('This group has no key', true);
  // Counter: tenths of a second since 2023-11-14, so it always increases
  const counter = Math.floor((Date.now() - 1.7e12) / 100);
  const msg = await HL.encode({
    kind: HL.KIND.HEART, group: g.gid, from: HL.ADMIN_MAC, counter,
    seq: Math.floor(Math.random() * 65536), name: 'Admin',
  }, g.key);
  state.client.publish(`heartlink/v2/${g.gid}/admin/msg`, msg, { qos: 1 });
  note(`♥ You sent a test heart to "${g.name}"`);
  toast('Test heart sent');
}

// ---------------------------------------------------------------- firmware updates
// Pushes a firmware file to a group's devices through the broker, so devices in
// other homes update without a USB cable. The file and a small offer are both
// retained, so a device that's off now updates when it next connects. A device
// fetches the file only if it's offered a version it isn't running, checks its
// SHA-256 and the board marker in it, installs it, and goes back to its old
// version if the new one can't reach the server. See "Firmware updates" in the
// sketch.
const FW_FIRST_REMOTE = '2.4.0';   // the first firmware that can update itself
const FW_MAX_SIZE = 0x300000;      // one app slot in "16M Flash (3MB APP/9.9MB FATFS)"

const boardName = (b) => (b === 'amoled' ? 'AMOLED' : b === 'stick' ? 'Stick' : b === 'sticky' ? 'Sticky' : b);

function fwTopics(gid, board) {
  return { offer: `heartlink/v2/${gid}/admin/update/${board}`, image: `heartlink/v2/${gid}/admin/firmware/${board}` };
}

function offersFor(gid) {
  return [...state.offers].filter(([k]) => k.startsWith(gid + '/')).map(([k, o]) => [k.slice(gid.length + 1), o]);
}

function onOffer(gid, board, payload) {
  const o = payload.length ? parseJson(payload.toString(), null) : null;
  if (o) state.offers.set(`${gid}/${board}`, o);
  else state.offers.delete(`${gid}/${board}`);
  render();
}

// -1, 0 or 1, comparing "2.3.0"-style versions number by number
function compareVersions(a, b) {
  const pa = String(a).split(/[.-]/), pb = String(b).split(/[.-]/);
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const x = parseInt(pa[i] || '0', 10) || 0, y = parseInt(pb[i] || '0', 10) || 0;
    if (x !== y) return x < y ? -1 : 1;
  }
  return 0;
}

// Checks a file from Arduino's "Export Compiled Binary" and reads its board and
// version from the sketch's FW_MARKER
async function readFirmware(file) {
  const bytes = new Uint8Array(await file.arrayBuffer());
  const u32 = (at) => new DataView(bytes.buffer).getUint32(at, true);
  if (bytes.length < 256 || bytes[0] !== 0xE9) throw new Error("that isn't an ESP32 firmware file");
  // The app description (magic ABCD5432) follows the first segment header; the
  // boot loader and the "merged" file start differently
  if (u32(32) !== 0xABCD5432) throw new Error('choose heart_link_amoled.ino.bin, not the bootloader, partitions or merged file');
  if (bytes[12] !== 9 || bytes[13] !== 0) throw new Error('this firmware is not for an ESP32-S3');
  const text = new TextDecoder('latin1').decode(bytes);
  const m = /HLFW:([a-z0-9_-]{1,15}):([0-9A-Za-z._+-]{1,15}):/.exec(text);
  if (!m) throw new Error('no Heart Link marker in it: is it built from a sketch with remote updates (2.4.0 or later)?');
  if (bytes.length > FW_MAX_SIZE) throw new Error(`it's ${(bytes.length / 1048576).toFixed(2)} MB: too big for the device's update space (3 MB)`);
  const sha256 = HL.bytesToHex(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes)));
  return { bytes, board: m[1], version: m[2], size: bytes.length, sha256 };
}

function openUpdate(group) {
  state.update = { group, fw: null };
  $('#updateGroupName').textContent = group.name;
  $('#updateFile').value = '';
  $('#updateInfo').replaceChildren();
  $('#updatePush').disabled = true;
  renderUpdateDevices();
  $('#updateDialog').showModal();
}

function renderUpdateDevices() {
  const { group, fw } = state.update;
  const rows = group.members.map((id) => {
    const d = state.devices.get(id) || { id, name: id };
    const s = state.status.get(id);
    const board = s?.board || d.board;
    let what;
    if (!s?.fw) what = 'Not connected yet: updates once it connects with 2.4.0 or later';
    else if (compareVersions(s.fw, FW_FIRST_REMOTE) < 0) what = `On ${s.fw}: needs one update over USB first`;
    else if (fw && board && board !== fw.board) what = `On ${s.fw}: a different board, not affected`;
    else if (fw && s.fw === fw.version) what = `Already on ${s.fw}`;
    else if (fw) what = `${s.fw} → ${fw.version}${compareVersions(fw.version, s.fw) < 0 ? ' (older!)' : ''}${s.online ? '' : ', when it next connects'}`;
    else what = `On ${s.fw}`;
    return h('li', {}, h('strong', {}, d.name), ' · ', what);
  });
  $('#updateDevices').replaceChildren(...rows);
}

async function chooseFirmware() {
  const file = $('#updateFile').files[0];
  state.update.fw = null;
  $('#updatePush').disabled = true;
  if (!file) return;
  try {
    const fw = await readFirmware(file);
    state.update.fw = fw;
    const same = offersFor(state.update.group.gid).find(([b, o]) => b === fw.board && o.sha256 === fw.sha256);
    $('#updateInfo').replaceChildren(h('p', {},
      h('strong', {}, `${boardName(fw.board)} firmware ${fw.version}`),
      ` · ${(fw.size / 1048576).toFixed(2)} MB · SHA-256 `, h('span', { class: 'mono' }, fw.sha256.slice(0, 16) + '…')),
      ...(same ? [h('p', { class: 'warn' }, 'This exact file is already offered to this group.')] : []));
    $('#updatePush').disabled = false;
  } catch (e) {
    $('#updateInfo').replaceChildren(h('p', { class: 'warn' }, 'Can’t use this file: ' + e.message));
  }
  renderUpdateDevices();
}

async function pushUpdate() {
  const { group: g, fw } = state.update;
  if (!fw) return;
  $('#updatePush').disabled = true;
  const t = fwTopics(g.gid, fw.board);
  try {
    $('#updateInfo').append(h('p', {}, 'Sending the file to the server…'));
    // The file first, so it's there by the time a device sees the offer
    await publishRetained(t.image, fw.bytes);
    const offer = { v: 1, id: randomHex(8), version: fw.version, board: fw.board, size: fw.size, sha256: fw.sha256,
      at: new Date().toISOString() };
    await publishRetained(t.offer, JSON.stringify(offer));
    note(`Offered firmware ${fw.version} to the ${boardName(fw.board)} devices in "${g.name}"`);
    toast('Update sent. Devices show their progress in the Firmware column.');
    $('#updateDialog').close();
  } catch (e) {
    toast('Could not send the update: ' + e.message, true);
    $('#updatePush').disabled = false;
  }
}

async function clearOffer(gid, board) {
  const t = fwTopics(gid, board);
  await publishRetained(t.offer, '');
  await publishRetained(t.image, '');
}

async function withdrawOffer(g, board) {
  const o = state.offers.get(`${g.gid}/${board}`);
  if (!await confirmAction(`Stop offering ${o?.version || 'the update'}?`,
    'Devices that haven’t updated yet won’t. Devices that already did keep the new version. ' +
    'This also frees the space the file takes on the server.', 'Stop offering')) return;
  try {
    await clearOffer(g.gid, board);
    note(`Stopped offering firmware ${o?.version || ''} in "${g.name}"`);
  } catch (e) { toast('Could not stop it: ' + e.message, true); }
}

// ---------------------------------------------------------------- USB device link (Web Serial)
// Line protocol (see the sketches' PROVISIONING section):
//   panel: "HL HELLO"            device: "HL DEVICE {json}"
//   panel: "HL CONFIG <base64>"  device: "HL OK" or "HL ERROR <reason>", then restarts
class DeviceLink {
  constructor(port) {
    this.port = port;
    this.lines = [];
    this.waiters = [];
    this.buffer = '';
  }

  async open() {
    await this.port.open({ baudRate: 115200, bufferSize: 8192 });
    try { await this.port.setSignals({ dataTerminalReady: true, requestToSend: false }); } catch { /* not all ports */ }
    this.reader = this.port.readable.getReader();
    this.writer = this.port.writable.getWriter();
    this.readLoop();
  }

  async readLoop() {
    const decoder = new TextDecoder();
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        this.buffer += decoder.decode(value, { stream: true });
        let nl;
        while ((nl = this.buffer.indexOf('\n')) >= 0) {
          const line = this.buffer.slice(0, nl).replace(/\r$/, '');
          this.buffer = this.buffer.slice(nl + 1);
          if (line.startsWith('HL ')) this.onLine(line);
        }
      }
    } catch { /* port closed or unplugged */ }
  }

  onLine(line) {
    const w = this.waiters.findIndex((x) => x.test(line));
    if (w >= 0) this.waiters.splice(w, 1)[0].resolve(line);
  }

  waitFor(test, ms) {
    return new Promise((resolve, reject) => {
      const waiter = { test, resolve };
      this.waiters.push(waiter);
      setTimeout(() => {
        const i = this.waiters.indexOf(waiter);
        if (i >= 0) { this.waiters.splice(i, 1); reject(new Error('the device did not answer')); }
      }, ms);
    });
  }

  async write(text) {
    // Small pieces, so the device's receive buffer never overflows
    const bytes = new TextEncoder().encode(text);
    for (let i = 0; i < bytes.length; i += 128) {
      await this.writer.write(bytes.subarray(i, i + 128));
      await new Promise((r) => setTimeout(r, 15));
    }
  }

  async hello() {
    const reply = this.waitFor((l) => l.startsWith('HL DEVICE '), 12000);
    let answered = false;
    reply.then(() => (answered = true), () => (answered = true));
    // Ask repeatedly: the device may be restarting after the port opened
    (async () => { while (!answered) { await this.write('HL HELLO\n'); await new Promise((r) => setTimeout(r, 700)); } })();
    return parseJson((await reply).slice('HL DEVICE '.length), null);
  }

  async sendConfig(config) {
    const json = JSON.stringify(config);
    const b64 = btoa(String.fromCharCode(...new TextEncoder().encode(json)));
    const reply = this.waitFor((l) => l === 'HL OK' || l.startsWith('HL ERROR'), 15000);
    await this.write(`HL CONFIG ${b64}\n`);
    const line = await reply;
    if (line !== 'HL OK') throw new Error(line.slice(3));
  }

  async close() {
    try { await this.reader?.cancel(); } catch {}
    try { this.reader?.releaseLock(); } catch {}
    try { this.writer?.releaseLock(); } catch {}
    try { await this.port.close(); } catch {}
  }
}

// ---------------------------------------------------------------- add-device wizard
function setStep(id) {
  const order = ['stepConnect', 'stepDetails', 'stepSetup'];
  const idx = order.indexOf(id);
  order.forEach((s, i) => { $('#' + s).className = 'step' + (i < idx ? ' done' : i === idx ? ' current' : ''); });
}

function wifiRow(ssid = '', pass = '') {
  const row = h('div', { class: 'wifi-row' },
    h('input', { placeholder: 'Network name', value: ssid, maxlength: 32, 'aria-label': 'Wi-Fi network name' }),
    h('input', { placeholder: 'Password', value: pass, maxlength: 63, 'aria-label': 'Wi-Fi password' }),
    h('button', { type: 'button', class: 'ghost small', onclick: () => row.remove() }, 'Remove'));
  return row;
}

function openWizard(group) {
  if (!('serial' in navigator)) {
    $('#serialUnsupported').hidden = false;
    $('#connectBtn').disabled = true;
  }
  state.wizard = { group, link: null, device: null, busy: false };
  $('#wizGroupName').textContent = group.name;
  $('#connectStatus').textContent = '';
  $('#devInfo').replaceChildren();
  $('#devName').value = '';
  $('#devHost').value = state.cfg.host;
  $('#wifiRows').replaceChildren();
  $('#progress').replaceChildren();
  $('#setupBtn').disabled = true;
  setStep('stepConnect');
  $('#deviceDialog').showModal();
}

async function closeWizard() {
  const w = state.wizard;
  if (w?.busy) return;
  state.wizard = null;
  $('#deviceDialog').close();
  await w?.link?.close();
}

async function wizardConnect() {
  const w = state.wizard;
  try {
    const port = await navigator.serial.requestPort();
    await w.link?.close();
    w.link = new DeviceLink(port);
    $('#connectStatus').textContent = 'Talking to the device…';
    await w.link.open();
    const dev = await w.link.hello();
    if (!dev?.id) throw new Error('this does not look like a Heart Link device (v2 firmware)');
    w.device = dev;
    const current = dev.group ? (state.groups.get(dev.group)?.name || dev.group) : 'not set up';
    $('#devInfo').replaceChildren(
      h('dt', {}, 'Device id'), h('dd', { class: 'mono' }, dev.id),
      h('dt', {}, 'Board'), h('dd', {}, boardName(dev.board) || 'Stick'),
      h('dt', {}, 'Firmware'), h('dd', {}, dev.fw || '?'),
      h('dt', {}, 'Currently in'), h('dd', {}, current),
      h('dt', {}, 'Wi-Fi networks'), h('dd', {}, String(dev.wifiCount ?? 0)));
    $('#devName').value = dev.name || '';
    $('#connectStatus').textContent = 'Connected.';
    setStep('stepDetails');
    $('#setupBtn').disabled = false;
    $('#devName').focus();
  } catch (e) {
    if (e.name === 'NotFoundError') return; // the person closed the port chooser
    // Windows lets only one program use a serial port at a time
    $('#connectStatus').textContent = e.name === 'NetworkError'
      ? 'The port is in use by another program. Close the Arduino IDE completely (not just its Serial Monitor) ' +
        'and any other tab showing this panel, then try again.'
      : 'Could not connect: ' + e.message;
  }
}

function progress(text) {
  const li = h('li', {}, text);
  $('#progress').append(li);
  return {
    ok: (t) => { li.className = 'ok'; if (t) li.textContent = t; },
    fail: (t) => { li.className = 'fail'; li.textContent = t; },
  };
}

async function wizardSetup() {
  const w = state.wizard;
  const name = $('#devName').value.trim();
  if (!/^[ -~]{1,15}$/.test(name)) return toast('Use 1-15 plain letters, digits or punctuation for the name', true);
  const wifi = [...$('#wifiRows').children]
    .map((r) => ({ s: r.children[0].value.trim(), p: r.children[1].value }))
    .filter((n) => n.s);
  const g = w.group;
  const dev = w.device;
  if (!/^[0-9a-f]{64}$/.test(g.key || '')) return toast('This group has no secret key (was it made outside the panel?). Create a new group.', true);
  w.busy = true;
  $('#setupBtn').disabled = true;
  $('#wizCancel').disabled = true;
  setStep('stepSetup');
  let step;
  try {
    step = progress('Creating the device\'s account on the server');
    const password = randomPassword();
    // Its old login: its id, or one from an invite code
    for (const login of new Set([dev.id, dev.user].filter(Boolean))) {
      await dynsec([{ command: 'deleteClient', username: login }], { allowErrors: ['not found'] });
      if (dev.group && (dev.group !== g.gid || login !== dev.id)) await clearStatus(dev.group, login);
    }
    await dynsec([{
      command: 'createClient', username: dev.id, password, textname: name,
      textdescription: JSON.stringify({ board: dev.board }),
      groups: [{ groupname: GROUP_PREFIX + g.gid, priority: 0 }],
    }]);
    step.ok();

    step = progress('Sending its settings over USB');
    const config = {
      v: 2, name, group: g.gid, groupName: g.name, key: g.key,
      host: $('#devHost').value.trim() || state.cfg.host, port: state.cfg.port, user: dev.id, pass: password, ca: state.cfg.ca,
    };
    if (wifi.length) config.wifi = wifi;
    await w.link.sendConfig(config);
    step.ok('Settings saved on the device; it\'s restarting');

    step = progress('Waiting for it to come online (up to a minute)');
    await refresh();
    const online = await waitFor(() => state.status.get(dev.id)?.online, 60000);
    if (online) step.ok(`${name} is online`);
    else step.ok(wifi.length || dev.wifiCount
      ? 'Not online yet: check its Wi-Fi. It still works by radio with nearby devices.'
      : 'Done. It has no Wi-Fi yet: it will show its Setup page on its screen.');
    note(`Added ${name} to "${g.name}"`);
  } catch (e) {
    step?.fail('Failed: ' + e.message);
  } finally {
    w.busy = false;
    $('#wizCancel').disabled = false;
    $('#setupBtn').disabled = false;
    $('#setupBtn').textContent = 'Set up again';
  }
}

function waitFor(cond, ms) {
  return new Promise((resolve) => {
    const t0 = Date.now();
    const tick = () => {
      if (cond()) return resolve(true);
      if (Date.now() - t0 > ms) return resolve(false);
      setTimeout(tick, 500);
    };
    tick();
  });
}

// ---------------------------------------------------------------- invite devices
// For devices you give away: no USB needed. Each device gets its own login, made
// now, and an invite code. Its settings wait on the server, encrypted with the
// code, until the device's new owner types the code into its Setup page.
function inviteRow(name = '') {
  const row = h('div', { class: 'invite-row' },
    h('input', { placeholder: 'Name, e.g. Sam', value: name, maxlength: 15, 'aria-label': 'Device name' }),
    h('button', { type: 'button', class: 'ghost small', onclick: () => row.remove() }, 'Remove'));
  return row;
}

function openInvite(group) {
  if (!state.cfg.enrollUser) {
    return toast('Run setup-server.ps1 again, then restart the panel: it adds what invite codes need.', true);
  }
  state.inviteGroup = group;
  $('#inviteGroupName').textContent = group.name;
  $('#inviteRows').replaceChildren(inviteRow(), inviteRow());
  $('#inviteCreate').disabled = false;
  $('#inviteDialog').showModal();
  $('#inviteRows input').focus();
}

async function createInvites() {
  const g = state.inviteGroup;
  const names = [...$('#inviteRows').querySelectorAll('input')].map((i) => i.value.trim()).filter(Boolean);
  if (!names.length) return toast('Enter a name for each device', true);
  const bad = names.find((n) => !/^[ -~]{1,15}$/.test(n));
  if (bad) return toast(`"${bad}": use 1-15 plain letters, digits or punctuation`, true);
  if (!/^[0-9a-f]{64}$/.test(g.key || '')) return toast('This group has no secret key. Create a new group.', true);
  $('#inviteCreate').disabled = true;
  const made = [];
  try {
    for (const name of names) {
      const code = newInviteCode();
      const enroll = await enrollIdFor(code);
      const login = 'hi' + randomHex(6);   // like a device id, but "hi" for "invite"
      const password = randomPassword();
      const invite = { code, enroll, created: new Date().toISOString() };
      await dynsec([{
        command: 'createClient', username: login, password, textname: name,
        textdescription: JSON.stringify({ invite }),
        groups: [{ groupname: GROUP_PREFIX + g.gid, priority: 0 }],
      }]);
      const config = {
        v: 2, name, group: g.gid, groupName: g.name, key: g.key,
        host: state.cfg.host, port: state.cfg.port, user: login, pass: password, ca: state.cfg.ca,
      };
      await publishRetained(ENROLL_PREFIX + enroll, await sealInvite(code, config));
      made.push({ id: login, name, invite });
      note(`Made an invite code for ${name} in "${g.name}"`);
    }
  } catch (e) {
    toast('Could not make the invite: ' + e.message, true);
  }
  $('#inviteDialog').close();
  await refresh();
  if (made.length) showGiftCards(g, made);
}

// Cards to print and put in the box, one per device
function showGiftCards(g, devices) {
  const cards = devices.map((d) => h('article', { class: 'gift-card' },
    h('div', { class: 'gift-head' }, h('span', { class: 'logo', 'aria-hidden': 'true' }, '♥'), ' Heart Link'),
    h('p', { class: 'gift-for' }, `For ${d.name}`, h('span', {}, ` · ${g.name}`)),
    h('ol', {},
      h('li', {}, 'Plug in your Heart Link. Its screen shows "Set me up" and a QR code.'),
      h('li', {}, 'Point your phone\'s camera at the QR code and join the network it offers ' +
        '(or join the network named on the screen, with the password shown).'),
      h('li', {}, 'A page opens (or go to 192.168.4.1). Choose your home Wi-Fi, type its password and this code:')),
    h('p', { class: 'gift-code' }, formatInvite(d.invite.code)),
    h('p', { class: 'gift-foot' }, 'It restarts, joins, and shows the other hearts in your group. ' +
      'To change Wi-Fi later, hold the BOOT button for 5 seconds.')));
  $('#giftCards').replaceChildren(...cards);
  $('#giftDialog').showModal();
}

// ---------------------------------------------------------------- wiring
// ---------------------------------------------------------------- Box Home screen
// What a Box Home screen needs to show this panel's groups from anywhere: the
// server's internet address, its certificate authority, and the view-only login.
function boxSettings() {
  const { cfg } = state;
  return JSON.stringify({ v: 1, host: cfg.host, port: cfg.port, user: cfg.viewerUser, pass: cfg.viewerPassword, ca: cfg.ca });
}

function openBox() {
  $('#boxAddress').value = localStorage.getItem(BOX_PREFS_KEY) || 'box-home.local';
  $('#boxCode').value = '';
  $('#boxResult').textContent = '';
  $('#boxSettings').value = boxSettings();
  $('#boxDialog').showModal();
}

async function sendToBox() {
  const address = $('#boxAddress').value.trim().replace(/^https?:\/\//, '').replace(/\/.*$/, '');
  const code = $('#boxCode').value.trim();
  if (!address || !/^\d{6}$/.test(code)) {
    $('#boxResult').textContent = 'Enter the box\'s address and its 6-digit update code.';
    return;
  }
  localStorage.setItem(BOX_PREFS_KEY, address);
  $('#boxSend').disabled = true;
  $('#boxResult').textContent = 'Sending…';
  try {
    const r = await fetch(`http://${address}/heartlink?code=${encodeURIComponent(code)}`, {
      method: 'POST', headers: { 'Content-Type': 'text/plain' }, body: boxSettings(),
    });
    const text = await r.text();
    $('#boxResult').textContent = text;
    if (r.ok) { note(`Sent the Heart Link settings to the Box Home screen at ${address}`); toast('Sent to the box'); }
  } catch (e) {
    $('#boxResult').textContent = `Couldn't reach ${address}. Check the box is on this PC's Wi-Fi with its screen on, ` +
      `or use the copy and paste way below.`;
  } finally {
    $('#boxSend').disabled = false;
  }
}

$('#boxBtn').addEventListener('click', openBox);
$('#boxForm').addEventListener('submit', (e) => { e.preventDefault(); sendToBox(); });
$('#boxCopy').addEventListener('click', async () => {
  await navigator.clipboard.writeText($('#boxSettings').value);
  toast('Copied');
});

$('#newGroupBtn').addEventListener('click', () => {
  $('#groupName').value = '';
  $('#groupDialog').showModal();
});
$('#groupForm').addEventListener('submit', async (e) => {
  e.preventDefault();
  const name = $('#groupName').value.trim();
  if (!name) return;
  $('#groupDialog').close();
  try { await createGroup(name); toast(`Group "${name}" created`); } catch (err) { toast('Could not create: ' + err.message, true); }
});
document.querySelectorAll('[data-close]').forEach((b) => b.addEventListener('click', () => b.closest('dialog').close()));
$('#connectBtn').addEventListener('click', wizardConnect);
$('#setupBtn').addEventListener('click', wizardSetup);
$('#wizCancel').addEventListener('click', closeWizard);
$('#deviceDialog').addEventListener('cancel', (e) => { e.preventDefault(); closeWizard(); });
$('#addWifiBtn').addEventListener('click', () => $('#wifiRows').append(wifiRow()));
$('#clearLogBtn').addEventListener('click', () => $('#log').replaceChildren());
$('#inviteAddBtn').addEventListener('click', () => $('#inviteRows').append(inviteRow()));
$('#inviteForm').addEventListener('submit', (e) => { e.preventDefault(); createInvites(); });
$('#giftPrint').addEventListener('click', () => window.print());
$('#updateFile').addEventListener('change', chooseFirmware);
$('#updateForm').addEventListener('submit', (e) => { e.preventDefault(); pushUpdate(); });
setInterval(() => state.connected && render(), 30000); // keep "seen x min ago" fresh

start();
