// Sigil flasher: detect the connected board, let the person confirm it, optionally back up
// what is on it, then flash sigil-sense (or Rune Link, the dongle firmware for Rune) and check
// the board comes back as that board.
import { ESPLoader, Transport } from './vendor/esptool-js-0.7.1.js';
import { md5hex } from './md5.js';

const CHIP = { 'ESP32': 'esp32', 'ESP32-S3': 'esp32s3', 'ESP32-C5': 'esp32c5' };
const USB_FILTERS = [{ usbVendorId: 0x303a }, { usbVendorId: 0x10c4 }, { usbVendorId: 0x1a86 }, { usbVendorId: 0x0403 }];
const BRIDGE = { 0x303a: 'native USB (Espressif)', 0x10c4: 'CP210x USB-serial', 0x1a86: 'CH34x USB-serial', 0x0403: 'FTDI USB-serial' };
const SETTINGS = { address: 0x9000, size: 0x6000 };   // sigil-sense NVS; stock firmware keeps its own data here
// Manifest entries with "firmware": "rune-link" come from Rune's releases (flasher/add_runelink.py).
const FW_NAME = { 'sigil-sense': 'Sigil', 'rune-link': 'Rune Link' };
const FW_ABOUT = {
  'sigil-sense': 'Sigil (sigil-sense): the passive wardriving firmware.',
  'rune-link': 'Rune Link: the USB dongle that holds your boards\' Bluetooth links for Rune and raises the phone hotspot. The T-Dongle bundle also carries Sigil, and Rune switches between the two.',
};
const fwOf = (b) => b.firmware || 'sigil-sense';
const needFlash = (b) => b.minFlash || 4 * 1024 * 1024;

// Clues in what a board prints while running its current firmware. Only matches are shown,
// never the raw output (stock firmware can print saved Wi-Fi names).
const HINTS = [
  { re: /SquachWatch/i, boards: ['lilygo-t-deck-plus'], why: 'It is running SquachWatch (a T-Deck firmware)' },
  { re: /T-?Deck/i, boards: ['lilygo-t-deck-plus'], why: 'Its firmware mentions the T-Deck' },
  { re: /Scanning Satellite|Searching for Core/i, boards: ['awok-dual-c5-touch-f0'], why: 'It is running the Biscuit node firmware AWOK ships on the second chip' },
  { re: /Biscuit|Crumb/i, boards: ['biscuit-crumb'], why: 'It is running Biscuit firmware' },
  { re: /Locos/i, boards: ['marauder-v8'], why: 'It is running Locos (seen on the Marauder v8)' },
  { re: /WardriveESP|wardrive_bridge/i, boards: ['awok-dual-c5-touch', 'awok-dual-c5-touch-f0', 'lilygo-t-dongle-c5', 'jcmk-c5-wardriver'], why: 'It is running WardriveESP' },
  { re: /T-?Dongle/i, boards: ['lilygo-t-dongle-c5'], why: 'Its firmware mentions the T-Dongle' },
  { re: /Umbravox|Waveshare/i, boards: ['waveshare-c5-touch-35'], why: 'Its firmware mentions Waveshare' },
  { re: /JCMK.{0,12}Wardriver|ESP32DualBandWardriver/i, boards: ['jcmk-c5-wardriver'], why: 'It is running the JCMK Wardriver firmware' },
  { re: /AWOK/i, boards: ['awok-dual-c5-touch', 'awok-dual-c5-touch-f0', 'awok-dual-c5-mini', 'awok-dual-c5-mini-b'], why: 'Its firmware mentions AWOK' },
  { re: /Marauder/i, boards: ['marauder-mini-v3', 'marauder-v8', 'marauder-v6', 'marauder-v4', 'awok-dual-c5-touch', 'awok-dual-c5-mini', 'awok-dual-c5-mini-b'], why: 'It is running ESP32 Marauder', weight: 15 },
];

const $ = (id) => document.getElementById(id);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let manifest = null, port = null, loader = null, transport = null, det = null, choice = null, busy = false;
let firmware = 'sigil-sense';

// ---------- log ----------
function log(msg, cls = '') {
  const el = document.createElement('div');
  if (cls) el.className = cls;
  el.textContent = msg;
  $('log').append(el);
  $('log').scrollTop = $('log').scrollHeight;
}
const terminal = { clean() {}, writeLine: (d) => log(d, 'dim'), write: (d) => log(d, 'dim') };

