#pragma once

// File manager page served by FileTransferServer. Plain HTML/CSS/JS, no build
// step and no external libraries — list/upload/download/mkdir/rename/move/delete.
static const char FILE_MANAGER_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="dark">
<meta name="theme-color" content="#0a0a0a">
<title>yomu file transfer</title>
<style>
:root {
  --bg: #0a0a0a;
  --panel: #141414;
  --lift: #1c1c1c;
  --line: rgba(255,255,255,.08);
  --line2: rgba(255,255,255,.16);
  --ink: #fcfcfc;
  --mute: #9e9e9e;
  --dim: #6c6c6c;
  --accent: #ff7a17;
  --accent-soft: rgba(255,122,23,.16);
  --good: #9ece6a;
  --bad: #f7768e;
  --font: ui-sans-serif, system-ui, -apple-system, "Segoe UI", sans-serif;
  --mono: ui-monospace, "SF Mono", Menlo, Consolas, monospace;
  --r: 16px;
}
* { box-sizing: border-box; }
html, body { margin: 0; min-height: 100%; }
body {
  font-family: var(--font);
  background: var(--bg);
  color: var(--ink);
  padding: 28px 20px 64px;
  -webkit-font-smoothing: antialiased;
}
body::before {
  content: "";
  position: fixed;
  inset: -30% 0 auto 0;
  height: 52vh;
  background: radial-gradient(ellipse at 50% 0%, rgba(255,122,23,.14), transparent 68%);
  pointer-events: none;
}
.wrap { position: relative; max-width: 720px; margin: 0 auto; }
.eyebrow {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 1.6px;
  text-transform: uppercase;
  color: var(--accent);
  margin-bottom: 8px;
}
h1 {
  font-size: 34px;
  font-weight: 500;
  letter-spacing: -0.04em;
  margin: 0 0 22px;
}
#path {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 4px;
  margin-bottom: 16px;
  font-family: var(--mono);
  font-size: 12px;
  color: var(--mute);
}
.crumb {
  background: none;
  border: 0;
  color: var(--mute);
  padding: 2px 6px;
  border-radius: 8px;
  font: inherit;
  cursor: pointer;
}
.crumb:hover { color: var(--ink); background: rgba(255,255,255,.06); }
.crumb.now { color: var(--ink); cursor: default; }
.sep { color: var(--dim); padding: 0 2px; }
#dropZone {
  border: 1px dashed var(--line2);
  border-radius: 22px;
  background: var(--panel);
  padding: 36px 20px;
  text-align: center;
  cursor: pointer;
  margin-bottom: 14px;
  transition: border-color .15s, background .15s, box-shadow .15s;
}
#dropZone:hover { border-color: var(--line2); background: var(--lift); }
#dropZone.dragover {
  border-color: var(--accent);
  background: var(--accent-soft);
  box-shadow: 0 0 0 4px var(--accent-soft);
}
#dropZone.busy { cursor: default; opacity: .72; }
.drop-kicker {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 1.4px;
  text-transform: uppercase;
  color: var(--accent);
  margin-bottom: 8px;
}
.drop-title { font-size: 18px; font-weight: 500; letter-spacing: -0.02em; }
.drop-sub { margin-top: 6px; color: var(--mute); font-size: 13px; }
#fileInput { display: none; }
#toolbar { display: flex; flex-wrap: wrap; gap: 8px; margin: 4px 0 16px; }
button, .btn {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: .8px;
  text-transform: uppercase;
  color: var(--ink);
  background: transparent;
  border: 1px solid var(--line2);
  border-radius: 999px;
  padding: 8px 14px;
  cursor: pointer;
  text-decoration: none;
  display: inline-flex;
  align-items: center;
}
button:hover, .btn:hover { background: rgba(255,255,255,.06); border-color: rgba(255,255,255,.28); }
button.ghost { color: var(--mute); }
button.danger:hover { color: var(--bad); border-color: var(--bad); }
#cancelUpload { display: none; color: var(--accent); border-color: rgba(255,122,23,.4); }
#uploadProgress {
  display: none;
  height: 3px;
  background: var(--line);
  border-radius: 999px;
  overflow: hidden;
  margin: 0 0 14px;
}
#uploadBar {
  display: block;
  height: 100%;
  width: 0;
  background: linear-gradient(90deg, var(--accent), #ffc285);
  transition: width .12s linear;
}
.panel {
  background: var(--panel);
  border: 1px solid var(--line);
  border-radius: var(--r);
  overflow: hidden;
}
.panel-head {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 1.4px;
  text-transform: uppercase;
  color: var(--dim);
  padding: 12px 16px;
  border-bottom: 1px solid var(--line);
}
.row {
  display: grid;
  grid-template-columns: 28px 1fr auto;
  gap: 10px;
  align-items: center;
  padding: 12px 16px;
  border-bottom: 1px solid var(--line);
}
.row:last-child { border-bottom: 0; }
.row:hover { background: rgba(255,255,255,.03); }
.icon { width: 28px; height: 28px; color: var(--mute); display: flex; align-items: center; justify-content: center; }
.icon svg { width: 18px; height: 18px; }
.row.dir .icon { color: var(--accent); }
.meta { min-width: 0; }
.name { font-size: 14px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.row.dir .name { cursor: pointer; }
.row.dir .name:hover { color: var(--accent); }
.sub { font-family: var(--mono); font-size: 11px; color: var(--dim); margin-top: 2px; }
.actions { display: flex; flex-wrap: wrap; gap: 6px; justify-content: flex-end; }
.actions .btn, .actions button { padding: 6px 10px; font-size: 10px; }
.empty { padding: 36px 16px; text-align: center; color: var(--dim); font-size: 13px; }
.setting {
  display: grid;
  grid-template-columns: 1fr auto;
  gap: 12px;
  align-items: center;
  padding: 12px 16px;
}
select {
  font-family: var(--mono);
  font-size: 12px;
  color: var(--ink);
  background: var(--lift);
  border: 1px solid var(--line2);
  border-radius: 999px;
  padding: 8px 12px;
  max-width: 46vw;
}
#status { min-height: 20px; margin-top: 14px; font-size: 13px; color: var(--mute); }
#status.ok { color: var(--good); }
#status.bad { color: var(--bad); }
footer {
  margin-top: 28px;
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: .4px;
  color: var(--dim);
}
@media (max-width: 560px) {
  .row { grid-template-columns: 28px 1fr; }
  .actions { grid-column: 2; }
}
</style>
</head>
<body>
<div class="wrap">
  <div class="eyebrow">file transfer</div>
  <h1>yomu</h1>
  <nav id="path"></nav>
  <div id="dropZone">
    <div class="drop-kicker">upload</div>
    <div class="drop-title">Drop a file</div>
    <div class="drop-sub">.xtc · firmware .bin</div>
  </div>
  <input type="file" id="fileInput" accept=".xtc,.bin">
  <div id="uploadProgress"><span id="uploadBar"></span></div>
  <div id="toolbar">
    <button id="cancelUpload" onclick="cancelUpload()">Cancel</button>
    <button class="ghost" onclick="mkdir()">New folder</button>
    <button class="ghost" onclick="load()">Refresh</button>
  </div>
  <section class="panel">
    <div class="panel-head">Files</div>
    <div id="list"></div>
  </section>
  <section class="panel" style="margin-top:16px">
    <div class="panel-head">Device</div>
    <div class="setting">
      <div class="meta">
        <div class="name">Timezone</div>
        <div class="sub">UTC offset for the clock</div>
      </div>
      <select id="tzSelect"></select>
    </div>
  </section>
  <div id="status"></div>
  <footer id="foot">yomu</footer>
</div>
<script>
let path = "/";
let activeUpload = null;
let activeUploadId = 0;
let activeUploadDir = "/";
let activeUploadName = "";
let retryTimer = null;
let retryResolve = null;
let uploadLocked = false;
let uploadGeneration = 0;
let listGeneration = 0;
// Counted only against attempts that move no bytes. Every chunk is resumable
// from the device's own `received`, so a marginal card costs time, not the
// book: giving up early stranded 48MB transfers half-written.
const MAX_STALLED_ATTEMPTS = 20;
const MAX_COMMIT_ATTEMPTS = 6;
const MAX_UPLOAD_NAME_LEN = 241;
const MIN_CHUNK_BYTES = 32 * 1024;
const CHUNK_ALIGN_BYTES = 4096;
const TARGET_CHUNK_SECS = 1.5;
const MIN_TIMEOUT_MS = 10000;
const DEFAULT_TIMEOUT_MS = 20000;
const MAX_TIMEOUT_MS = 60000;
const ICO_DIR = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><path d="M3 7a2 2 0 012-2h5l2 2h7a2 2 0 012 2v8a2 2 0 01-2 2H5a2 2 0 01-2-2z"/></svg>';
const ICO_FILE = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><path d="M14 3H7a2 2 0 00-2 2v14a2 2 0 002 2h10a2 2 0 002-2V8z"/><path d="M14 3v5h5"/></svg>';

function status(msg, kind) {
  const el = document.getElementById("status");
  el.textContent = msg || "";
  el.className = kind || "";
}

function uploadBusy() { return activeUpload || retryTimer || uploadLocked; }

function resetUploadUi() {
  uploadGeneration++;
  uploadLocked = false;
  activeUpload = null;
  activeUploadId = 0;
  activeUploadName = "";
  if (retryTimer) { clearTimeout(retryTimer); retryTimer = null; }
  // Wake a backoff that is still pending so the upload loop can notice the
  // generation changed and unwind instead of hanging on a dead timer.
  if (retryResolve) { const r = retryResolve; retryResolve = null; r(); }
  const dropZone = document.getElementById("dropZone");
  document.getElementById("uploadProgress").style.display = "none";
  document.getElementById("uploadBar").style.width = "0%";
  document.getElementById("cancelUpload").style.display = "none";
  dropZone.classList.remove("busy");
  dropZone.querySelector(".drop-title").textContent = "Drop a file";
  dropZone.querySelector(".drop-sub").textContent = ".xtc · firmware .bin";
  document.getElementById("fileInput").value = "";
}

function formatSize(bytes) {
  if (bytes < 1024) return bytes + " B";
  const units = ["KB", "MB", "GB"];
  let value = bytes / 1024;
  let i = 0;
  while (value >= 1024 && i < units.length - 1) { value /= 1024; i++; }
  return value.toFixed(value < 10 ? 1 : 0) + " " + units[i];
}

function renderCrumbs() {
  const nav = document.getElementById("path");
  nav.innerHTML = "";
  const addBtn = (label, target) => {
    const b = document.createElement("button");
    b.className = "crumb";
    b.textContent = label;
    b.onclick = () => { path = target; load(); };
    nav.appendChild(b);
  };
  const addSep = () => {
    const s = document.createElement("span");
    s.className = "sep";
    s.textContent = "/";
    nav.appendChild(s);
  };
  if (path === "/") {
    const now = document.createElement("span");
    now.className = "crumb now";
    now.textContent = "/";
    nav.appendChild(now);
    return;
  }
  addBtn("/", "/");
  const parts = path.split("/").filter(Boolean);
  let acc = "";
  parts.forEach((part, i) => {
    addSep();
    acc += "/" + part;
    if (i === parts.length - 1) {
      const now = document.createElement("span");
      now.className = "crumb now";
      now.textContent = part;
      nav.appendChild(now);
    } else {
      addBtn(part, acc);
    }
  });
}

function actionBtn(label, onClick, extra) {
  const b = document.createElement("button");
  b.textContent = label;
  if (extra) b.className = extra;
  b.onclick = onClick;
  return b;
}

function load() {
  const generation = ++listGeneration;
  renderCrumbs();
  const attemptFetch = (attempt) => {
    fetch("/api/files?path=" + encodeURIComponent(path), {cache: "no-store"})
      .then(r => {
        if (!r.ok) {
          return r.text().then(t => {
            let msg = t || ("HTTP " + r.status);
            try { const j = JSON.parse(t); if (j && j.error) msg = j.error; } catch (e) {}
            throw new Error(msg);
          });
        }
        return r.json();
      })
      .then(items => {
        if (generation !== listGeneration) return;
        if (!Array.isArray(items)) throw new Error("bad file list");
        const list = document.getElementById("list");
        list.innerHTML = "";
        if (!items.length) {
          const empty = document.createElement("div");
          empty.className = "empty";
          empty.textContent = "This folder is empty";
          list.appendChild(empty);
          return;
        }
        items.forEach(item => {
          const row = document.createElement("div");
          row.className = "row" + (item.isDirectory ? " dir" : "");
          const icon = document.createElement("div");
          icon.className = "icon";
          icon.innerHTML = item.isDirectory ? ICO_DIR : ICO_FILE;
          const meta = document.createElement("div");
          meta.className = "meta";
          const name = document.createElement("div");
          name.className = "name";
          name.textContent = item.name;
          const sub = document.createElement("div");
          sub.className = "sub";
          sub.textContent = item.isDirectory ? "folder" : formatSize(item.size);
          meta.appendChild(name);
          meta.appendChild(sub);
          const actions = document.createElement("div");
          actions.className = "actions";
          const full = (path === "/" ? "" : path) + "/" + item.name;
          if (item.isDirectory) {
            name.onclick = () => { path = full; load(); };
          } else {
            const dl = document.createElement("a");
            dl.className = "btn";
            dl.href = "/download?path=" + encodeURIComponent(full);
            dl.textContent = "Get";
            actions.appendChild(dl);
          }
          actions.appendChild(actionBtn("Rename", () => rename(full, item.name)));
          actions.appendChild(actionBtn("Move", () => move_(full)));
          actions.appendChild(actionBtn("Delete", () => del_(full), "danger"));
          row.appendChild(icon);
          row.appendChild(meta);
          row.appendChild(actions);
          list.appendChild(row);
        });
      })
      .catch(e => {
        if (generation !== listGeneration) return;
        if (attempt < 2) {
          setTimeout(() => attemptFetch(attempt + 1), 400 * (attempt + 1));
          return;
        }
        status("Error: " + e, "bad");
      });
  };
  attemptFetch(0);
}

let crcTable = null;
function crc32Table() {
  if (crcTable) return crcTable;
  crcTable = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
    crcTable[n] = c >>> 0;
  }
  return crcTable;
}
function crc32Update(crc, bytes) {
  const table = crc32Table();
  for (let i = 0; i < bytes.length; i++) crc = (table[(crc ^ bytes[i]) & 0xFF] ^ (crc >>> 8)) >>> 0;
  return crc;
}
function crc32Finish(crc) { return (crc ^ 0xFFFFFFFF) >>> 0; }
function crc32Bytes(bytes) { return crc32Finish(crc32Update(0xFFFFFFFF, bytes)); }

