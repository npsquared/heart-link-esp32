// Heart Link admin panel. Runs in the browser on the server PC (served by
// admin-panel.ps1 at http://localhost). Everything it manages lives in the
// Mosquitto broker:
//   - groups, devices and their passwords: Mosquitto's dynamic-security
//     plugin, driven by JSON commands on $CONTROL/dynamic-security/v1
//   - live device status: heartlink/v2/<group>/<device>/status (retained)
//   - activity: heartlink/v2/<group>/<device>/msg
//   - invites: heartlink/enroll/<enrollment id> (retained, encrypted with the code)
// Devices are set up over USB with Web Serial (Edge / Chrome), or with an
// invite code that the device's owner types into its Wi-Fi setup page.
'use strict';

const DYNSEC = '$CONTROL/dynamic-security/v1';
const GROUP_PREFIX = 'hl-';           // dynsec group  "hl-<gid>"
const ROLE_PREFIX = 'hl-group-';      // dynsec role   "hl-group-<gid>"
const ADMIN_ROLE = 'heartlink-admin'; // lets the admin send test hearts and invites
const ENROLL_ROLE = 'heartlink-enroll';
const ENROLL_PREFIX = 'heartlink/enroll/';
const INVITE_ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'; // no I, L, O, U
const INVITE_ITERATIONS = 10000;

const state = {
  cfg: null,
  client: null,
  connected: false,
  groups: new Map(),   // gid -> { gid, name, key, created, members: [deviceId] }
  devices: new Map(),  // login -> { id, name, board, gid, invite }
  status: new Map(),   // login -> { online, name, board, fw, id, at }
  pending: new Map(),  // dynsec correlation id -> { resolve, reject, timer }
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

function log(text, cls) {
  const time = new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false });
  const li = h('li', {}, h('time', {}, time), h('span', { class: cls }, text));
  const list = $('#log');
  list.prepend(li);
  while (list.children.length > 300) list.lastChild.remove();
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
    client.subscribe([DYNSEC + '/response', 'heartlink/v2/+/+/status', 'heartlink/v2/+/+/msg'], { qos: 1 });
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
}

// ---------------------------------------------------------------- live traffic
function onMessage(topic, payload) {
  if (topic === DYNSEC + '/response') return onDynsecResponse(payload.toString());
  const parts = topic.split('/'); // heartlink/v2/<gid>/<device>/<status|msg>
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
    log(`${d.name} joined with its invite code`);
    render();
  } catch (e) {
    log(`Could not finish ${d.name}'s invite: ${e.message}`, 'bad');
  } finally {
    claiming.delete(d.id);
  }
}

async function onHeartMsg(gid, dev, payload) {
  const bytes = new Uint8Array(payload);
  const m = HL.decode(bytes);
  if (!m) return log(`Unreadable message from ${dev}`, 'bad');
  if (m.from === HL.ADMIN_MAC) return; // our own test heart, already logged
  const group = state.groups.get(gid);
  const valid = group?.key ? await HL.verify(bytes, group.key) : false;
  const from = m.name || deviceLabel(dev);
  const where = group ? ` (${group.name})` : '';
  if (m.kind === HL.KIND.HEART) {
    log(`♥ ${from} sent heart #${m.seq}${where}${valid ? '' : ' - bad signature!'}`, valid ? '' : 'bad');
  } else if (m.kind === HL.KIND.GOT_IT) {
    const to = m.to === HL.ADMIN_MAC ? 'your test heart' : `heart #${m.seq} from ${deviceLabel('hl' + m.to.replace(/:/g, ''))}`;
    log(`✓ ${from} got ${to}${valid ? '' : ' - bad signature!'}`, valid ? '' : 'bad');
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
    return h('tr', {},
      h('td', {}, h('strong', {}, d.name)),
      h('td', {}, board === 'amoled' ? 'AMOLED' : board === 'stick' ? 'Stick' : board || '-'),
      h('td', {}, h('span', { class: 'state ' + cls }, h('span', { class: 'dot' }), label)),
      h('td', { class: 'mono' }, pending ? formatInvite(d.invite.code) : s?.id || d.id),
      h('td', { class: 'right' },
        pending && h('button', { class: 'ghost small', onclick: () => showGiftCards(g, [d]) }, 'Gift card'),
        h('button', { class: 'ghost small danger', onclick: () => removeDevice(g, d) }, pending ? 'Cancel' : 'Remove')));
  });
  return h('article', { class: 'group' },
    h('div', { class: 'group-head' },
      h('div', { class: 'group-title' },
        h('h2', {}, g.name),
        h('span', { class: 'group-meta' },
          `${members.length} device${members.length === 1 ? '' : 's'}, ${online} online · id `,
          h('span', { class: 'mono' }, g.gid))),
      h('div', { class: 'group-actions' },
        h('button', { class: 'primary small', onclick: () => openWizard(g) }, 'Add device'),
        h('button', { class: 'small', onclick: () => openInvite(g) }, 'Invite devices'),
        h('button', { class: 'small', onclick: () => sendTestHeart(g), disabled: !members.length }, 'Send test heart'),
        h('button', { class: 'ghost small danger', onclick: () => deleteGroup(g) }, 'Delete group'))),
    members.length
      ? h('table', { class: 'members' },
          h('thead', {}, h('tr', {}, h('th', {}, 'Name'), h('th', {}, 'Board'), h('th', {}, 'Status'), h('th', {}, 'Device id / invite code'), h('th', {}))),
          h('tbody', {}, rows))
      : h('p', { class: 'no-members' },
          'No devices yet. Plug one in and choose "Add device", or "Invite devices" for devices you give away.'));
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
  log(`Created group "${name}"`);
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
    log(`Removed ${d.name} from "${g.name}"`);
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
    log(`Deleted group "${g.name}"`);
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
  log(`♥ You sent a test heart to "${g.name}"`);
  toast('Test heart sent');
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
    h('label', { class: 'hotspot', title: 'A phone hotspot: the device only uses it when none of its other networks is around' },
      h('input', { type: 'checkbox' }), 'Hotspot'),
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
      h('dt', {}, 'Board'), h('dd', {}, dev.board === 'amoled' ? 'AMOLED' : 'Stick'),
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
    .map((r) => ({ s: r.children[0].value.trim(), p: r.children[1].value, ...(r.querySelector('.hotspot input').checked && { b: true }) }))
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
      : 'Done. It has no Wi-Fi yet: it will show its Wi-Fi setup page on its screen.');
    log(`Added ${name} to "${g.name}"`);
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
// code, until the device's new owner types the code into its Wi-Fi setup page.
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
      log(`Made an invite code for ${name} in "${g.name}"`);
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
      h('li', {}, 'Plug in your Heart Link. Its screen shows "Wi-Fi setup" and a QR code.'),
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
setInterval(() => state.connected && render(), 30000); // keep "seen x min ago" fresh

start();