function step(n) {
  document.querySelectorAll('.step').forEach((s) => s.classList.toggle('active', Number(s.dataset.step) === n));
  document.querySelectorAll('.step').forEach((s) => s.classList.toggle('done', Number(s.dataset.step) < n));
}
function progress(label, done, total) {
  $('progress').hidden = false;
  $('progress-label').textContent = label;
  const pct = total ? Math.min(100, Math.floor((100 * done) / total)) : 0;
  $('progress-bar').style.width = pct + '%';
  $('progress-pct').textContent = pct + '%';
}

// ---------- start ----------
async function init() {
  if (!('serial' in navigator)) {
    $('unsupported').hidden = false;
    $('connect').disabled = true;
    return;
  }
  try {
    const r = await fetch('firmware/manifest.json', { cache: 'no-store' });
    if (!r.ok) throw new Error(r.status);
    manifest = await r.json();
    $('fw-version').textContent = 'firmware ' + manifest.version;
    const links = manifest.boards.filter((b) => fwOf(b) === 'rune-link').length;
    if (manifest.runeLink) $('fw-version').textContent += ' · Rune Link ' + manifest.runeLink;
    log(`Firmware ${manifest.version}: ${manifest.boards.length - links} boards available${links ? `, and Rune Link for ${links}` : ''}.`);
  } catch (e) {
    $('no-firmware').hidden = false;
    $('connect').disabled = true;
    return;
  }
  $('connect').addEventListener('click', () => run(connectAndDetect));
  $('show-all').addEventListener('change', renderChoices);
  $('confirm').addEventListener('change', updateFlashButton);
  $('flash').addEventListener('click', () => run(flash));
  $('cancel').addEventListener('click', () => run(reset));
  $('again').addEventListener('click', () => run(reset));
  step(1);
  if (new URLSearchParams(location.search).has('demo')) demo();
}

// ?demo: shows the Choose / Confirm screens with a made-up board, to check the layout.
// Nothing is connected, so flashing stays off.
function demo() {
  det = { usbVendorId: 0x303a, usbProductId: 0x1001, sigil: null, link: null, chipName: 'ESP32-C5', chip: 'esp32c5',
          desc: 'ESP32-C5 (revision v1.0)', mac: '38:44:BE:00:00:00', flashSize: '8MB', flashBytes: 8 << 20,
          hints: HINTS.filter((h) => h.re.test('Biscuit')) };
  // ?demo=link: a T-Dongle C5 that runs the Rune Link bundle.
  const link = new URLSearchParams(location.search).get('demo') === 'link';
  if (link) Object.assign(det, { hints: [], flashSize: '16MB', flashBytes: 16 << 20, link: { t: 'hello', fw: 'rune-link', board: 'lilygo-t-dongle-c5', ver: '0.5.0', bundle: true } });
  $('d-chip').textContent = det.desc; $('d-mac').textContent = det.mac; $('d-flash').textContent = det.flashSize;
  $('d-usb').textContent = BRIDGE[det.usbVendorId]; $('d-fw').textContent = link ? 'Rune Link 0.5.0 (bundle with Sigil, demo)' : 'Biscuit firmware (demo)';
  $('detected').hidden = false; $('choose').hidden = false;
  firmware = link && firmwares().includes('rune-link') ? 'rune-link' : 'sigil-sense';
  step(3); renderFirmware(); renderChoices();
  $('flash').dataset.demo = '1';
  log('Demo mode: nothing is connected; flashing is off.', 'dim');
}

async function run(fn) {
  if (busy) return;
  busy = true;
  try { await fn(); } catch (e) {
    log('Error: ' + (e && e.message ? e.message : e), 'bad');
    $('error').hidden = false;
    $('error-text').textContent = (e && e.message) || String(e);
  } finally { busy = false; }
}