// Whole-file checksum, streamed so a large book never sits in memory twice.
// Computed once and reused across every retry of that file.
function crc32File(file) {
  if (!file.stream) {
    return file.arrayBuffer().then(buf => crc32Bytes(new Uint8Array(buf)));
  }
  const reader = file.stream().getReader();
  let crc = 0xFFFFFFFF;
  const pump = () => reader.read().then(chunk => {
    if (chunk.done) return crc32Finish(crc);
    crc = crc32Update(crc, chunk.value);
    return pump();
  });
  return pump();
}

const sleep = (ms) => new Promise(r => {
  retryResolve = r;
  retryTimer = setTimeout(() => { retryTimer = null; retryResolve = null; r(); }, ms);
});

function postForm(url, fields) {
  const body = Object.keys(fields)
    .map(k => encodeURIComponent(k) + "=" + encodeURIComponent(fields[k]))
    .join("&");
  return fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded" },
    body: body
  }).then(r => r.text().then(t => {
    let json = null;
    try { json = JSON.parse(t); } catch (e) {}
    return { status: r.status, json: json, text: t };
  })).catch(() => ({ status: 0, json: null, text: "" }));
}

// Resolves instead of rejecting: every outcome here is a retry decision, not
// an exception. status 0 is a dropped connection, -1 is a user cancel.
function postChunk(uploadId, offset, bytes, timeoutMs, onProgress) {
  return new Promise(resolve => {
    const xhr = new XMLHttpRequest();
    activeUpload = xhr;
    xhr.timeout = timeoutMs;
    xhr.upload.onprogress = (e) => onProgress(e.loaded);
    const done = (status) => {
      if (activeUpload === xhr) activeUpload = null;
      let json = null;
      try { json = JSON.parse(xhr.responseText); } catch (e) {}
      resolve({ status: status, json: json, text: xhr.responseText });
    };
    xhr.onload = () => done(xhr.status);
    xhr.onerror = () => done(0);
    xhr.ontimeout = () => done(0);
    xhr.onabort = () => done(-1);
    xhr.open("POST", "/api/upload/chunk");
    xhr.setRequestHeader("Content-Type", "application/octet-stream");
    xhr.setRequestHeader("X-Up-Id", String(uploadId));
    xhr.setRequestHeader("X-Up-Offset", String(offset));
    xhr.setRequestHeader("X-Up-Crc", String(crc32Bytes(bytes)));
    xhr.send(bytes);
  });
}

function clampChunk(bytes, maxChunk) {
  const hi = Math.max(MIN_CHUNK_BYTES, Math.floor((maxChunk || MIN_CHUNK_BYTES) / CHUNK_ALIGN_BYTES) * CHUNK_ALIGN_BYTES);
  const rounded = Math.round(bytes / CHUNK_ALIGN_BYTES) * CHUNK_ALIGN_BYTES;
  return Math.max(MIN_CHUNK_BYTES, Math.min(hi, rounded));
}

function chunkTimeoutMs(bytesLen, bps) {
  if (!bps || bps <= 0) return DEFAULT_TIMEOUT_MS;
  const expectedMs = (bytesLen / bps) * 1000;
  return Math.max(MIN_TIMEOUT_MS, Math.min(MAX_TIMEOUT_MS, Math.round(expectedMs * 4 + 5000)));
}

// The file is sent as a sequence of independent chunk POSTs. The device is
// the authority on how much it holds: every reply carries `received`, and we
// always send from there. A failure costs one chunk, never the whole book.
async function upload(file) {
  if (!file) return;
  if (file.name.length > MAX_UPLOAD_NAME_LEN) {
    status("Filename too long (max " + MAX_UPLOAD_NAME_LEN + " characters)", "bad");
    return;
  }
  if (!file.size) { status("That file is empty", "bad"); return; }
  if (uploadBusy()) { status("Upload already in progress", "bad"); return; }

  const generation = ++uploadGeneration;
  const live = () => generation === uploadGeneration;
  uploadLocked = true;
  const dir = path;
  activeUploadDir = dir;
  activeUploadName = file.name;
  activeUploadId = 0;
  const bar = document.getElementById("uploadBar");
  const dropZone = document.getElementById("dropZone");
  document.getElementById("uploadProgress").style.display = "block";
  document.getElementById("cancelUpload").style.display = "inline-flex";
  dropZone.classList.add("busy");
  dropZone.querySelector(".drop-title").textContent = file.name;
  dropZone.querySelector(".drop-sub").textContent = "checking file";

  const fail = (message) => {
    if (!live()) return;
    resetUploadUi();
    status(message || "Upload failed — wait a moment and try again", "bad");
  };

  let sentBytes = 0;
  let startedAt = 0;
  let ewmaBps = 0;
  let cardLevel = 0;
  let cardLevels = 0;
  const showProgress = (done) => {
    const pct = Math.min(100, Math.round((done / file.size) * 100));
    bar.style.width = pct + "%";
    const elapsed = (performance.now() - startedAt) / 1000;
    const avg = elapsed > 0.5 ? sentBytes / elapsed : 0;
    const speed = ewmaBps || avg;
    const lvl = cardLevel && cardLevels ? ("  ·  card " + cardLevel + "/" + cardLevels) : "";
    status("Uploading " + pct + "%  ·  " + formatSize(done) + " / " + formatSize(file.size) +
           (speed ? "  ·  " + formatSize(speed) + "/s" : "") + lvl);
  };

  status("Checking file…");
  let fileCrc;
  try {
    fileCrc = await crc32File(file);
  } catch (e) {
    fail("Could not read that file");
    return;
  }
  if (!live()) return;

  const begin = () => postForm("/api/upload/begin",
    { path: dir, name: file.name, size: file.size, crc: fileCrc });

  let stalled = 0;
  let highWater = 0;
  const resyncWithBackoff = async (retryLabel) => {
    while (live()) {
      status(retryLabel);
      await sleep(Math.min(8000, 500 * Math.pow(2, stalled)));
      if (!live()) return null;
      const resync = await begin();
      if (!live()) return null;
      if (resync.status === 200 && resync.json && resync.json.id) {
        return resync.json;
      }
      if (resync.status >= 400 && resync.status < 500) {
        fail((resync.json && resync.json.error) || "Device would not accept that file");
        return null;
      }
      if (++stalled >= MAX_STALLED_ATTEMPTS) {
        fail("Lost contact with the device — kept " + formatSize(highWater) + ". Send the same file again to resume.");
        return null;
      }
    }
    return null;
  };

  let opened = await begin();
  if (!live()) return;
  if (opened.status === 0 || opened.status >= 500) {
    const recovered = await resyncWithBackoff("Connecting to device…");
    if (!recovered) return;
    opened = { status: 200, json: recovered };
  }
  if (opened.status !== 200 || !opened.json || !opened.json.id) {
    fail((opened.json && opened.json.error) || "Device would not accept that file");
    return;
  }
  let uploadId = opened.json.id;
  activeUploadId = uploadId;
  let received = opened.json.received || 0;
  let chunkMax = opened.json.chunkMax || Math.max(opened.json.chunk || 262144, 262144);
  let chunkSize = clampChunk(opened.json.chunk || 262144, chunkMax);
  let holdChunks = 0;
  cardLevel = opened.json.level || 0;
  cardLevels = opened.json.levels || 0;
  const applyDeviceHints = (json, shrinkOnDemote) => {
    if (!json) return;
    if (json.chunkMax) chunkMax = json.chunkMax;
    const prevLevel = cardLevel;
    if (json.level) cardLevel = json.level;
    if (json.levels) cardLevels = json.levels;
    if (shrinkOnDemote && prevLevel && cardLevel && cardLevel < prevLevel) {
      chunkSize = clampChunk(Math.min(chunkSize, json.chunk || chunkSize), chunkMax);
      holdChunks = 3;
    } else {
      chunkSize = clampChunk(chunkSize, chunkMax);
    }
  };
  highWater = received;
  dropZone.querySelector(".drop-sub").textContent = received ? "resuming" : "sending to device";
  if (received) status("Resuming at " + Math.round((received / file.size) * 100) + "%");

  startedAt = performance.now();
  let commitAttempts = 0;
  while (live()) {
    while (received < file.size) {
      if (!live()) return;
      const end = Math.min(received + chunkSize, file.size);
      let bytes;
      try {
        bytes = new Uint8Array(await file.slice(received, end).arrayBuffer());
      } catch (e) {
        fail("Could not read that file");
        return;
      }
      if (!live()) return;

      const at = received;
      const chunkStart = performance.now();
      const timeoutMs = chunkTimeoutMs(bytes.length, ewmaBps);
      const reply = await postChunk(uploadId, at, bytes, timeoutMs,
        loaded => { if (live()) showProgress(at + loaded); });
      if (!live() || reply.status === -1) return;

      // `received` only ever moves forward, so this also guarantees the loop
      // makes progress instead of resending the same chunk against a device
      // that keeps answering 200.
      if (reply.status === 200 && reply.json && reply.json.received > at) {
        const chunkSec = Math.max(0.05, (performance.now() - chunkStart) / 1000);
        const advanced = reply.json.received - at;
        const bps = advanced / chunkSec;
        ewmaBps = ewmaBps ? (ewmaBps * 0.7 + bps * 0.3) : bps;
        sentBytes += reply.json.received - received;
        received = reply.json.received;
        stalled = 0;
        highWater = received;
        const prevLevel = cardLevel;
        applyDeviceHints(reply.json, true);
        if (holdChunks > 0) {
          holdChunks--;
        } else if ((!prevLevel || cardLevel >= prevLevel) && advanced >= bytes.length) {
          const target = clampChunk(ewmaBps * TARGET_CHUNK_SECS, chunkMax);
          const bounded = Math.max(Math.floor(chunkSize / 2), Math.min(chunkSize * 2, target));
          chunkSize = clampChunk(bounded, chunkMax);
        }
        showProgress(received);
        if (reply.json.paceMs > 0 && received < file.size) {
          await sleep(reply.json.paceMs);
          if (!live()) return;
        }
        continue;
      }
      if (reply.status === 409 && reply.json && reply.json.error === "upload superseded") {
        fail("Another upload took over on the device");
        return;
      }
      if (reply.status >= 400 && reply.status < 500 && reply.status !== 409 && reply.status !== 422) {
        fail((reply.json && reply.json.error) || "Upload rejected");
        return;
      }

      // Shrink chunk size on any write error, timeout, or drop and hold for 3 clean chunks.
      applyDeviceHints(reply.json, false);
      chunkSize = clampChunk(Math.floor(chunkSize / 2), chunkMax);
      holdChunks = 3;
      if (reply.status === 0) {
        ewmaBps = ewmaBps * 0.5;
      }

      let resync = null;
      if (reply.status === 503 && reply.json && reply.json.retryMs) {
        status("Adjusting write speed…");
        await sleep(reply.json.retryMs);
        if (!live()) return;
        const check = await begin();
        if (!live()) return;
        if (check.status === 200 && check.json && check.json.id) {
          resync = check.json;
        } else if (check.status >= 400 && check.status < 500) {
          fail((check.json && check.json.error) || "Device would not accept that file");
          return;
        }
      }
      if (!resync) {
        // 409 (offset moved), 422 (chunk arrived corrupted), 5xx, or a dropped
        // connection. Re-ask the device where it is and send from there.
        resync = await resyncWithBackoff("Connection dropped, resuming…");
      }
      if (!resync) return;
      uploadId = resync.id;
      activeUploadId = uploadId;
      received = resync.received || 0;
      applyDeviceHints(resync, false);
      // A chunk whose reply was lost still landed, so the device can be further
      // along than this attempt knew. Only a retry that moved nothing counts
      // against the budget; otherwise a slow card looks like a dead transfer.
      if (received > highWater) {
        highWater = received;
        stalled = 0;
      } else if (++stalled >= MAX_STALLED_ATTEMPTS) {
        fail("Upload stalled — the device kept " + formatSize(received) + ". Send the same file again to resume.");
        return;
      }
      startedAt = performance.now();
      sentBytes = 0;
    }

    dropZone.querySelector(".drop-sub").textContent = "verifying on card";
    status("Verifying on device…");
    const done = await postForm("/api/upload/commit", { id: uploadId });
    if (!live()) return;
    if (done.status === 200 && done.json && done.json.ok) {
      resetUploadUi();
      status("Uploaded " + file.name, "ok");
      load();
      return;
    }
    if (done.status === 422 || (done.json && done.json.error === "checksum mismatch")) {
      // A failed whole-file or card-readback checksum drops the partial on the
      // device, so the next attempt starts clean rather than appending to bad bytes.
      fail("Checksum did not match — send the file again");
      return;
    }
    if (done.status === 409 && done.json && done.json.error === "upload superseded") {
      fail("Another upload took over on the device");
      return;
    }
    if (done.status >= 400 && done.status < 500 && done.status !== 409) {
      fail((done.json && done.json.error) || "Device could not store the file");
      return;
    }
    if (++commitAttempts >= MAX_COMMIT_ATTEMPTS) {
      fail((done.json && done.json.error) || "Device could not verify or store the file");
      return;
    }
    if (done.status === 0) {
      // The reply may have been lost after the device already published the file.
      // Retry commit with the same id first so the server can answer idempotently.
      status("Lost reply while finishing, checking…");
      await sleep(Math.min(4000, 500 * commitAttempts));
      continue;
    }
    // 5xx or 409 ("no upload in progress" / "incomplete"): resync via begin().
    const resync = await resyncWithBackoff("Retrying finalize…");
    if (!resync) return;
    uploadId = resync.id;
    activeUploadId = uploadId;
    received = resync.received || 0;
    if (received < file.size) {
      dropZone.querySelector(".drop-sub").textContent = "resuming";
      startedAt = performance.now();
      sentBytes = 0;
    }
  }
}