// ---------- 1-3: connect, listen, read the chip ----------
async function connectAndDetect() {
  $('error').hidden = true;
  port = await navigator.serial.requestPort({ filters: USB_FILTERS });
  const info = port.getInfo();
  det = { usbVendorId: info.usbVendorId, usbProductId: info.usbProductId, sigil: null, link: null, hints: [] };
  step(2);
  log(`Connected: ${BRIDGE[info.usbVendorId] || 'USB serial'} (${hex4(info.usbVendorId)}:${hex4(info.usbProductId)}).`);

  log('Listening to the firmware it runs now...');
  const text = await listen(port, 5000);
  det.sigil = sigilInfo(text);
  det.link = det.sigil ? null : linkHello(text);
  if (det.sigil) log(`It is running Sigil firmware and says it is "${det.sigil.board}" (ID ${det.sigil.id}).`, 'good');
  else if (det.link) log(`It is running Rune Link ${det.link.ver || ''}${det.link.bundle ? ' (the bundle with Sigil)' : ''} and says it is "${det.link.board}".`, 'good');
  else {
    for (const h of HINTS) if (h.re.test(text)) { det.hints.push(h); log(h.why + '.'); }
    if (!det.hints.length) log('No firmware we recognise answered (that is normal for many boards).');
  }

  log('Reading the chip (the board restarts into its download mode)...');
  transport = new Transport(port, false);
  loader = new ESPLoader({ transport, baudrate: 921600, romBaudrate: 115200, terminal });
  const desc = await loader.main('default_reset');
  det.chipName = loader.chip.CHIP_NAME;
  det.chip = CHIP[det.chipName];
  det.desc = desc;
  det.mac = (await loader.chip.readMac(loader)).toUpperCase();
  det.flashSize = (await loader.detectFlashSize()) || '';
  det.flashBytes = parseSize(det.flashSize);
  $('d-chip').textContent = desc || det.chipName;
  $('d-mac').textContent = det.mac;
  $('d-flash').textContent = det.flashSize || 'unknown';
  $('d-usb').textContent = BRIDGE[det.usbVendorId] || hex4(det.usbVendorId);
  $('d-fw').textContent = det.link ? `Rune Link ${det.link.ver || ''}${det.link.bundle ? ' (bundle with Sigil)' : ''}`
    : det.sigil ? `Sigil (${det.sigil.board})` : det.hints.length ? det.hints[0].why.replace(/^It is running /, '') : 'unknown';
  $('detected').hidden = false;
  if (!det.chip) throw new Error(`${det.chipName} is not a chip Sigil supports yet.`);
  step(3);
  const have = firmwares();
  firmware = det.link && have.includes('rune-link') ? 'rune-link' : have[0] || 'sigil-sense';
  renderFirmware();
  renderChoices();
  $('choose').hidden = false;
}

async function listen(p, ms) {
  await p.open({ baudRate: 115200 });
  try { await p.setSignals({ dataTerminalReady: false, requestToSend: false }); } catch {}
  const reader = p.readable.getReader(), writer = p.writable.getWriter();
  const dec = new TextDecoder();
  let text = '';
  const pump = (async () => {
    try { for (;;) { const { value, done } = await reader.read(); if (done) break; text += dec.decode(value, { stream: true }); if (text.length > 200000) text = text.slice(-100000); } } catch {}
  })();
  // `info` for Sigil, the hello for a Rune Link; each ignores the other's.
  const ask = new TextEncoder().encode('\ninfo\n{"c":"hello"}\n');
  for (const t of [700, 2200, 3600]) setTimeout(() => writer.write(ask).catch(() => {}), t);
  await sleep(ms);
  try { await reader.cancel(); } catch {}
  await pump;
  reader.releaseLock();
  writer.releaseLock();
  await p.close();
  return text;
}

function sigilInfo(text) {
  let found = null;
  for (const line of text.split(/\r?\n/)) {
    const m = line.match(/@SIGIL (\{.*\})/);
    if (m) { try { const j = JSON.parse(m[1]); if (j.t === 'info' && j.board) found = j; } catch {} }
  }
  return found;
}
// A Rune Link answers {"c":"hello"} with `@L {"t":"hello","fw":"rune-link","board":...,"bundle":...}`.
function linkHello(text) {
  let found = null;
  for (const line of text.split(/\r?\n/)) {
    const m = line.match(/@L (\{.*\})/);
    if (m) { try { const j = JSON.parse(m[1]); if (j.t === 'hello' && j.fw === 'rune-link' && j.board) found = j; } catch {} }
  }
  return found;
}