function cancelUpload() {
  const wasActive = activeUpload;
  const dir = activeUploadDir;
  const name = activeUploadName;
  const id = activeUploadId;
  resetUploadUi();
  uploadLocked = true;
  status("Canceling upload…");
  if (wasActive) wasActive.abort();
  postForm("/api/upload/cancel", { path: dir, name: name, id: id || "" }).finally(() => {
    uploadLocked = false;
    status("Upload canceled");
    load();
  });
}

function postAction(url, body, okMsg) {
  return fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded" },
    body: body
  })
    .then(r => r.text().then(t => {
      if (!r.ok) throw new Error(t || ("HTTP " + r.status));
      if (okMsg) status(okMsg, "ok");
      load();
    }))
    .catch(e => status("Error: " + e.message, "bad"));
}

function mkdir() {
  const name = prompt("Folder name:");
  if (!name) return;
  postAction("/mkdir", "name=" + encodeURIComponent(name) + "&path=" + encodeURIComponent(path));
}

function rename(fullPath, oldName) {
  const name = prompt("New name:", oldName);
  if (!name || name === oldName) return;
  postAction("/rename", "path=" + encodeURIComponent(fullPath) + "&name=" + encodeURIComponent(name));
}

function move_(fullPath) {
  const dest = prompt("Destination folder (e.g. /Books):", path);
  if (!dest) return;
  postAction("/move", "path=" + encodeURIComponent(fullPath) + "&dest=" + encodeURIComponent(dest));
}