// ---------- 4: pick the firmware, suggest boards ----------
// The firmware the manifest has for this chip, Sigil first.
const firmwares = () => ['sigil-sense', 'rune-link'].filter((f) => manifest.boards.some((b) => b.chip === det.chip && fwOf(b) === f));

function renderFirmware() {
  const have = firmwares();
  $('fw-pick').hidden = have.length < 2;
  $('fw-about').textContent = FW_ABOUT[firmware];
  $('fw-buttons').replaceChildren(...have.map((f) => {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = FW_NAME[f];
    b.setAttribute('role', 'radio'); b.setAttribute('aria-checked', String(f === firmware));
    b.addEventListener('click', () => {
      if (busy || $('choose').classList.contains('locked') || f === firmware) return;
      firmware = f; choice = null; renderFirmware(); renderChoices();
    });
    return b;
  }));
}

function rank() {
  const usb = det.usbVendorId === 0x303a ? 'usbjtag' : 'uart';
  return manifest.boards.filter((b) => b.chip === det.chip && fwOf(b) === firmware).map((b) => {
    let score = 0;
    const why = [];
    const same = [b.id, ...(b.hardware || [])];
    if (det.sigil && det.sigil.board === b.id) { score += 100; why.push('Its Sigil firmware says it is this board'); }
    else if (det.sigil && same.includes(det.sigil.board)) { score += 80; why.push(`Its Sigil firmware says it is "${det.sigil.board}"`); }
    if (det.link && b.link && det.link.board === b.link) {
      score += 100; why.push('Its Rune Link firmware says it is this board');
      if (!!det.link.bundle === !!b.bundle) { score += 20; why.push(b.bundle ? 'It runs the bundle now' : 'It runs Rune Link alone now'); }
    }
    for (const h of det.hints) if (h.boards.some((x) => same.includes(x))) { score += h.weight || 30; why.push(h.why); }
    if (b.console === usb) score += 10;
    else { score -= 20; why.push(usb === 'usbjtag' ? 'It is on native USB; this board usually has a USB-serial chip' : 'It has a USB-serial chip; this board usually uses native USB'); }
    if (/generic|devkit/.test(b.id)) score -= 5;
    if (det.flashBytes && det.flashBytes < needFlash(b)) { score -= 50; why.push(`Too little flash (${det.flashSize}) for it`); }
    return { b, score, why };
  }).sort((x, y) => y.score - x.score || x.b.name.localeCompare(y.b.name));
}

function renderChoices() {
  const list = rank();
  const best = list[0] && list[0].score >= 30 ? list[0].b.id : null;
  const showAll = $('show-all').checked;
  const shown = showAll ? list : list.filter((r) => r.score > 0).slice(0, 6);
  $('choices').replaceChildren(...(shown.length ? shown : list).map((r, i) => {
    const lab = document.createElement('label');
    lab.className = 'choice';
    const radio = document.createElement('input');
    radio.type = 'radio'; radio.name = 'board'; radio.value = r.b.id;
    radio.checked = choice ? choice.id === r.b.id : r.b.id === best;
    radio.addEventListener('change', () => { choice = r.b; renderConfirm(); });
    const body = document.createElement('div');
    const title = document.createElement('div');
    title.className = 'choice-title';
    title.textContent = r.b.name;
    if (r.b.id === best) title.append(tag('Best match', 'tag-pink'));
    if (r.b.untested) title.append(tag('Untested', 'tag-warn'));
    const sub = document.createElement('div');
    sub.className = 'choice-sub';
    const parts = fwOf(r.b) === 'rune-link'
      ? [`Rune Link ${r.b.version || ''}`.trim(), r.b.bundle ? 'switchable to Sigil' : 'Rune Link only', r.b.screen ? 'screen' : null].filter(Boolean)
      : [r.b.screen ? 'screen' : 'no screen', r.b.sd ? 'SD card' : null, r.b.gps ? 'GPS' : null, `starts as ${r.b.role === 'off' ? 'standalone' : r.b.role}`].filter(Boolean);
    sub.textContent = parts.join(' · ');
    body.append(title, sub);
    for (const w of r.why) { const d = document.createElement('div'); d.className = 'choice-why'; d.textContent = w; body.append(d); }
    lab.append(radio, body);
    if (radio.checked) choice = r.b;
    return lab;
  }));
  renderConfirm();
}