function del_(fullPath) {
  if (!confirm("Delete " + fullPath + "?")) return;
  postAction("/delete", "path=" + encodeURIComponent(fullPath), "Deleted " + fullPath);
}

const dropZone = document.getElementById("dropZone");
const fileInput = document.getElementById("fileInput");

dropZone.addEventListener("click", () => {
  if (!uploadBusy()) fileInput.click();
});
fileInput.addEventListener("change", () => {
  if (fileInput.files.length) upload(fileInput.files[0]);
});
["dragenter", "dragover"].forEach(ev => {
  dropZone.addEventListener(ev, e => {
    e.preventDefault();
    if (!uploadBusy()) dropZone.classList.add("dragover");
  });
});
dropZone.addEventListener("dragleave", () => dropZone.classList.remove("dragover"));
dropZone.addEventListener("drop", e => {
  e.preventDefault();
  dropZone.classList.remove("dragover");
  const files = e.dataTransfer && e.dataTransfer.files;
  if (files && files.length) upload(files[0]);
});
document.addEventListener("dragover", e => e.preventDefault());
document.addEventListener("drop", e => e.preventDefault());

function tzLabel(q) {
  const mins = (q - 48) * 15;
  const sign = mins < 0 ? "-" : "+";
  const abs = Math.abs(mins);
  return "UTC" + sign + Math.floor(abs / 60) + ":" + String(abs % 60).padStart(2, "0");
}

const tzSelect = document.getElementById("tzSelect");
for (let q = 0; q <= 104; q++) {
  const opt = document.createElement("option");
  opt.value = q;
  opt.textContent = tzLabel(q);
  tzSelect.appendChild(opt);
}
tzSelect.onchange = () => {
  fetch("/api/timezone", {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded" },
    body: "offsetQ=" + encodeURIComponent(tzSelect.value)
  })
    .then(r => {
      if (!r.ok) throw new Error("save failed");
      status("Timezone set to " + tzLabel(+tzSelect.value), "ok");
    })
    .catch(e => status("Error: " + e, "bad"));
};

fetch("/api/status").then(r => r.json()).then(s => {
  const bits = ["yomu"];
  if (s.version) bits.push(s.version);
  if (s.ssid) bits.push(s.ssid);
  if (s.ip) bits.push(s.ip);
  document.getElementById("foot").textContent = bits.join("  ·  ");
  if (s.utcOffsetQ !== undefined) tzSelect.value = String(s.utcOffsetQ);
}).catch(() => {});

load();
</script>
</body>
</html>
)HTML";