function tag(text, cls) { const s = document.createElement('span'); s.className = 'tag ' + cls; s.textContent = text; return s; }

// ---------- 5: confirm ----------
function renderConfirm() {
  $('confirm').checked = false;
  if (!choice) { $('confirm-box').hidden = true; updateFlashButton(); return; }
  step(4);
  $('confirm-box').hidden = false;
  $('confirm-name').textContent = choice.name;
  $('c-board').textContent = choice.name;
  $('c-chip').textContent = `${det.chipName}, MAC ${det.mac}`;
  const rl = fwOf(choice) === 'rune-link';
  $('c-fw').textContent = rl ? `Rune Link ${choice.version || ''}` : `Sigil ${manifest.version}`;
  const sameHw = [choice.id, ...(choice.hardware || [])];
  const warn = [];
  if (det.sigil && !sameHw.includes(det.sigil.board)) warn.push(`Its current Sigil firmware says it is "${det.sigil.board}", not this board.`);
  if (det.link && choice.link && det.link.board !== choice.link) warn.push(`Its current Rune Link firmware says it is "${det.link.board}", not this board.`);
  if (choice.untested) warn.push('This board profile has not been tested on real hardware yet. Please report what works and what does not.');
  if (/awok-dual/.test(choice.id)) warn.push('This board has two chips on two USB ports. Flash this one, then plug into the other port and run the flasher again.');
  if (det.flashBytes && det.flashBytes < needFlash(choice)) warn.push(`This chip has only ${det.flashSize} of flash; ${choice.bundle ? 'the bundle' : FW_NAME[fwOf(choice)]} needs ${needFlash(choice) / 1048576} MB.`);
  if (det.link && det.link.bundle && !choice.bundle) warn.push(`It runs the T-Dongle bundle now. ${rl ? 'Rune Link alone' : 'Sigil alone'} replaces it, so it can no longer switch between Rune Link and Sigil. Its pairings stay.`);
  if (det.sigil && rl) warn.push(choice.bundle ? 'It starts as a Rune Link; Rune switches it back to Sigil from its Rune Link page.' : 'Sigil is replaced: it becomes a Rune Link and stops wardriving on its own.');
  $('warnings').replaceChildren(...warn.map((w) => { const d = document.createElement('div'); d.className = 'warn'; d.textContent = w; return d; }));
  $('c-settings').textContent = det.sigil || det.link
    ? `Kept (it already runs ${det.link ? 'Rune Link' : 'Sigil'}, so its settings and Bluetooth pairings stay).`
    : `Cleared (the old firmware's saved data there would confuse ${rl ? 'Rune Link' : 'Sigil'}).`;
  updateFlashButton();
}

function updateFlashButton() {
  const tooSmall = det && choice && det.flashBytes && det.flashBytes < needFlash(choice);
  $('flash').disabled = !(choice && $('confirm').checked && !tooSmall) || !!$('flash').dataset.demo;
}

// ---------- 6: back up, flash, verify ----------
async function flash() {
  const b = choice;
  $('flash').disabled = true; $('cancel').disabled = true;
  $('choose').classList.add('locked');
  step(5);

  if ($('backup').checked) {
    const size = det.flashBytes;
    if (!size) throw new Error('Could not tell the flash size, so the backup cannot be made. Untick "Back up" to flash anyway.');
    log(`Backing up all ${det.flashSize} of flash to this computer...`);
    const t0 = Date.now();
    const data = await loader.readFlash(0, size, (_p, done, total) => progress('Backing up current firmware', done, total));
    const name = `${b.id}-${det.mac.replace(/:/g, '')}-backup-${new Date().toISOString().slice(0, 10)}.bin`;
    download(data, name);
    log(`Backup saved as ${name} (${Math.round((Date.now() - t0) / 1000)} s). Keep it: it is the only way back to the old firmware.`, 'good');
  }

  const files = [];
  for (const f of b.files) {
    const r = await fetch('firmware/' + f.path, { cache: 'no-store' });
    if (!r.ok) throw new Error(`Missing firmware file ${f.path}`);
    const data = new Uint8Array(await r.arrayBuffer());
    const got = await sha256hex(data);
    if (got !== f.sha256) throw new Error(`Firmware file ${f.path} is damaged (checksum mismatch). Run the flasher again to re-download it.`);
    files.push({ data, address: f.address });
  }
  // Stock firmware's saved data is cleared; Sigil and Rune Link share the area (settings, pairings), so it stays.
  if (!det.sigil && !det.link) files.push({ data: new Uint8Array(SETTINGS.size).fill(0xff), address: SETTINGS.address });
  files.sort((x, y) => x.address - y.address);

  log(`Flashing ${b.name}...`);
  await loader.writeFlash({
    fileArray: files, flashMode: 'keep', flashFreq: 'keep', flashSize: 'keep', eraseAll: false, compress: true,
    reportProgress: (i, done, total) => progress(`Writing ${i + 1} of ${files.length}`, done, total),
    calculateMD5Hash: (image) => md5hex(image),
  });
  log('Written and verified.', 'good');

  log('Restarting the board...');
  await loader.after('hard_reset');
  await transport.disconnect();
  loader = null; transport = null;
  progress('Checking the board', 0, 1);
  await sleep(1500);
  let text = null;
  try { text = await listen(port, 6000); } catch (e) {
    log('The board restarted on a new USB connection; it could not be re-checked here (normal for native-USB boards).', 'dim');
  }
  progress('Done', 1, 1);
  step(6);
  $('done').hidden = false;
  if (fwOf(b) === 'rune-link') {
    const hello = text ? linkHello(text) : null;
    if (hello && hello.board === b.link) {
      $('done-text').textContent = `Done. The board restarted as a Rune Link ${hello.ver || ''} and reports itself as "${hello.board}". Plug it into the computer that runs Rune; it shows up on Rune's Rune Link page.`;
      log($('done-text').textContent, 'good');
    } else if (hello) {
      $('done-text').textContent = `Flashed, but the Rune Link reports "${hello.board}". Check you picked the right board.`;
      log($('done-text').textContent, 'bad');
    } else {
      $('done-text').textContent = 'Flashed and verified. Unplug the dongle and plug it into the computer that runs Rune; it starts as a Rune Link and shows up on Rune\'s Rune Link page.';
    }
    return;
  }
  const verdict = text ? sigilInfo(text) : null;
  if (verdict && verdict.board === b.id) {
    $('done-text').textContent = `Done. The board restarted running Sigil and reports itself as "${verdict.board}" (ID ${verdict.id}).`;
    log($('done-text').textContent, 'good');
  } else if (verdict) {
    $('done-text').textContent = `Flashed, but the board reports "${verdict.board}". Check you picked the right board.`;
    log($('done-text').textContent, 'bad');
  } else {
    $('done-text').textContent = 'Flashed and verified. Unplug and replug the board; open its serial port at 115200 to see @SIGIL lines.';
  }
}

async function reset() {
  try { if (loader) await loader.after('hard_reset'); } catch {}
  try { if (transport) await transport.disconnect(); } catch {}
  try { if (port && port.readable) await port.close(); } catch {}
  loader = transport = port = det = choice = null;
  firmware = 'sigil-sense';
  for (const id of ['detected', 'fw-pick', 'choose', 'confirm-box', 'progress', 'done', 'error']) $(id).hidden = true;
  $('choose').classList.remove('locked');
  $('cancel').disabled = false;
  $('show-all').checked = false;
  step(1);
}

// ---------- helpers ----------
function parseSize(s) { const m = /^(\d+)\s*([KM])B$/i.exec(s || ''); return m ? Number(m[1]) * (m[2].toUpperCase() === 'M' ? 1048576 : 1024) : 0; }
function hex4(n) { return n === undefined ? '????' : n.toString(16).padStart(4, '0'); }
async function sha256hex(data) { const h = await crypto.subtle.digest('SHA-256', data); return Array.from(new Uint8Array(h), (x) => x.toString(16).padStart(2, '0')).join(''); }
function download(data, name) {
  const url = URL.createObjectURL(new Blob([data], { type: 'application/octet-stream' }));
  const a = Object.assign(document.createElement('a'), { href: url, download: name });
  document.body.append(a); a.click(); a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 60000);
}

init();
