"use strict";
// RGB Light Controller UI. No innerHTML anywhere: all text goes through textContent.
(() => {
  const $ = (id) => document.getElementById(id);
  const el = (tag, props = {}, ...kids) => {
    const n = document.createElement(tag);
    for (const [k, v] of Object.entries(props)) {
      if (k === "text") n.textContent = v;
      else if (k === "on") for (const [ev, fn] of Object.entries(v)) n.addEventListener(ev, fn);
      else if (k in n) n[k] = v;
      else n.setAttribute(k, v);
    }
    for (const kid of kids) if (kid) n.append(kid);
    return n;
  };

  const ui = {
    effects: [], categories: {}, families: [], effectByCode: new Map(), modes: {}, gradients: {}, patternName: "Pattern",
    effect: null, colors: [], status: null, downStart: null, bannerDelay: 10, totalPixels: 72, maxSections: 255, minColorsFull: 10,
    tab: "solid", selectedRoutine: null, selectedStep: null,
    chrome: { prestep: null, release_timer: null, last_state: null, menubar: null, warnings: [], keep_awake: null },
  };

  // ------------------------------------------------------------ API
  let toastTimer = null;
  // Change text only when it differs. Replacing a button's text node while it is pressed makes WebKit (Safari,
  // the native WKWebView window) drop the click: the status re-render runs every second and on every event, so
  // Send / Disconnect clicks were randomly lost.
  function setText(node, text) {
    if (node && node.textContent !== text) node.textContent = text;
  }
  function toast(msg, bad = false, ms = 4000) {
    const t = $("toast");
    (window.__rgbToasts = window.__rgbToasts || []).push(msg);   // history, read by tools/ui-smoke.cjs
    t.textContent = msg;
    t.style.color = bad ? "var(--bad)" : "";
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { t.textContent = ""; }, ms);
  }
  async function api(method, path, body) {
    const opts = { method, headers: {} };
    if (body !== undefined) { opts.headers["Content-Type"] = "application/json"; opts.body = JSON.stringify(body); }
    const res = await fetch(path, opts);
    let data = null;
    try { data = await res.json(); } catch (_) { /* empty */ }
    if (!res.ok) {
      let msg = data && data.detail;
      if (Array.isArray(msg)) msg = msg.map((d) => d.msg).join("; ");
      throw new Error(msg || `HTTP ${res.status}`);
    }
    return data;
  }
  const cmd = (path, body) => api("POST", path, body).catch((e) => toast(e.message, true));

  // Throttle slider streams (the server also coalesces), always sending the final value.
  // A trailing call only fires if the value changed since the last send (no duplicate packets).
  function throttled(fn, ms) {
    let last = 0, timer = null, pending, sentValue;
    const run = (trailing) => {
      last = Date.now(); timer = null;
      if (trailing && pending === sentValue) return;
      sentValue = pending; fn(pending);
    };
    return (v) => {
      pending = v;
      const now = Date.now();
      if (now - last >= ms && !timer) run(false);
      else if (!timer) timer = setTimeout(() => run(true), Math.max(0, ms - (now - last)));
    };
  }

  // ------------------------------------------------------------ status
  const BUSY_TEXT = "Controller busy or not found. Close the Lotus Lamp app";
  const STATE_TEXT = { connected: "Connected", connecting: "Connecting...", disconnected: "Disconnected",
    unavailable: "Not connected", released: "Released" };
  // Short drops (the controller drops idle links; reconnect takes ~2-3 s) show a quiet
  // "Reconnecting..." only. The banner appears once the link has been down > bannerDelay seconds.
  const DOWN_STATES = new Set(["disconnected", "connecting", "unavailable"]);
  // Bluetooth itself unusable (status.ble_state from the server)
  const BLE_TITLE = { denied: "Bluetooth access denied", powered_off: "Bluetooth is off", unavailable: "Bluetooth not available" };
  const bleState = (s) => (s && s.state !== "released" && s.state !== "connected" && BLE_TITLE[s.ble_state] ? s.ble_state : null);
  // Status comes from the event stream and from /api/state polls (refreshChrome, startup). Under load a poll
  // response can arrive after a newer event: the WebKit "Connect after Release" flake was a stale
  // "connected" snapshot landing just after "released", so the next click sent Release again. The server
  // numbers its state changes (seq, per boot); an older snapshot is ignored.
  function staleStatus(s) {
    const cur = ui.status;
    return !!(s && cur && s.boot && s.boot === cur.boot && typeof s.seq === "number" && typeof cur.seq === "number" && s.seq < cur.seq);
  }
  function renderStatus(s) {
    if (staleStatus(s)) s = null;
    if (s) {
      if (ui.schedule && ui.status && (ui.status.state === "released") !== (s.state === "released")) loadSchedule();
      ui.status = s;
      ui.downStart = DOWN_STATES.has(s.state) ? Date.now() - (s.down_for || 0) * 1000 : null;
    }
    if (ui.serverDown) {
      $("status").dataset.state = "disconnected";
      setText($("status-text"), "Server unreachable, retrying...");
      return;
    }
    s = ui.status;
    if (!s) return;
    const banner = $("banner");
    const downMs = ui.downStart === null ? 0 : Date.now() - ui.downStart;
    const quiet = DOWN_STATES.has(s.state) && downMs < ui.bannerDelay * 1000;
    if (quiet) {
      $("status").dataset.state = "reconnecting";
      setText($("status-text"), "Reconnecting...");
      banner.hidden = true;
    } else {
      $("status").dataset.state = s.state;
      let text = bleState(s) ? BLE_TITLE[bleState(s)] : (STATE_TEXT[s.state] || s.state);
      if (s.state === "unavailable" && s.retry_in) text += ` · retrying in ${Math.round(s.retry_in)}s`;
      if (s.state === "connecting" && s.attempts > 1) text += ` (attempt ${s.attempts})`;
      setText($("status-text"), text);
      if (DOWN_STATES.has(s.state)) {
        setText(banner, s.state === "unavailable" ? s.message : BUSY_TEXT);
        banner.hidden = false;
      } else if (s.state === "released") { setText(banner, s.message); banner.hidden = false; }
      else banner.hidden = true;
    }
    setText($("status-px"), s.state === "connected" || s.state === "released" ? ` · ${ui.totalPixels} lights` : "");
    setText($("link-btn"), s.state === "released" ? "Connect" : "Disconnect");   // button removed from the page; no-op if absent
    updateActionBar();
    renderSentLook(s.last_look);
    const dw = $("device-warning");
    if (s.device_warning) { setText(dw, "⚠ " + s.device_warning); dw.hidden = false; } else dw.hidden = true;
  }
  setInterval(() => renderStatus(null), 1000);
  function connectEvents() {
    const es = new EventSource("/api/events");
    es.addEventListener("status", (e) => { try { ui.serverDown = false; renderStatus(JSON.parse(e.data)); } catch (_) { /* ignore */ } });
    es.addEventListener("dropped", (e) => {
      let d; try { d = JSON.parse(e.data); } catch (_) { return; }
      const why = { stale: "were queued too long while disconnected", released: "were cancelled by Release",
        error: "failed repeatedly", "write failed": "could not be written" }[d.reason] || d.reason;
      const what = d.labels.slice(0, 4).join(", ") + (d.labels.length > 4 ? ", ..." : "");
      toast(`Not sent: ${what} (${d.count === 1 ? "1 command" : d.count + " commands"} ${why}). Try again.`, true, 9000);
    });
    es.addEventListener("schedule", (e) => {
      let d; try { d = JSON.parse(e.data); } catch (_) { return; }
      toast(`Schedule: ${d.name} ${d.result}${d.result === "sent" ? "" : " (" + d.why + ")"}`, d.result !== "sent", 7000);
      loadSchedule();
    });
    es.addEventListener("twinkle", (e) => { try { renderTwinkleStatus(JSON.parse(e.data)); } catch (_) { /* ignore */ } });
    es.addEventListener("power", (e) => { try { applyPowerInfo(JSON.parse(e.data)); } catch (_) { /* ignore */ } });
    es.onerror = () => { ui.serverDown = true; renderStatus(null); };
  }

  // ------------------------------------------------------------ color tools (one reusable component)
  // Next to a color <input> (or a list of them): pure LED swatches, a hex field (#rgb / #rrggbb) and the
  // hex actually sent after Vivid. The "sent" value comes from the server (/api/vivid), so there is one
  // implementation of Vivid (rgbctl/color.py). Swatches come from /api/state (rgbctl.color.SWATCHES).
  ui.swatches = [["Red", "#ff0000"], ["Orange", "#ff4000"], ["Amber", "#ff8000"], ["Yellow", "#ffc000"],
    ["Green", "#00ff00"], ["Cyan", "#00ffff"], ["Blue", "#0000ff"], ["Purple", "#8000ff"], ["Magenta", "#ff00ff"],
    ["Pink", "#ff0060"], ["Warm white", "#ffb46b"], ["White", "#ffffff"]].map(([name, hex]) => ({ name, hex }));
  ui.vivid = true;
  function parseHex(v) {
    const m = /^\s*#?([0-9a-f]{3}|[0-9a-f]{6})\s*$/i.exec(typeof v === "string" ? v : "");
    if (!m) return null;
    const h = m[1].toLowerCase();
    return "#" + (h.length === 3 ? [...h].map((c) => c + c).join("") : h);
  }
  window.__rgbParseHex = parseHex;   // exposed for tools/ui-smoke.cjs
  const sentCache = new Map();
  async function sentHexes(colors) {
    const key = (v, c) => (v ? "v" : "-") + c;
    const want = [...new Set(colors.filter((c) => !sentCache.has(key(ui.vivid, c))))];
    if (want.length) {
      const r = await api("POST", "/api/vivid", { colors: want });
      ui.vivid = r.vivid;
      want.forEach((c, i) => sentCache.set(key(r.vivid, c), r.sent[i]));
    }
    return colors.map((c) => sentCache.get(key(ui.vivid, c)) || c);
  }
  const colorTools = [];
  // opts.input: () => <input type=color>, or opts.list: () => container of <input type=color> (acts on the
  // selected one: click or focus an input to select it; the first one by default).
  function makeColorTools(host, opts) {
    if (!host) return null;
    const name = host.dataset.name || "Color";
    const st = { idx: 0 };
    const items = () => (opts.list ? [...opts.list().querySelectorAll('input[type="color"]')] : []);
    const target = () => (opts.input ? opts.input() : (items()[st.idx] || items()[0] || null));
    const row = el("span", { className: "swatches", role: "group", "aria-label": `${name} swatches` });
    for (const s of ui.swatches) {
      const b = el("button", { type: "button", title: `${s.name} ${s.hex}`, "aria-label": `${name}: ${s.name} ${s.hex}`,
        on: { click: () => pick(s.hex) } });
      b.dataset.hex = s.hex; b.style.background = s.hex;
      row.append(b);
    }
    const hex = el("input", { type: "text", className: "hex", maxLength: 9, size: 8, spellcheck: false,
      autocomplete: "off", placeholder: "#rrggbb", "aria-label": `${name} hex (#rgb or #rrggbb)` });
    const sent = el("span", { className: "sent", "aria-live": "polite" });
    host.replaceChildren(row, hex, sent);
    function pick(h) {
      const t = target();
      if (!t) return;
      t.value = h;
      t.dispatchEvent(new Event("input", { bubbles: true }));   // runs the control's own handler (send / edit)
      refresh();
    }
    async function refresh() {
      const t = target();
      if (opts.list) items().forEach((x) => x.classList.toggle("picked", x === t));
      if (!t) { sent.textContent = ""; return; }
      if (document.activeElement !== hex) { hex.value = t.value; hex.removeAttribute("aria-invalid"); }
      const prefix = opts.list ? `${t.getAttribute("aria-label") || "Selected"}: ` : "";
      try {
        const [out] = await sentHexes([t.value]);
        if (target() !== t) return;
        sent.textContent = `${prefix}sent ${out}${out !== t.value ? " (Vivid)" : ""}`;
        sent.classList.toggle("changed", out !== t.value);
        sent.classList.remove("bad");
      } catch (_) { sent.textContent = ""; }
    }
    hex.addEventListener("input", () => {
      const ok = parseHex(hex.value) !== null || hex.value.trim() === "";
      if (ok) hex.removeAttribute("aria-invalid"); else hex.setAttribute("aria-invalid", "true");
    });
    const commit = () => {
      const h = parseHex(hex.value);
      if (h === null) {
        hex.setAttribute("aria-invalid", "true");
        sent.textContent = "Not a color: use #rgb or #rrggbb (0-9, a-f)"; sent.classList.add("bad");
        return;
      }
      hex.value = h; hex.removeAttribute("aria-invalid");
      pick(h);
    };
    hex.addEventListener("change", commit);
    hex.addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); commit(); } });
    if (opts.input) opts.input().addEventListener("input", refresh);
    if (opts.list) {
      const box = opts.list();
      const select = (e) => { const i = items().indexOf(e.target); if (i >= 0 && i !== st.idx) { st.idx = i; refresh(); } };
      box.addEventListener("focusin", select);
      box.addEventListener("click", select);
      box.addEventListener("input", (e) => { select(e); refresh(); });
      new MutationObserver(() => refresh()).observe(box, { childList: true });
    }
    const tool = { refresh, target, host };
    colorTools.push(tool);
    refresh();
    return tool;
  }
  function initColorTools() {
    const single = { "ct-color": "color", "ct-paint": "paint", "ct-grid": "grid-paint", "ct-twflash": "tw-flash-color" };
    for (const [h, id] of Object.entries(single)) makeColorTools($(h), { input: () => $(id) });
    const lists = { "ct-cells": "cells", "ct-frozen": "frozen-colors", "ct-twbase": "tw-colors" };
    for (const [h, id] of Object.entries(lists)) makeColorTools($(h), { list: () => $(id) });
  }
  const refreshColorTools = () => colorTools.forEach((t) => t.refresh());
  function setVividUi(on) {
    ui.vivid = !!on; $("vivid").checked = ui.vivid;
    $("vivid-note").textContent = ui.vivid
      ? "On: channels under 25% of the strongest are turned off (and washed-out primaries get a gentle boost), so red stays red. Whites, greys and warm white are unchanged."
      : "Off: colors are sent exactly as picked.";
  }
  function initVivid() {
    $("vivid").addEventListener("change", async () => {
      try {
        const r = await api("POST", "/api/settings", { vivid: $("vivid").checked });
        setVividUi(r.vivid);
        toast(`Vivid ${r.vivid ? "on" : "off"}: used for the next color sent` + (r.warning ? ` (${r.warning})` : ""), !!r.warning);
      } catch (e) { toast(e.message, true); setVividUi(!$("vivid").checked); }
      refreshColorTools();
    });
  }
  function renderSentLook(look) {
    const box = $("sent-look");
    if (!look || !look.colors || !look.colors.length) { box.hidden = true; return; }
    box.replaceChildren();
    for (const c of look.colors.slice(0, 10)) { const sp = el("span", { className: "chip" }); sp.style.background = c; box.append(sp); }
    const txt = look.kind === "color" ? `sent ${look.colors[0]}`
      : `sent pattern of ${look.colors.length}: ${look.colors.slice(0, 3).join(" ")}${look.colors.length > 3 ? " …" : ""}`;
    box.append(el("span", { className: "txt", text: txt }));
    box.title = "Colors actually sent to the lights (after Vivid): " + look.colors.join(" ");
    box.hidden = false;
  }

  // ------------------------------------------------------------ remembered power (last command the ESP32 sent)
  // The MELK lights do not report power back, so this is the last power command, stored on the ESP32.
  // "on" / "off" / null (unknown: neither side is shown active).
  function renderPower(p) {
    const grp = document.querySelector(".power-big") || $("power-on").parentElement;
    const state = p === "on" || p === "off" ? p : "unknown";
    if (grp.dataset.power !== state) grp.dataset.power = state;
    const on = $("power-on"), off = $("power-off");
    on.classList.toggle("is-on", state === "on");
    off.classList.toggle("is-off", state === "off");
    on.setAttribute("aria-pressed", String(state === "on"));
    off.setAttribute("aria-pressed", String(state === "off"));
  }
  function applyPowerInfo(info) {
    if (info && typeof info === "object" && "power" in info) renderPower(info.power);
  }
  async function sendPower(on) {
    const r = await cmd("/api/power", { on });
    if (r) { if (r.power_state) applyPowerInfo(r.power_state); else renderPower(on ? "on" : "off"); }
  }
  async function refreshPower() {
    try { applyPowerInfo(await api("GET", "/api/power-state")); } catch (_) { /* older firmware: leave as is */ }
  }

  // ------------------------------------------------------------ connection log (Experimental / Extra)
  // Read-only: GET /api/connection-log. Never sends anything to the lights.
  function connlogUptime(ms) {
    let s = Math.floor((ms || 0) / 1000);
    const d = Math.floor(s / 86400); s -= d * 86400;
    const h = Math.floor(s / 3600); s -= h * 3600;
    const m = Math.floor(s / 60); s -= m * 60;
    const p = (n) => String(n).padStart(2, "0");
    return (d ? d + "d " : "") + (h || d ? h + ":" : "") + (h || d ? p(m) : m) + ":" + p(s);
  }
  function connlogClock(at) {
    // "2026-12-21T13:45:02-05:00" -> "1:45:02 PM"
    const m = /T(\d\d):(\d\d):(\d\d)/.exec(at || "");
    if (!m) return null;
    let h = +m[1]; const ap = h >= 12 ? "PM" : "AM"; h = h % 12 || 12;
    return h + ":" + m[2] + ":" + m[3] + " " + ap;
  }
  const CONNLOG_LABELS = { boot: "Start", connect: "Connected", drop: "Dropped", scan: "Retry", write: "Write failed", dropped: "Command dropped", note: "Note" };
  let connlogBusy = false;
  async function refreshConnLog() {
    const body = $("connlog-body");
    if (!body || connlogBusy) return;
    connlogBusy = true;
    const note = $("connlog-note");
    try {
      const res = await fetch("/api/connection-log", { cache: "no-store" });
      if (res.status === 404) { note.textContent = "This firmware does not have the connection log yet."; return; }
      if (!res.ok) throw new Error("HTTP " + res.status);
      const v = await res.json();
      const entries = Array.isArray(v.entries) ? v.entries.slice().reverse() : [];
      body.replaceChildren();
      for (const e of entries) {
        const tr = document.createElement("tr");
        tr.className = "k-" + String(e.kind || "note").replace(/[^a-z]/g, "");
        const t = document.createElement("td"); t.className = "connlog-time";
        const clock = e.at ? connlogClock(e.at) : null;
        const up = "+" + connlogUptime(e.uptime_ms);
        t.textContent = clock || up;
        t.title = clock ? e.at + " (up " + up.slice(1) + ")" : "Time since the ESP32 started";
        if (clock) { const small = document.createElement("span"); small.className = "connlog-up"; small.textContent = up; t.appendChild(small); }
        const k = document.createElement("td"); k.className = "connlog-kind";
        k.textContent = CONNLOG_LABELS[e.kind] || e.kind || "";
        const d = document.createElement("td"); d.className = "connlog-msg";
        d.textContent = e.message || "";
        if (e.count > 1) { const c = document.createElement("span"); c.className = "connlog-count"; c.textContent = " \u00d7" + e.count; c.title = "Repeated; time shown is the latest"; d.appendChild(c); }
        tr.append(t, k, d);
        body.appendChild(tr);
      }
      $("connlog-empty").hidden = entries.length > 0;
      const bits = [entries.length + " line" + (entries.length === 1 ? "" : "s") + ", newest first"];
      if (v.overwritten) bits.push(v.overwritten + " older dropped");
      bits.push(v.time_synced ? "clock from internet time" : "clock not set yet, showing time since start");
      note.textContent = bits.join(" \u00b7 ");
      note.style.color = "";
    } catch (err) {
      note.textContent = "Could not read the connection log: " + err.message;
      note.style.color = "var(--bad)";
    } finally { connlogBusy = false; }
  }
  function initConnLog() {
    const btn = $("connlog-refresh");
    if (!btn) return;
    btn.addEventListener("click", refreshConnLog);
    const tab = $("tab-experimental");
    if (tab) tab.addEventListener("click", refreshConnLog);
    setInterval(() => {
      const panel = $("panel-experimental");
      if (panel && !panel.hidden && !document.hidden) refreshConnLog();
    }, 5000);
    refreshConnLog();
  }

  // ------------------------------------------------------------ device: reboot + wireless firmware update
  function initDevice() {
    const rb = $("device-reboot"), dlg = $("reboot-dialog");
    if (rb && dlg) {
      rb.addEventListener("click", () => { if (typeof dlg.showModal === "function") dlg.showModal(); else if (confirm("Reboot the ESP32?")) doReboot(); });
      $("reboot-cancel").addEventListener("click", () => dlg.close());
      $("reboot-form").addEventListener("submit", (e) => { e.preventDefault(); dlg.close(); doReboot(); });
    }
    const up = $("ota-upload");
    if (up) up.addEventListener("click", uploadFirmware);
    const pu = $("page-upload");
    if (pu) pu.addEventListener("click", uploadPage);
  }
  async function waitForRestart(note, before, label) {
    // Wait until the ESP32 answers again with a new boot id (or after it went away and came back).
    const t0 = Date.now();
    let sawDown = false;
    await new Promise((r) => setTimeout(r, 2500));
    while (Date.now() - t0 < 90000) {
      try {
        const res = await fetch("/api/status", { cache: "no-store" });
        if (!res.ok) sawDown = true;
        if (res.ok) {
          const st = await res.json();
          if ((before && st.boot && st.boot !== before) || sawDown) {
            note(label + " The ESP32 is back.");
            setTimeout(() => location.reload(), 800);
            return;
          }
        }
      } catch (_) { sawDown = true; }
      await new Promise((r) => setTimeout(r, 1000));
    }
    note("The ESP32 has not answered yet. Reload the page in a moment.", true);
  }
  async function bootId() {
    try { const st = await api("GET", "/api/status"); return st.boot || null; } catch (_) { return null; }
  }
  async function doReboot() {
    const note = (t, bad) => { const n = $("reboot-note"); if (n) { n.textContent = t; n.style.color = bad ? "var(--bad)" : ""; } };
    const before = await bootId();
    note("Rebooting…");
    try {
      const r = await api("POST", "/api/device/reboot", {});
      if (r && r.ok === false) throw new Error(r.detail || "Reboot refused");
    } catch (e) {
      // A dropped connection while restarting is expected; anything else is an error.
      if (!(e instanceof TypeError)) { note(e.message, true); toast(e.message, true, 9000); return; }
    }
    waitForRestart(note, before, "Rebooted.");
  }
  function uploadFirmware() {
    const file = $("ota-file").files && $("ota-file").files[0];
    const noteEl = $("ota-note"), prog = $("ota-progress"), btn = $("ota-upload");
    const note = (t, bad) => { noteEl.textContent = t; noteEl.style.color = bad ? "var(--bad)" : ""; };
    if (!file) { note("Choose a firmware .bin file first.", true); return; }
    if (!/\.bin$/i.test(file.name)) { note("That is not a .bin firmware file.", true); return; }
    if (!confirm(`Install ${file.name} (${Math.round(file.size / 1024)} KB) on the ESP32? It restarts when the update finishes.`)) return;
    btn.disabled = true; prog.hidden = false; prog.value = 0;
    note("Uploading…");
    // Browsers provide Web Crypto only in secure contexts. The board uses plain HTTP,
    // so skip the optional hash there; the board still validates the firmware image.
    const hash = (async () => {
      try {
        if (!window.crypto || !window.crypto.subtle) return "";
        const digest = await window.crypto.subtle.digest("SHA-256", await file.arrayBuffer());
        return Array.from(new Uint8Array(digest), (b) => b.toString(16).padStart(2, "0")).join("");
      } catch (_) { return ""; }
    })();
    Promise.all([bootId(), hash]).then(([before, sha256]) => {
      const xhr = new XMLHttpRequest();
      xhr.open("POST", "/api/device/update");
      xhr.setRequestHeader("X-Firmware-Size", String(file.size));
      if (sha256) xhr.setRequestHeader("X-Firmware-SHA256", sha256);
      xhr.upload.onprogress = (e) => { if (e.lengthComputable) { prog.value = Math.round(e.loaded / e.total * 100); note(`Uploading… ${prog.value}%`); } };
      xhr.onload = () => {
        let d = null; try { d = JSON.parse(xhr.responseText); } catch (_) { /* not JSON */ }
        btn.disabled = false;
        if (xhr.status === 200 && d && d.ok) {
          prog.value = 100;
          note("File accepted. The ESP32 is restarting into the new firmware…");
          waitForRestart(note, before, "Update finished.");
        } else {
          prog.hidden = true;
          note((d && d.detail) || `Update failed (HTTP ${xhr.status}). The ESP32 kept its current firmware.`, true);
        }
      };
      xhr.onerror = () => { btn.disabled = false; prog.hidden = true; note("Upload failed: lost connection to the ESP32.", true); };
      const fd = new FormData();
      fd.append("firmware", file, file.name);
      xhr.send(fd);
    });
  }

  function uploadPage() {
    const file = $("page-file").files && $("page-file").files[0];
    const noteEl = $("page-note"), prog = $("page-progress"), btn = $("page-upload");
    const note = (t, bad) => { noteEl.textContent = t; noteEl.style.color = bad ? "var(--bad)" : ""; };
    if (!file) { note("Choose a web page .bin image first.", true); return; }
    if (!/\.bin$/i.test(file.name)) { note("That is not a .bin web page image.", true); return; }
    if (!confirm("Install the web page " + file.name + " (" + Math.round(file.size / 1024) + " KB) on the ESP32? Your settings, routines and schedule are kept. It restarts when the update finishes.")) return;
    btn.disabled = true; prog.hidden = false; prog.value = 0;
    note("Uploading...");
    bootId().then((before) => {
      const xhr = new XMLHttpRequest();
      xhr.open("POST", "/api/device/page-update");
      xhr.upload.onprogress = (e) => { if (e.lengthComputable) { prog.value = Math.round(e.loaded / e.total * 100); note("Uploading... " + prog.value + "%"); } };
      xhr.onload = () => {
        let d = null; try { d = JSON.parse(xhr.responseText); } catch (_) { /* not JSON */ }
        btn.disabled = false;
        if (xhr.status === 200 && d && d.ok) {
          prog.value = 100;
          note("Web page accepted. The ESP32 is restarting...");
          waitForRestart(note, before, "Web page update finished.");
        } else {
          prog.hidden = true;
          note((d && d.detail) || ("Web page update failed (HTTP " + xhr.status + ")."), true);
        }
      };
      xhr.onerror = () => { btn.disabled = false; prog.hidden = true; note("Upload failed: lost connection to the ESP32.", true); };
      const fd = new FormData();
      fd.append("page", file, file.name);
      xhr.send(fd);
    });
  }

  // ------------------------------------------------------------ basics
  const SWATCHES = ui.swatches.map((s) => s.hex);
  function initBasics() {
    $("power-on").addEventListener("click", () => sendPower(true));
    $("power-off").addEventListener("click", () => sendPower(false));
    for (const [id, path] of [["brightness", "/api/brightness"], ["speed", "/api/speed"]]) {
      const send = throttled((v) => cmd(path, { value: v }), 120);
      const unit = id === "brightness" ? "%" : "";
      $(id).addEventListener("input", (e) => { $(id + "-out").textContent = e.target.value + unit; send(Number(e.target.value)); });
    }
    const sendColor = throttled((c) => cmd("/api/color", { color: c }), 150);
    $("color").addEventListener("input", (e) => sendColor(e.target.value));
    $("save-color").addEventListener("click", () => saveRoutine({ kind: "color", color: $("color").value,
      brightness: Number($("brightness").value) }, "Color " + $("color").value));
  }

  // ------------------------------------------------------------ effects
  // Family sections of 96x64 preview cards (grouping from the server: rgbctl/effects.py FAMILIES).
  // Choosing a card applies it right away; only the active card and family are highlighted.
  const famLabel = (key) => (ui.families.find((f) => f.key === key) || { label: key }).label;
  function showEffect(code) {
    const fx = ui.effectByCode.get(code);
    if (!fx) return false;
    ui.effect = code;
    for (const sec of document.querySelectorAll("#effect-families .fx-family")) sec.classList.toggle("active", sec.dataset.family === fx.family);
    for (const card of document.querySelectorAll("#effect-families .fx-card")) {
      card.setAttribute("aria-pressed", Number(card.dataset.code) === code ? "true" : "false");
      setCardMotion(card, card.matches(":hover, :focus"));
    }
    $("effect-current").textContent = `${famLabel(fx.family)} · ${fx.name}`;
    $("save-effect").disabled = false;
    updateActionBar();
    return true;
  }
  function pickEffect(code) {
    if (showEffect(code)) cmd("/api/effect", { code });
  }
  function initEffects(data) {
    ui.effects = data.effects; ui.categories = data.categories; ui.families = data.families;
    ui.effectByCode = new Map(data.effects.map((f) => [f.code, f]));
    const host = $("effect-families");
    host.replaceChildren();
    const reduced = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    for (const fam of data.families) {
      if (!fam.codes.length) continue;
      const headId = `fx-h-${fam.key}`;
      const cards = el("div", { className: "cards", role: "group", "aria-labelledby": headId });
      for (const code of fam.codes) {
        const fx = ui.effectByCode.get(code);
        const hex = "0x" + effectIdHex(code);
        cards.append(el("button", { type: "button", className: "fx-card", "data-code": String(code), "aria-pressed": "false",
          "aria-label": `${fx.name} (${hex})`, title: `${fx.name} · ${hex}`,
          on: { click: () => pickEffect(code), pointerenter: (e) => setCardMotion(e.currentTarget, true),
            pointerleave: (e) => setCardMotion(e.currentTarget, false), focus: (e) => setCardMotion(e.currentTarget, true),
            blur: (e) => setCardMotion(e.currentTarget, false) } },
        effectArtSlot(code, reduced), el("span", { className: "name", text: fx.name }), el("span", { className: "meta", text: hex })));
      }
      const n = fam.codes.length;
      host.append(el("section", { className: "fx-family", id: `fx-${fam.key}`, "data-family": fam.key },
        el("h3", { id: headId, text: fam.label, title: `${n} variation${n === 1 ? "" : "s"}` }), cards));
    }
    $("save-effect").addEventListener("click", () => {
      const fx = ui.effectByCode.get(ui.effect);
      if (!fx) return;
      saveRoutine({ kind: "effect", effect: fx.code, speed: Number($("speed").value),
        brightness: Number($("brightness").value) }, fx.name);
    });
  }

  // ------------------------------------------------------------ pattern designer
  const hsvHex = (h, s = 1, v = 1) => {
    const f = (n) => { const k = (n + h / 60) % 6; return v - v * s * Math.max(0, Math.min(k, 4 - k, 1)); };
    return "#" + [f(5), f(3), f(1)].map((x) => Math.round(x * 255).toString(16).padStart(2, "0")).join("");
  };
  const hexRgb = (h) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16));

  function setCount(n) {
    n = Math.max(10, Math.min(30, n));
    while (ui.colors.length < n) ui.colors.push(ui.colors.length ? ui.colors[ui.colors.length % Math.max(1, ui.colors.length)] : "#ff0000");
    ui.colors.length = n;
    $("count").value = n; $("count-out").textContent = n;
    renderCells();
  }
  function renderCells() {
    const box = $("cells");
    box.replaceChildren();
    ui.colors.forEach((c, i) => {
      box.append(el("input", { type: "color", value: c, title: `Pixel ${i + 1}`, "aria-label": `Pixel ${i + 1}`,
        on: {
          input: (e) => { ui.colors[i] = e.target.value; },
          contextmenu: (e) => { e.preventDefault(); ui.colors[i] = $("paint").value; e.target.value = ui.colors[i]; },
        } }));
    });
    const n = ui.colors.length, want = Math.ceil(ui.totalPixels / n), sections = Math.min(want, ui.maxSections);
    updateLimit();
    const note = $("pattern-note");
    if (want > ui.maxSections) {
      note.textContent = `${n} colors × ${sections} repeats covers only ${n * sections} of ${ui.totalPixels} px ` +
        `(the controller allows ${ui.maxSections} repeats). Use ${ui.minColorsFull}+ colors to cover the whole run.`;
      note.classList.add("warn");
    } else {
      note.textContent = `${n} colors × ${sections} repeats over ${ui.totalPixels} px`;
      note.classList.remove("warn");
    }
  }
  function patternBody() {
    const body = { colors: ui.colors.slice(), mode: Number($("mode").value), gradient: Number($("gradient").value),
      speed: Number($("pspeed").value) };
    const sc = limitValue();
    if (sc !== null) body.sections_limit = sc;
    return body;
  }

  // ---- strip length (saved to config.local.json by the server)
  function setTotalPixels(st) {
    ui.totalPixels = st.total_pixels;
    ui.minColorsFull = st.min_colors_full_coverage;
    $("strip-px").value = st.total_pixels;
    $("strip-px").max = st.max_total_pixels || 7650;
    const src = { cli: "set by --total-pixels / RGBCTL_TOTAL_PIXELS", config: "saved", default: "default, not saved yet" };
    $("strip-note").textContent = src[st.total_pixels_source] ? `(${src[st.total_pixels_source]})` : "";
    $("strip-note").classList.toggle("sr-only", st.total_pixels_source !== "cli");   // only the CLI override needs a visible note
    $("strip-px").title = $("strip-note").textContent;
    $("strip-save").hidden = true;
    renderCells(); renderGrid();
    if (ui.tw) renderTwinkleStrip();
    pd.layout = null;
    if ($("pd-info")) pdInfo();
    renderStatus(null);
  }
  function initStrip(settings) {
    setTotalPixels(settings);
    const dirty = () => { $("strip-save").hidden = Number($("strip-px").value) === ui.totalPixels; };
    $("strip-px").addEventListener("input", dirty);
    $("strip-px").addEventListener("change", dirty);
    $("strip-px").addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); $("strip-save").hidden = false; $("strip-save").click(); } });
    $("strip-save").addEventListener("click", async () => {
      const v = Math.round(Number($("strip-px").value));
      try {
        const r = await api("POST", "/api/settings", { total_pixels: v });
        setTotalPixels(r);
        if (r.warning) toast(r.warning, true, 9000); else toast(`Strip length saved: ${r.total_pixels} pixels`);
      } catch (e) { toast(e.message, true); }
    });
  }

  // ---- EXPERIMENTAL: limit repeats (send SC lower than ceil(total / NC)). Off = normal behaviour.
  const normalSections = (n) => Math.min(Math.ceil(ui.totalPixels / n), ui.maxSections);
  function limitValue() {
    if (!$("limit-on").checked || $("limit-on").disabled) return null;
    const max = normalSections(ui.colors.length) - 1;
    return Math.max(1, Math.min(max, Math.round(Number($("limit-sc").value)) || 1));
  }
  function effectiveSections() {
    const sc = limitValue();
    return sc === null ? normalSections(ui.colors.length) : sc;
  }
  function updateLimit() {
    const n = ui.colors.length, normal = normalSections(n), on = $("limit-on"), inp = $("limit-sc"), note = $("limit-note");
    if (!n) return;
    if (normal <= 1) {
      on.checked = false; on.disabled = true; inp.disabled = true;
      note.textContent = `Normal SC is already 1 at ${ui.totalPixels} px with ${n} colors, so there is nothing to limit.`;
      return;
    }
    on.disabled = false; inp.disabled = !on.checked; inp.max = normal - 1;
    if (!on.checked) {
      note.textContent = `Off: normal, SC = ${normal} (ceil(${ui.totalPixels} / ${n})).`;
      return;
    }
    const sc = limitValue();
    inp.value = sc;
    const cover = sc * n;
    note.textContent = `Sends SC = ${sc} instead of ${normal}: the pattern reaches ${cover} of ${ui.totalPixels} px. ` +
      `Watch whether pixels ${cover + 1}-${ui.totalPixels} go dark.`;
  }

  // ---- per-light grid editor: NC nodes (10-30, selectable), each a color or dark (000000)
  const DARK = "#000000";
  const evenSizes = (total) => { const out = []; for (let n = ui.minColors; n <= ui.maxColors; n++) if (total % n === 0) out.push(n); return out; };
  function defaultGrid(n) {
    const pal = ["#ff0000", "#00ff00", "#0000ff"], out = [];
    for (let i = 0; i < n; i++) { const block = Math.floor(i / 4); out.push(block % 2 ? DARK : pal[Math.floor(block / 2) % 3]); }
    return out;
  }
  function setGridN(n) {
    n = Math.max(ui.minColors, Math.min(ui.maxColors, n));
    const old = ui.grid || [];
    ui.grid = Array.from({ length: n }, (_, i) => (i < old.length ? old[i] : DARK));
    ui.gridN = n; $("grid-n").value = String(n);
  }
  const gridToPattern = (cells) => cells.map((c) => (!c || c === "dark" ? DARK : c.toLowerCase()));
  window.__rgbGridToPattern = gridToPattern;   // exposed for tools/ui-smoke.cjs
  function renderGrid() {
    const box = $("grid");
    if (!box || !ui.grid) return;
    box.replaceChildren();
    ui.grid.forEach((c, i) => {
      const dark = c === DARK;
      const b = el("button", { type: "button", text: String(i + 1), className: dark ? "dark" : "",
        title: `Light ${i + 1}: ${dark ? "dark" : c}`, "aria-label": `Light ${i + 1}: ${dark ? "dark" : c}`,
        on: { click: () => { ui.grid[i] = $("brush-dark").checked ? DARK : $("grid-paint").value; applyGrid(); } } });
      if (!dark) b.style.background = c;
      box.append(b);
    });
    const n = ui.grid.length, total = ui.totalPixels, full = Math.floor(total / n), rem = total % n;
    const fit = rem === 0 ? `${total} px: repeats ${full}× exactly.`
      : `${total} px: repeats ${full}×, ${rem} left over (they show lights 1-${rem} again).`;
    $("grid-note").textContent = `The pattern repeats every ${n} lights down the strip: light ${n + 1} looks like light 1, ` +
      `light ${2 * n + 1} like light 1, and so on. ${fit}`;
    const even = evenSizes(total);
    $("grid-fit").textContent = even.length ? `Sizes that divide ${total} evenly: ${even.join(", ")}.`
      : `No size from ${ui.minColors}-${ui.maxColors} divides ${total} evenly.`;
    for (const o of $("grid-n").options) o.textContent = o.value + (total % Number(o.value) === 0 ? " ✓" : "");
  }
  function applyGrid() {
    ui.colors = gridToPattern(ui.grid); setCount(ui.grid.length);
    $("mode").value = "0"; $("gradient").value = "0";
    ui.patternName = "Light grid";
    renderGrid();
    if (ui.tw) renderTwinkleStrip();
  }
  function initGrid() {
    for (let n = ui.minColors; n <= ui.maxColors; n++) $("grid-n").append(el("option", { value: String(n), text: String(n) }));
    const even = evenSizes(ui.totalPixels);
    const n0 = even.length ? even[even.length - 1] : ui.maxColors;      // 72 -> 24
    ui.grid = defaultGrid(n0); setGridN(n0);
    $("grid-n").addEventListener("change", (e) => { setGridN(Number(e.target.value)); applyGrid(); });
    $("grid-fill").addEventListener("click", () => { ui.grid = ui.grid.map(() => ($("brush-dark").checked ? DARK : $("grid-paint").value)); applyGrid(); });
    $("grid-clear").addEventListener("click", () => { ui.grid = ui.grid.map(() => DARK); applyGrid(); });
    renderGrid();
  }
  // "Frozen sections": a static (mode 0) pattern of lit colors separated by black gaps.
  // Pure function so the clamping rules are easy to read: the pattern must hold 10-30 slots.
  const FROZEN_MAX_COLORS = 10;
  function buildFrozen(colors, lit, dark, target) {
    const k = colors.length, notes = [];
    const max = ui.maxColors, min = ui.minColors;
    lit = Math.max(1, Math.min(max, Math.round(Number(lit)) || 1));
    dark = Math.max(0, Math.min(max - 1, Math.round(Number(dark)) || 0));
    const asked = [lit, dark];
    const keepDark = dark > 0;
    while (k * (lit + dark) > max) {
      if (dark > lit && dark > (keepDark ? 1 : 0)) dark--;
      else if (lit > 1) lit--;
      else dark--;
    }
    if (lit !== asked[0] || dark !== asked[1]) {
      notes.push(`Shortened to ${lit} lit / ${dark} dark: ${k} × (${asked[0]} + ${asked[1]}) = ` +
        `${k * (asked[0] + asked[1])} slots is over the ${max}-slot limit.`);
    }
    const unit = [];
    for (const c of colors) { for (let i = 0; i < lit; i++) unit.push(c); for (let i = 0; i < dark; i++) unit.push("#000000"); }
    const want = Math.max(min, target || min);
    let reps = Math.max(1, Math.ceil(want / unit.length));
    while (reps > 1 && reps * unit.length > max) reps--;
    if (reps > 1) {
      const why = reps * unit.length >= want && want > min ? "so the controller's repeat limit still covers the whole run"
        : `to reach the ${min}-slot minimum`;
      notes.push(`Section group (${unit.length} slots) repeated ${reps}× = ${reps * unit.length} slots, ${why}.`);
    }
    const out = [];
    for (let r = 0; r < reps; r++) out.push(...unit);
    return { colors: out, lit, dark, reps, notes };
  }
  window.__rgbBuildFrozen = buildFrozen;   // exposed for tools/ui-smoke.cjs
  function renderFrozenColors() {
    const box = $("frozen-colors");
    box.replaceChildren();
    ui.frozen.forEach((c, i) => box.append(el("input", { type: "color", value: c, title: `Section color ${i + 1}`,
      "aria-label": `Section color ${i + 1}`, on: { input: (e) => { ui.frozen[i] = e.target.value; } } })));
    $("frozen-add").disabled = ui.frozen.length >= FROZEN_MAX_COLORS;
    $("frozen-remove").disabled = ui.frozen.length <= 1;
  }
  function initFrozen() {
    ui.frozen = ["#ff0000", "#00ff00", "#0000ff"];
    renderFrozenColors();
    $("frozen-add").addEventListener("click", () => {
      if (ui.frozen.length < FROZEN_MAX_COLORS) { ui.frozen.push(SWATCHES[(ui.frozen.length + 1) % SWATCHES.length]); renderFrozenColors(); }
    });
    $("frozen-remove").addEventListener("click", () => { if (ui.frozen.length > 1) { ui.frozen.pop(); renderFrozenColors(); } });
    $("frozen-build").addEventListener("click", () => {
      const r = buildFrozen(ui.frozen, $("frozen-lit").value, $("frozen-dark").value, ui.minColorsFull);
      $("frozen-lit").value = r.lit; $("frozen-dark").value = r.dark;
      ui.colors = r.colors; setCount(r.colors.length);
      $("mode").value = "0"; $("gradient").value = "0";
      ui.patternName = "Frozen sections";
      $("frozen-result").textContent = [`Built ${r.colors.length} slots: ${ui.frozen.length} color${ui.frozen.length === 1 ? "" : "s"}, ` +
        `${r.lit} lit / ${r.dark} dark each, static.`, ...r.notes].join(" ");
      $("frozen-result").classList.toggle("warn", r.notes.some((n) => n.startsWith("Shortened")));
      toast("Frozen sections built. Press Send pattern to show it on the lights.");
    });
  }
  function initPattern(diy) {
    ui.minColors = diy.min_colors; ui.maxColors = diy.max_colors;
    ui.modes = diy.modes; ui.gradients = diy.gradients;
    for (const [k, v] of Object.entries(diy.modes)) $("mode").append(el("option", { value: k, text: v }));
    const reduced = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (!$("pattern-mode-art")) {
      $("mode").insertAdjacentElement("afterend", el("span", { id: "pattern-mode-art", className: "fx-arts" }));
    }
    const syncModeArt = () => fillArtSlot($("pattern-mode-art"), "diy-" + $("mode").value, reduced);
    $("mode").addEventListener("change", syncModeArt);
    $("mode").addEventListener("input", syncModeArt);
    ui.modeNotes = diy.mode_notes || {};
    const modeNote = () => { $("mode-note").textContent = ui.modeNotes[$("mode").value] || ""; };
    $("mode").addEventListener("change", modeNote);
    $("mode").addEventListener("input", modeNote);
    ui.modeNote = modeNote;
    for (const [k, v] of Object.entries(diy.gradients)) $("gradient").append(el("option", { value: k, text: v }));
    $("mode").value = "3";
    syncModeArt();
    const even = evenSizes(ui.totalPixels);
    const n0 = even.length ? even[even.length - 1] : 10;           // 72 -> 24 (3 repeats)
    ui.colors = Array.from({ length: n0 }, (_, i) => hsvHex(i * 360 / n0));
    setCount(n0);
    $("count").addEventListener("input", (e) => setCount(Number(e.target.value)));
    $("pspeed").addEventListener("input", (e) => { $("pspeed-out").textContent = e.target.value; });
    for (const id of ["mode", "gradient", "pspeed"]) $(id).addEventListener("change", () => liveRequest(true));
    $("fill").addEventListener("click", () => pdEdit(() => { ui.colors = ui.colors.map(() => $("paint").value); }));
    $("rainbow").addEventListener("click", () => pdEdit(() => { const n = ui.colors.length; ui.colors = ui.colors.map((_, i) => hsvHex(i * 360 / n)); }));
    $("alternate").addEventListener("click", () => pdEdit(() => {
      const a = $("paint").value, b = ui.colors[0] === a ? "#000000" : ui.colors[0];
      const half = Math.ceil(ui.colors.length / 2);
      ui.colors = ui.colors.map((_, i) => (i < half ? a : b));
    }));
    $("random").addEventListener("click", () => pdEdit(() => { ui.colors = ui.colors.map(() => hsvHex(Math.random() * 360)); }));
    $("send-pattern").addEventListener("click", () => cmd("/api/pattern", patternBody()).then((r) => {
      if (!r) return;
      if (r.coverage && r.coverage.note) toast("Pattern sent. " + r.coverage.note, true, 9000);
      else if (r.coverage && r.coverage.warning) toast("Pattern sent. " + r.coverage.warning, true, 9000);
      else toast("Pattern queued");
    }));
    $("save-pattern").addEventListener("click", () => saveRoutine({ kind: "pattern", ...patternBody(),
      brightness: Number($("brightness").value) }, ui.patternName));
    for (const id of ["fill", "rainbow", "alternate", "random"]) $(id).addEventListener("click", () => { ui.patternName = "Pattern"; });
    initFrozen();
    initGrid();
    $("limit-on").addEventListener("change", updateLimit);
    $("limit-sc").addEventListener("input", () => { if ($("limit-sc").value !== "") updateLimit(); });
    $("limit-sc").addEventListener("change", updateLimit);
    requestAnimationFrame(drawPreview);
  }

  // ------------------------------------------------------------ paint-style designer on the strip
  // The canvas shows every light on the run (default 72 = 2 rows of 36, rows saved as strip_rows). The controller
  // repeats an NC-color pattern (10-30) down the run, so light p shows slot p % NC: painting one light paints that
  // spot in every repeat. ui.colors stays the one source of truth (cells, routines and sends all read it).
  const pd = { tool: "brush", prevTool: "brush", size: 3, cursor: 0, hover: -1, stroke: null, anchor: null,
    undo: [], redo: [], layout: null, rows: 2, rowsMax: 4, frame: [], puckImg: null, painting: false };
  const UNDO_MAX = 100;
  const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
  const rgbHex = (r, g, b) => "#" + [r, g, b].map((x) => clamp(Math.round(x), 0, 255).toString(16).padStart(2, "0")).join("");
  const mixHex = (a, b, w) => { const x = hexRgb(a), y = hexRgb(b); return rgbHex(...x.map((v, i) => v + (y[i] - v) * w)); };
  const slotOf = (p) => { const n = ui.colors.length || 1; return ((p % n) + n) % n; };
  const isDarkTheme = () => {
    const forced = document.documentElement.dataset.theme;
    if (forced) return forced === "dark";
    return !!(window.matchMedia && window.matchMedia("(prefers-color-scheme: dark)").matches);
  };
  const reducedMotion = () => !!(window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches);

  // ---- frame model: what each light shows at time t (also used by tools/ui-smoke.cjs via __rgbPreviewFrame)
  // Approximate preview of the controller's DIY modes (not pixel-exact).
  function computeFrame(ts, animate) {
    const total = Math.max(1, ui.totalPixels || 72);
    const n = ui.colors.length || 10, mode = Number($("mode").value), grad = Number($("gradient").value);
    const spd = Number($("pspeed").value), t = ts / 1000;
    const covered = Math.min(total, effectiveSections() * n);   // past SC × NC the pattern does not reach
    const rgb = ui.colors.map(hexRgb);
    const out = new Array(total);
    if (!animate) {        // as painted: the repeat, no motion, no gradient dimming
      for (let p = 0; p < total; p++) out[p] = p >= covered ? [40, 40, 40] : (rgb[p % n] || [0, 0, 0]);
      return out;
    }
    const rate = 0.5 + spd / 10;                 // pixels/sec-ish, faster at higher speed
    const step = Math.floor(t * rate);
    let level = 1;
    if (mode === 1) level = 0.15 + 0.85 * (0.5 + 0.5 * Math.sin(t * (0.6 + spd / 25)));
    if (mode === 2) level = Math.floor(t * (1 + spd / 8)) % 2 ? 0 : 1;
    const half = total / 2;
    // 7 Chase / 8 Reverse chase: the pattern stays put, a dark block (about a quarter of it) travels along it.
    const block = Math.max(1, Math.round(n / 4));
    // 10 Build-up: starts dark, then each repeat lights up one more pixel per step until full, then restarts.
    const build = step % (n + 4);
    for (let p = 0; p < total; p++) {
      if (p >= covered) { out[p] = [40, 40, 40]; continue; }   // the controller may leave these dark
      let idx = p;
      if (mode === 3) idx = p - step;
      else if (mode === 4) idx = p + step;
      else if (mode === 5) idx = p < half ? p - step : (total - 1 - p) - step;   // ends -> center
      else if (mode === 6) idx = p < half ? (half - 1 - p) - step : (p - half) - step; // center -> ends
      const i = ((idx % n) + n) % n;
      let dark = false;
      if (mode === 7) dark = ((((p - step) % n) + n) % n) < block;
      else if (mode === 8) dark = ((((p + step) % n) + n) % n) < block;
      else if (mode === 10) dark = (p % n) >= build;
      if (dark) { out[p] = [0, 0, 0]; continue; }
      let g = 1;
      if (grad === 1) g = Math.sin(Math.PI * (i + 0.5) / n);
      else if (grad === 2) g = (i + 1) / n;
      const [r, gg, b] = rgb[i] || [0, 0, 0];
      const k = level * g;
      out[p] = [Math.round(r * k), Math.round(gg * k), Math.round(b * k)];
    }
    return out;
  }
  // exposed for tools/ui-smoke.cjs: what the strip shows right now (computed fresh, not the last painted frame)
  window.__rgbPreviewFrame = () => computeFrame(performance.now(),
    $("pd-animate").checked && !reducedMotion() && !pd.painting).map((c) => c.join(","));

  // ---- layout: rows of pucks sized to the canvas width
  function layoutStrip() {
    const cv = $("preview");
    const total = Math.max(1, ui.totalPixels || 72);
    const rows = clamp(pd.rows, 1, Math.min(pd.rowsMax, total));
    const perRow = Math.ceil(total / rows);
    const cssW = cv.clientWidth;
    if (!cssW) return null;
    const pitch = cssW / perRow;
    const big = pitch >= 7;
    const rowH = big ? clamp(pitch * 1.9, 24, 56) : 14;
    const cssH = Math.round(rows * rowH + 10);
    const dpr = window.devicePixelRatio || 1;
    const W = Math.round(cssW * dpr), H = Math.round(cssH * dpr);
    if (cv.width !== W || cv.height !== H) { cv.width = W; cv.height = H; cv.style.height = cssH + "px"; }
    pd.layout = { total, rows, perRow, pitch, rowH, cssW, cssH, dpr, big };
    return pd.layout;
  }
  function puckCenter(p) {
    const L = pd.layout;
    const r = Math.floor(p / L.perRow), c = p % L.perRow;
    return [(c + 0.5) * L.pitch, 5 + r * L.rowH + L.rowH * 0.42];
  }
  function puckAt(x, y) {
    const L = pd.layout || layoutStrip();
    if (!L) return -1;
    const r = clamp(Math.floor((y - 5) / L.rowH), 0, L.rows - 1);
    const c = clamp(Math.floor(x / L.pitch), 0, L.perRow - 1);
    return Math.min(r * L.perRow + c, L.total - 1);
  }
  window.__rgbPuckPoint = (p) => {   // exposed for tools/ui-smoke.cjs (drag painting)
    const L = pd.layout || layoutStrip();
    if (!L) return null;
    const r = $("preview").getBoundingClientRect(), [x, y] = puckCenter(p);
    return { x: r.left + x, y: r.top + y };
  };

  // ---- rendering: Ecoeve puck (clear housing, round lens, white ribbon), glow when lit
  function brushOffsets(size) {
    const lo = -Math.floor((size - 1) / 2);
    const out = [];
    for (let k = 0; k < size; k++) out.push(lo + k);
    return out;
  }
  function renderStrip(frame) {
    const cv = $("preview");
    const L = layoutStrip();
    if (!L) return;
    const ctx = cv.getContext("2d");
    ctx.setTransform(L.dpr, 0, 0, L.dpr, 0, 0);
    ctx.clearRect(0, 0, L.cssW, L.cssH);
    const dark = isDarkTheme();
    const housing = dark ? [72, 72, 76] : [236, 239, 242], housingLine = dark ? "rgba(255,255,255,0.22)" : "rgba(80,90,100,0.55)";
    const lensOff = dark ? "#5a5a5e" : "#a4abb2", ribbon = dark ? "#c9ccd0" : "#f4f6f8", ribbonLine = dark ? "#8e9196" : "#c4c8cd";
    if (!L.big) {        // long runs: simple blocks
      const gap = L.pitch >= 4 ? 1 : 0;
      for (let p = 0; p < L.total; p++) {
        const [x, y] = puckCenter(p), c = frame[p] || [0, 0, 0];
        ctx.fillStyle = `rgb(${c[0]},${c[1]},${c[2]})`;
        const lit = c[0] + c[1] + c[2] > 0 && !(c[0] === 40 && c[1] === 40 && c[2] === 40);
        if (!lit) ctx.fillStyle = dark ? "#3a3a3c" : "#c7c7cc";
        ctx.fillRect(x - L.pitch / 2 + gap, y - L.rowH * 0.32, Math.max(L.pitch - 2 * gap, 0.5), L.rowH * 0.64);
      }
      return;
    }
    const s = Math.min(L.pitch * 0.82, L.rowH * 0.5);        // housing size
    for (let r = 0; r < L.rows; r++) {                       // ribbon behind each row
      const y = 5 + r * L.rowH + L.rowH * 0.42;
      const n = Math.min(L.perRow, L.total - r * L.perRow);
      ctx.fillStyle = ribbon; ctx.strokeStyle = ribbonLine; ctx.lineWidth = 0.5;
      const rw = Math.max(1.5, s * 0.16);
      ctx.beginPath(); ctx.rect(L.pitch * 0.15, y - rw / 2, n * L.pitch - L.pitch * 0.3, rw); ctx.fill(); ctx.stroke();
    }
    for (let p = 0; p < L.total; p++) {                      // glow + wall wash under the housings
      const c = frame[p] || [0, 0, 0];
      const uncovered = c[0] === 40 && c[1] === 40 && c[2] === 40;
      if (uncovered || c[0] + c[1] + c[2] < 24) continue;
      const [x, y] = puckCenter(p);
      const g = ctx.createRadialGradient(x, y, 0, x, y, s * 1.05);
      g.addColorStop(0, `rgba(${c[0]},${c[1]},${c[2]},0.5)`); g.addColorStop(1, `rgba(${c[0]},${c[1]},${c[2]},0)`);
      ctx.fillStyle = g; ctx.beginPath(); ctx.arc(x, y, s * 1.05, 0, Math.PI * 2); ctx.fill();
      const w = ctx.createRadialGradient(x, y + s * 0.75, 0, x, y + s * 0.75, s * 0.8);
      w.addColorStop(0, `rgba(${c[0]},${c[1]},${c[2]},0.28)`); w.addColorStop(1, `rgba(${c[0]},${c[1]},${c[2]},0)`);
      ctx.fillStyle = w; ctx.beginPath(); ctx.ellipse(x, y + s * 0.75, s * 0.48, s * 0.8, 0, 0, Math.PI * 2); ctx.fill();
    }
    const brushSet = new Set();
    const focusP = pd.hover >= 0 ? pd.hover : (document.activeElement === cv ? pd.cursor : -1);
    if (focusP >= 0 && (pd.tool === "brush" || pd.tool === "eraser")) for (const k of brushOffsets(pd.size)) brushSet.add(focusP + k);
    for (let p = 0; p < L.total; p++) {
      const c = frame[p] || [0, 0, 0];
      const uncovered = c[0] === 40 && c[1] === 40 && c[2] === 40;
      const lit = !uncovered && c[0] + c[1] + c[2] >= 24;
      const [x, y] = puckCenter(p);
      if (pd.puckImg) {
        ctx.globalAlpha = uncovered ? 0.4 : 1;
        ctx.drawImage(pd.puckImg, x - s / 2, y - s / 2, s, s);
        ctx.globalAlpha = 1;
      } else {
        const tint = lit ? housing.map((v, i) => Math.round(v + (c[i] - v) * 0.35)) : housing;
        ctx.fillStyle = `rgb(${tint[0]},${tint[1]},${tint[2]})`;
        ctx.strokeStyle = housingLine; ctx.lineWidth = 0.6;
        ctx.beginPath();
        if (ctx.roundRect) ctx.roundRect(x - s / 2, y - s / 2, s, s, s * 0.28); else ctx.rect(x - s / 2, y - s / 2, s, s);
        ctx.globalAlpha = uncovered ? 0.45 : 1; ctx.fill(); ctx.stroke(); ctx.globalAlpha = 1;
      }
      ctx.beginPath(); ctx.arc(x, y, s * 0.33, 0, Math.PI * 2);
      ctx.fillStyle = lit ? `rgb(${c[0]},${c[1]},${c[2]})` : (uncovered ? (dark ? "#2c2c2e" : "#d1d1d6") : lensOff);
      ctx.fill();
      if (lit) {
        ctx.fillStyle = "rgba(255,255,255,0.45)";
        ctx.beginPath(); ctx.ellipse(x - s * 0.09, y - s * 0.12, s * 0.12, s * 0.07, 0, 0, Math.PI * 2); ctx.fill();
      }
      if (brushSet.has(p) || p === pd.anchor) {
        ctx.strokeStyle = getComputedStyle(cv).getPropertyValue("--accent").trim() || "#007aff";
        ctx.lineWidth = 1.5; ctx.beginPath(); ctx.arc(x, y, s * 0.62, 0, Math.PI * 2); ctx.stroke();
      }
    }
    if (document.activeElement === cv && pd.hover < 0) {          // keyboard cursor
      const [x, y] = puckCenter(pd.cursor);
      ctx.strokeStyle = dark ? "#fff" : "#1d1d1f"; ctx.lineWidth = 1.5; ctx.setLineDash([3, 2]);
      ctx.strokeRect(x - L.pitch / 2 + 1, y - L.rowH * 0.42 + 1, L.pitch - 2, L.rowH * 0.84);
      ctx.setLineDash([]);
    }
  }
  function drawPreview(ts) {
    const animate = $("pd-animate").checked && !reducedMotion() && !pd.painting;
    pd.frame = computeFrame(ts || 0, animate);
    const note = (ui.modeNotes || {})[String($("mode").value)] || "";
    if ($("mode-note").textContent !== note) $("mode-note").textContent = note;
    if (!$("panel-pattern").hidden) renderStrip(pd.frame);
    requestAnimationFrame(drawPreview);
  }

  // ---- edits
  function pdInfo() {
    const L = pd.layout, total = ui.totalPixels, n = ui.colors.length;
    const rows = L ? L.rows : clamp(pd.rows, 1, pd.rowsMax);
    const per = Math.ceil(total / rows);
    const shape = rows > 1 ? `${rows} × ${per}` : "1 row";
    $("pd-info").textContent = `${total} lights · ${shape} · repeats every ${n}` + (pd.painting ? " · painting" : "");
    $("pd-info").title = `The controller repeats a ${n}-light pattern down the run: light ${n + 1} shows the same color as light 1, ` +
      "so painting one light paints that spot in every repeat.";
    $("pd-lede").textContent = `Paint the real ${total}-light Ecoeve string. Each puck is one addressable RGB+IC node.`;
  }
  function pdChanged({ cells = true } = {}) {
    ui.patternName = "Pattern";
    if (cells) renderCells();
    pdInfo();
  }
  function pdPush(before) {
    if (JSON.stringify(before) === JSON.stringify(ui.colors)) return false;
    pd.undo.push(before.slice()); if (pd.undo.length > UNDO_MAX) pd.undo.shift();
    pd.redo = [];
    pdUndoUi();
    return true;
  }
  function pdUndoUi() { $("pd-undo").disabled = !pd.undo.length; $("pd-redo").disabled = !pd.redo.length; }
  function pdRestore(colors) { ui.colors = colors.slice(); setCount(colors.length); pdChanged(); liveRequest(true); }
  function pdUndo() { if (!pd.undo.length) return; pd.redo.push(ui.colors.slice()); pdRestore(pd.undo.pop()); pdUndoUi(); announce("Undo"); }
  function pdRedo() { if (!pd.redo.length) return; pd.undo.push(ui.colors.slice()); pdRestore(pd.redo.pop()); pdUndoUi(); announce("Redo"); }
  function pdEdit(fn) {           // one undoable change outside a stroke (clear, presets, fill)
    const before = ui.colors.slice();
    fn();
    if (pdPush(before)) { pdChanged(); liveRequest(true); }
  }
  function setTool(tool) {
    if (tool !== "eyedropper") pd.prevTool = tool;
    pd.tool = tool; pd.anchor = null;
    for (const b of document.querySelectorAll("#pd-tools [data-tool]")) b.setAttribute("aria-pressed", b.dataset.tool === tool ? "true" : "false");
    $("preview").dataset.tool = tool;
    announce(`${tool[0].toUpperCase() + tool.slice(1)}${tool === "brush" || tool === "eraser" ? `, size ${pd.size}` : ""}`);
  }
  function setBrushSize(v) {
    pd.size = clamp(Math.round(Number(v)) || 1, 1, 9);
    $("brush-size").value = pd.size; $("brush-size-out").textContent = pd.size;
    syncRange($("brush-size"));
  }
  const brushColor = () => (pd.tool === "eraser" ? "#000000" : $("paint").value.toLowerCase());
  function stamp(p) {             // brush / eraser at light p, blended from the stroke's starting colors
    const st = pd.stroke, total = ui.totalPixels, target = brushColor();
    const offs = brushOffsets(pd.size);
    offs.forEach((k, j) => {
      const q = p + k;
      if (q < 0 || q >= total) return;
      const soft = pd.size >= 3 && (j === 0 || j === offs.length - 1);
      const w = soft ? 0.5 : 1;
      const slot = slotOf(q);
      const prev = st.weights.get(slot) || 0;
      if (w <= prev) return;
      st.weights.set(slot, w);
      ui.colors[slot] = w >= 1 ? target : mixHex(st.before[slot], target, w);
    });
  }
  function strokeTo(p) {          // interpolate so a fast drag leaves no gaps
    const st = pd.stroke;
    const a = st.last, dir = p >= a ? 1 : -1;
    for (let q = a; q !== p + dir; q += dir) stamp(q);
    st.last = p;
  }
  function gradientTo(p) {
    const st = pd.stroke, a = st.anchor, c1 = $("paint").value.toLowerCase(), c2 = $("paint2").value.toLowerCase();
    ui.colors = st.before.slice();
    const len = Math.abs(p - a), dir = p >= a ? 1 : -1;
    for (let k = 0; k <= len; k++) ui.colors[slotOf(a + k * dir)] = mixHex(c1, c2, len ? k / len : 0);
  }
  function floodFill(p) {
    const n = ui.colors.length, s0 = slotOf(p), from = ui.colors[s0], to = $("paint").value.toLowerCase();
    if (from === to) return;
    const seen = new Set([s0]), todo = [s0];
    while (todo.length) {
      const s = todo.pop();
      ui.colors[s] = to;
      for (const nb of [(s + 1) % n, (s + n - 1) % n]) if (!seen.has(nb) && ui.colors[nb] === from) { seen.add(nb); todo.push(nb); }
    }
  }
  function eyedrop(p) {
    const c = ui.colors[slotOf(p)];
    $("paint").value = c; $("paint").dispatchEvent(new Event("input", { bubbles: true }));
    announce(`Picked ${c}`);
    if (pd.tool === "eyedropper") setTool(pd.prevTool || "brush");
  }
  function beginStroke(p, opts = {}) {
    pd.stroke = { before: ui.colors.slice(), weights: new Map(), last: p, anchor: p };
    pd.painting = true;
    if (opts.gradient) gradientTo(p); else stamp(p);
    pdInfo();
    liveRequest(false);
  }
  function moveStroke(p) {
    if (!pd.stroke) return;
    if (pd.tool === "gradient") gradientTo(p); else strokeTo(p);
    liveRequest(false);
  }
  function endStroke() {
    if (!pd.stroke) return;
    const before = pd.stroke.before;
    pd.stroke = null; pd.painting = false;
    if (pdPush(before)) pdChanged(); else pdInfo();
    liveRequest(true);
  }
  function applyAt(p, ev = {}) {          // one click / Space at light p
    if (pd.tool === "eyedropper" || ev.altKey) { eyedrop(p); return; }
    if (pd.tool === "fill") { pdEdit(() => floodFill(p)); announce(`Filled from light ${p + 1}`); return; }
  }
  function announce(msg) {
    const p = pd.cursor, c = ui.colors[slotOf(p)] || "";
    $("pd-cursor-note").textContent = `${msg ? msg + ". " : ""}Light ${p + 1} of ${ui.totalPixels}, slot ${slotOf(p) + 1} of ${ui.colors.length}: ${c}`;
  }

  // ---- live send: off by default; throttled, coalesced, never overlapping, final send on stroke end
  const live = { inFlight: 0, maxInFlight: 0, pending: false, final: false, last: 0, timer: null, sent: 0, lastKey: "" };
  window.__rgbLiveStats = () => ({ sent: live.sent, maxInFlight: live.maxInFlight, inFlight: live.inFlight });
  const liveGap = () => Math.max(350, (4 + Math.ceil(ui.colors.length / 2)) * (ui.spacingMs || 75));
  function liveRequest(final) {
    if (!$("live-send").checked) return;
    live.pending = true; if (final) live.final = true;
    livePump();
  }
  function livePump() {
    if (live.inFlight || !live.pending) return;
    if (!ui.status || ui.status.state !== "connected") { live.pending = false; live.final = false; return; }
    const wait = live.last + liveGap() - Date.now();
    if (wait > 0 && !live.final) {
      if (!live.timer) live.timer = setTimeout(() => { live.timer = null; livePump(); }, wait);
      return;
    }
    if (live.timer) { clearTimeout(live.timer); live.timer = null; }
    live.pending = false; live.final = false;
    const body = patternBody(), key = JSON.stringify(body);
    if (key === live.lastKey) return;          // nothing changed since the last send
    live.inFlight++; live.maxInFlight = Math.max(live.maxInFlight, live.inFlight);
    api("POST", "/api/pattern", body).then(() => { live.sent++; live.lastKey = key; })
      .catch((e) => toast(e.message, true))
      .finally(() => { live.inFlight--; live.last = Date.now(); livePump(); });
  }

  // ---- optional art for the puck housing (static/strip/manifest.json lists files that exist; none = canvas)
  async function loadStripArt() {
    try {
      const m = await api("GET", "/static/strip/manifest.json");
      if (!m || !m.puck) return;
      const img = new Image();
      img.onload = () => { pd.puckImg = img; };
      img.src = "/static/strip/" + encodeURIComponent(m.puck);
    } catch (_) { /* canvas fallback */ }
  }

  function initPainter(settings) {
    const cv = $("preview");
    pd.rowsMax = settings.strip_rows_max || 4;
    pd.rows = settings.strip_rows || 2;
    for (let r = 1; r <= pd.rowsMax; r++) $("strip-rows").append(el("option", { value: String(r), text: String(r) }));
    $("strip-rows").value = String(pd.rows);
    $("strip-rows").addEventListener("change", async (e) => {
      pd.rows = Number(e.target.value); pd.layout = null; layoutStrip(); pdInfo(); drawPreview();
      try { await api("POST", "/api/settings", { strip_rows: pd.rows }); } catch (err) { toast(err.message, true); }
    });
    const pos = (e) => { const r = cv.getBoundingClientRect(); return puckAt(e.clientX - r.left, e.clientY - r.top); };
    cv.addEventListener("pointerdown", (e) => {
      if (e.button !== 0) return;
      const p = pos(e);
      if (p < 0) return;
      e.preventDefault(); cv.focus({ preventScroll: true });
      pd.cursor = p;
      if (pd.tool === "eyedropper" || pd.tool === "fill" || e.altKey) { applyAt(p, e); return; }
      try { cv.setPointerCapture(e.pointerId); } catch (_) { /* ignore */ }
      beginStroke(p, { gradient: pd.tool === "gradient" });
    });
    cv.addEventListener("pointermove", (e) => {
      const p = pos(e);
      pd.hover = p;
      if (pd.stroke && p >= 0) { pd.cursor = p; moveStroke(p); }
    });
    const up = () => endStroke();
    cv.addEventListener("pointerup", up);
    cv.addEventListener("pointercancel", up);
    cv.addEventListener("lostpointercapture", up);
    cv.addEventListener("pointerleave", () => { pd.hover = -1; });
    cv.addEventListener("focus", () => announce(""));
    cv.addEventListener("keydown", (e) => {
      const L = pd.layout || layoutStrip(); if (!L) return;
      const mod = e.metaKey || e.ctrlKey;
      let moved = null;
      if (e.key === "ArrowRight") moved = pd.cursor + 1;
      else if (e.key === "ArrowLeft") moved = pd.cursor - 1;
      else if (e.key === "ArrowDown") moved = pd.cursor + L.perRow;
      else if (e.key === "ArrowUp") moved = pd.cursor - L.perRow;
      else if (e.key === "Home") moved = 0;
      else if (e.key === "End") moved = L.total - 1;
      if (moved !== null) {
        e.preventDefault();
        pd.hover = -1;
        pd.cursor = clamp(moved, 0, L.total - 1);
        if (e.shiftKey && pd.stroke) moveStroke(pd.cursor);
        announce("");
        return;
      }
      if (mod) return;            // undo/redo handled on the panel
      const k = e.key.toLowerCase();
      const tools = { b: "brush", f: "fill", g: "gradient", e: "eraser", i: "eyedropper" };
      if (tools[k]) { e.preventDefault(); setTool(tools[k]); return; }
      if (e.key === "[" || e.key === "]") { e.preventDefault(); setBrushSize(pd.size + (e.key === "]" ? 1 : -1)); announce(`Size ${pd.size}`); return; }
      if (e.key === " " || e.key === "Enter") {
        e.preventDefault();
        const p = pd.cursor;
        if (pd.tool === "gradient") {
          if (pd.anchor === null) { pd.anchor = p; announce("Gradient start set; move and press Space again"); return; }
          pd.stroke = { before: ui.colors.slice(), weights: new Map(), last: pd.anchor, anchor: pd.anchor };
          gradientTo(p); pd.anchor = null; endStroke(); announce("Gradient applied"); return;
        }
        if (pd.tool === "brush" || pd.tool === "eraser") {
          if (e.shiftKey && !pd.stroke) { beginStroke(p); announce("Painting: Shift+arrows to extend, Space to finish"); return; }
          if (pd.stroke) { endStroke(); announce("Stroke done"); return; }
          beginStroke(p); endStroke(); announce("Painted"); return;
        }
        applyAt(p, e);
      }
      if (e.key === "Escape") { if (pd.stroke) endStroke(); pd.anchor = null; }
    });
    $("panel-pattern").addEventListener("keydown", (e) => {
      if (!(e.metaKey || e.ctrlKey)) return;
      if (e.target.matches("input[type=text], input[type=number], textarea")) return;
      const k = e.key.toLowerCase();
      if (k === "z" && !e.shiftKey) { e.preventDefault(); pdUndo(); }
      else if ((k === "z" && e.shiftKey) || k === "y") { e.preventDefault(); pdRedo(); }
    });
    for (const b of document.querySelectorAll("#pd-tools [data-tool]")) b.addEventListener("click", () => setTool(b.dataset.tool));
    $("brush-size").addEventListener("input", (e) => setBrushSize(e.target.value));
    $("pd-undo").addEventListener("click", pdUndo);
    $("pd-redo").addEventListener("click", pdRedo);
    $("pd-clear").addEventListener("click", () => { pdEdit(() => { ui.colors = ui.colors.map(() => "#000000"); }); announce("Cleared"); });
    // swatches + hex popover for the brush color
    const pop = $("paint-pop"), more = $("paint-more");
    const setPop = (open) => { pop.hidden = !open; more.setAttribute("aria-expanded", open ? "true" : "false"); if (open) refreshColorTools(); };
    more.addEventListener("click", (e) => { e.stopPropagation(); setPop(pop.hidden); });
    document.addEventListener("click", (e) => { if (!pop.hidden && !pop.contains(e.target) && e.target !== more) setPop(false); });
    pop.addEventListener("keydown", (e) => { if (e.key === "Escape") { setPop(false); more.focus(); } });
    $("live-send").addEventListener("change", () => {
      toast($("live-send").checked ? "Live send on: the pattern is sent while you paint" : "Live send off");
      if ($("live-send").checked) { live.lastKey = ""; liveRequest(true); }
    });
    window.addEventListener("resize", () => { pd.layout = null; });
    setBrushSize(3);
    setTool("brush");
    pdUndoUi();
    pdInfo();
    loadStripArt();
  }

  // ------------------------------------------------------------ routines
  const dlg = () => $("name-dialog");
  function setBrightnessUi(v) {
    if (v == null) return;
    $("brightness").value = v; $("brightness-out").textContent = `${v}%`;
  }
  // opts.brightness: show "Save brightness (N%)" (checked) for routine saves; resolves the name or null.
  function askName(title, initial, okLabel, opts = {}) {
    $("name-bright-row").hidden = opts.brightness == null;
    if (opts.brightness != null) { $("name-bright").checked = true; $("name-bright-val").textContent = `(${opts.brightness}%)`; }
    return new Promise((resolve) => {
      $("name-title").textContent = title;
      $("name-ok").textContent = okLabel;
      $("name-input").value = initial || "";
      $("name-error").textContent = "";
      const form = $("name-form");
      const done = (v) => { form.onsubmit = null; $("name-cancel").onclick = null; dlg().close(); resolve(v); };
      form.onsubmit = (e) => { e.preventDefault(); const v = $("name-input").value.trim(); if (v) done(v); };
      $("name-cancel").onclick = () => done(null);
      dlg().onclose = () => resolve(null);
      dlg().showModal();
      $("name-input").select();
    });
  }
  async function saveRoutine(body, suggested) {
    const name = await askName("Save routine", suggested, "Save", { brightness: body.brightness });
    if (!name) return;
    const out = { ...body, name };
    if (!$("name-bright").checked) delete out.brightness;     // optional: not saved = leave brightness as is
    try { await api("POST", "/api/routines", out); toast(`Saved "${name}"`); loadRoutines(); }
    catch (e) { toast(e.message, true); }
  }
  function describe(r) {
    const b = r.brightness != null ? ` · ${r.brightness}%` : "";
    if (r.kind === "effect") {
      const fx = ui.effectByCode && ui.effectByCode.get(r.effect);
      return `Effect · ${fx ? famLabel(fx.family) + " › " + fx.name : r.effect} · speed ${r.speed}${b}`;
    }
    if (r.kind === "pattern") {
      const lim = r.sections_limit != null ? ` · SC ${r.sections_limit} (experimental)` : "";
      return `Pattern · ${r.colors.length} colors · ${ui.modes[r.mode] || r.mode}${lim} · speed ${r.speed}${b}`;
    }
    if (r.kind === "twinkle") {
      const how = r.effect === "flash" ? `flash ${r.flash_color}` : `dim ${r.dim_level}%`;
      return `Twinkle (experimental) · ${r.n} lights${r.grid ? " (per-light)" : ""} · ${how} · ${r.fraction}% every ${r.interval_ms / 1000} s${b}`;
    }
    return `Color · ${r.color}${b}`;
  }
  let routinesReq = 0;
  async function loadRoutines() {
    const id = ++routinesReq;
    let data;
    try { data = await api("GET", "/api/routines"); } catch (e) { if (id === routinesReq) toast(e.message, true); return; }
    if (id !== routinesReq) return;      // an older answer arrived after a newer request (latest wins)
    ui.routines = data.routines;
    renderActionOptions();
    if (ui.schedule) loadSchedule();     // step warnings (deleted routine) come from the server
    const ul = $("routines");
    ul.replaceChildren();
    $("routines-empty").hidden = data.routines.length > 0;
    for (const r of data.routines) {
      const strip = el("span", { className: "strip" });
      const sw = r.kind === "pattern" ? r.colors : r.kind === "color" ? [r.color]
        : r.kind === "twinkle" ? (r.grid || r.base_colors) : [];
      for (const c of sw) {
        const s = el("span"); s.style.background = c; strip.append(s);
      }
      const row = el("li", { "data-routine": r.id, className: ui.selectedRoutine && ui.selectedRoutine.id === r.id ? "selected" : "",
        on: { click: (e) => { if (e.target.closest("button")) return; selectRoutine(r); } } },
        strip,
        el("span", { className: "meta" }, el("div", { className: "name", text: r.name }), el("div", { className: "muted", text: describe(r) })),
        el("button", { type: "button", className: "small", text: "Apply", on: { click: () => { selectRoutine(r); applyRoutine(r); } } }),
        el("button", { type: "button", className: "ghost small", text: "Rename", on: { click: () => renameRoutine(r) } }),
        el("button", { type: "button", className: "ghost small", text: "Delete", on: { click: () => deleteRoutine(r) } }),
      );
      ul.append(row);
    }
  }
  async function applyRoutine(r) {
    try {
      await api("POST", `/api/routines/${encodeURIComponent(r.id)}/apply`);
      setBrightnessUi(r.brightness);
      if (r.kind === "twinkle") setTwinkleForm(r);
      if (r.kind === "pattern") {
        ui.colors = r.colors.slice(); setCount(r.colors.length);
        $("mode").value = String(r.mode); $("gradient").value = String(r.gradient);
        $("pspeed").value = r.speed; $("pspeed-out").textContent = r.speed;
        $("limit-on").checked = r.sections_limit != null;
        if (r.sections_limit != null) $("limit-sc").value = r.sections_limit;
        if (r.mode === 0) { ui.grid = r.colors.slice(); setGridN(r.colors.length); renderGrid(); }
        updateLimit();
      } else if (r.kind === "effect") {
        $("speed").value = r.speed; $("speed-out").textContent = r.speed;
        showEffect(r.effect);
      } else if (r.kind === "color") { $("color").value = r.color; }
      toast(`Applied "${r.name}"`);
    } catch (e) { toast(e.message, true); }
  }
  async function renameRoutine(r) {
    const name = await askName("Rename routine", r.name, "Rename");
    if (!name || name === r.name) return;
    try { await api("PATCH", `/api/routines/${encodeURIComponent(r.id)}`, { name }); loadRoutines(); }
    catch (e) { toast(e.message, true); }
  }
  async function deleteRoutine(r) {
    if (!window.confirm(`Delete "${r.name}"?`)) return;
    try { await api("DELETE", `/api/routines/${encodeURIComponent(r.id)}`); loadRoutines(); }
    catch (e) { toast(e.message, true); }
  }

  // ------------------------------------------------------------ twinkle (experimental)
  const TW_MAX_COLORS = 5;
  const spreadColors = (colors, n) => Array.from({ length: n }, (_, i) => colors[i % colors.length]);
  function twinkleBase() {
    if ($("tw-use-grid").checked && ui.grid) return ui.grid.slice();
    return spreadColors(ui.tw.colors, Number($("tw-n").value));
  }
  function twinkleBody() {
    const useGrid = $("tw-use-grid").checked && ui.grid;
    const body = {
      n: useGrid ? ui.grid.length : Number($("tw-n").value),
      base_colors: ui.tw ? ui.tw.colors.slice() : [],   // tab can be restored before twinkle is initialised
      effect: $("tw-flash").checked ? "flash" : "dim",
      dim_level: Math.max(0, Math.min(100, Math.round(Number($("tw-dim-level").value)) || 0)),
      flash_color: $("tw-flash-color").value,
      fraction: Number($("tw-fraction").value),
      interval_ms: Math.max(100, Math.min(60000, Math.round(Number($("tw-interval").value) * 1000) || 1500)),
    };
    if (useGrid) body.grid = ui.grid.slice();
    return body;
  }
  function renderTwinkle() {
    const box = $("tw-colors");
    box.replaceChildren();
    ui.tw.colors.forEach((c, i) => box.append(el("input", { type: "color", value: c, title: `Base color ${i + 1}`,
      "aria-label": `Base color ${i + 1}`, on: { input: (e) => { ui.tw.colors[i] = e.target.value; renderTwinkleStrip(); } } })));
    $("tw-add").disabled = ui.tw.colors.length >= TW_MAX_COLORS;
    $("tw-remove").disabled = ui.tw.colors.length <= 1;
    renderTwinkleStrip();
  }
  function renderTwinkleStrip() {
    const useGrid = $("tw-use-grid").checked && ui.grid;
    $("tw-n").disabled = !!useGrid;
    const n = useGrid ? ui.grid.length : Number($("tw-n").value);
    if (useGrid) $("tw-n").value = String(n);
    const strip = $("tw-strip");
    strip.replaceChildren();
    for (const c of twinkleBase()) { const sp = el("span"); sp.style.background = c; strip.append(sp); }
    $("tw-n-note").textContent = String(n);
    const total = ui.totalPixels, full = Math.floor(total / n), rem = total % n;
    $("tw-fit").textContent = rem ? `${total} px: ${full}× + ${rem} left over` : `${total} px: ${full}× exactly`;
    const min = ui.tw.min ? ui.tw.min[n] : null;
    $("tw-min").textContent = min ? `min ${min} s for ${n} lights (one upload takes ~${((Math.ceil(n / 2) + 2) * 0.075).toFixed(2)} s)` : "";
    $("tw-grid-note").textContent = ui.grid ? `Per-light editor has ${ui.grid.length} lights` +
      ($("tw-use-grid").checked ? ": twinkle uses them (lights per repeat follows the grid)." : ".") : "";
  }
  function renderTwinkleStatus(st) {
    if (!st) return;
    ui.tw.running = st.running;
    if (st.min_interval_s) ui.tw.min = st.min_interval_s;
    const s = st.settings;
    $("tw-status").textContent = st.running && s
      ? `Twinkling: ${Math.max(1, Math.round(s.n * s.fraction / 100))} of ${s.n} lights every ${st.interval_s} s` +
        (st.interval_s > s.interval_ms / 1000 ? " (raised to the minimum)" : "")
      : (st.stopped_reason ? `Stopped (${st.stopped_reason})` : "Stopped");
    if (st.running && s && st.sent_base_colors) {
      $("tw-status").textContent += ` · sent base ${st.sent_base_colors.join(" ")}` +
        (s.effect === "flash" ? ` · twinkle ${st.sent_flash_color}` : "");
    }
    $("tw-stop").disabled = !st.running;
    renderTwinkleStrip();
  }
  function setTwinkleForm(r) {
    ui.tw.colors = (r.base_colors || ["#ffb46b"]).slice(0, TW_MAX_COLORS);
    $("tw-n").value = String(r.n);
    $("tw-use-grid").checked = !!r.grid;
    if (r.grid) { ui.grid = r.grid.slice(); setGridN(r.grid.length); renderGrid(); }
    $("tw-dim").checked = r.effect !== "flash"; $("tw-flash").checked = r.effect === "flash";
    $("tw-dim-level").value = r.dim_level; $("tw-flash-color").value = r.flash_color;
    $("tw-fraction").value = r.fraction; $("tw-fraction-out").textContent = `${r.fraction}%`;
    $("tw-interval").value = r.interval_ms / 1000;
    renderTwinkle();
  }
  function initTwinkle(st) {
    ui.tw = { colors: ["#ffb46b"], running: false, min: st && st.min_interval_s };
    if (!$("twinkle-art")) {
      const h = $("twinkle-card") && $("twinkle-card").querySelector("h2");
      if (h) {
        const reduced = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
        const box = el("span", { id: "twinkle-art", className: "fx-arts" });
        h.append(" ", box);
        fillArtSlot(box, "twinkle", reduced);
      }
    }
    for (let n = ui.minColors; n <= ui.maxColors; n++) $("tw-n").append(el("option", { value: String(n), text: String(n) }));
    $("tw-n").value = "24";
    $("tw-n").addEventListener("change", renderTwinkleStrip);
    $("tw-use-grid").addEventListener("change", renderTwinkleStrip);
    $("tw-add").addEventListener("click", () => {
      if (ui.tw.colors.length < TW_MAX_COLORS) { ui.tw.colors.push(["#ff0000", "#00ff00", "#0000ff", "#ffffff", "#ff00aa"][ui.tw.colors.length % 5]); renderTwinkle(); }
    });
    $("tw-remove").addEventListener("click", () => { if (ui.tw.colors.length > 1) { ui.tw.colors.pop(); renderTwinkle(); } });
    $("tw-fraction").addEventListener("input", (e) => { $("tw-fraction-out").textContent = `${e.target.value}%`; });
    $("tw-start").addEventListener("click", async () => {
      try { renderTwinkleStatus(await api("POST", "/api/twinkle/start", twinkleBody())); } catch (e) { toast(e.message, true); }
    });
    $("tw-stop").addEventListener("click", async () => {
      try { renderTwinkleStatus(await api("POST", "/api/twinkle/stop")); } catch (e) { toast(e.message, true); }
    });
    $("tw-save").addEventListener("click", () => saveRoutine({ kind: "twinkle", ...twinkleBody(),
      brightness: Number($("brightness").value) }, "Twinkle"));
    renderTwinkle();
    renderTwinkleStatus(st);
  }

  // ------------------------------------------------------------ schedule
  const DAYS = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"];
  function daysLabel(d) {
    const k = d.join(",");
    if (k === "0,1,2,3,4,5,6") return "every day";
    if (k === "0,1,2,3,4") return "weekdays";
    if (k === "5,6") return "weekends";
    return d.map((i) => DAYS[i]).join(" ");
  }
  function actionLabel(a) {
    if (a.type === "on") return "On";
    if (a.type === "off") return "Off";
    const r = (ui.routines || []).find((x) => x.id === a.routine_id);
    return r ? `Routine "${r.name}"` : "Routine (deleted)";
  }
  function renderActionOptions() {
    const sel = $("st-action");
    const keep = sel.value;
    sel.replaceChildren(el("option", { value: "on", text: "Turn on" }), el("option", { value: "off", text: "Turn off" }));
    for (const r of ui.routines || []) sel.append(el("option", { value: "routine:" + r.id, text: `Apply "${r.name}"` }));
    if ([...sel.options].some((o) => o.value === keep)) sel.value = keep;
    if (ui.schedule) renderSchedule(ui.schedule);
  }
  function stepFormBody() {
    const type = $("st-type").value, act = $("st-action").value;
    const body = {
      name: $("st-name").value.trim(),
      trigger: type === "time" ? { type, time: $("st-time").value } : { type, offset_min: Math.round(Number($("st-offset").value)) || 0 },
      days: [...document.querySelectorAll(".st-day")].filter((x) => x.checked).map((x) => Number(x.value)),
      action: act.startsWith("routine:") ? { type: "routine", routine_id: act.slice(8) } : { type: act },
    };
    if ($("st-bright-on").checked && act !== "off") body.brightness = Math.max(0, Math.min(100, Math.round(Number($("st-bright").value)) || 0));
    if (ui.editing) body.enabled = ui.editing.enabled;
    return body;
  }
  function syncStepForm() {
    const t = $("st-type").value;
    $("st-time-box").hidden = t !== "time"; $("st-offset-box").hidden = t === "time";
    const off = $("st-action").value === "off";
    $("st-bright-on").disabled = off; $("st-bright").disabled = off || !$("st-bright-on").checked;
  }
  function resetStepForm() {
    ui.editing = null;
    $("st-name").value = ""; $("st-type").value = "time"; $("st-time").value = "18:00"; $("st-offset").value = 0;
    for (const x of document.querySelectorAll(".st-day")) x.checked = true;
    $("st-action").value = "on"; $("st-bright-on").checked = false;
    $("st-save").textContent = "Add step"; $("step-box-title").textContent = "Add a step"; $("st-cancel").hidden = true;
    $("st-error").textContent = "";
    syncStepForm();
  }
  function editStep(s) {
    ui.editing = s;
    $("step-box").open = true;
    $("st-name").value = s.name || "";
    $("st-type").value = s.trigger.type;
    if (s.trigger.type === "time") $("st-time").value = s.trigger.time; else $("st-offset").value = s.trigger.offset_min || 0;
    for (const x of document.querySelectorAll(".st-day")) x.checked = s.days.includes(Number(x.value));
    $("st-action").value = s.action.type === "routine" ? "routine:" + s.action.routine_id : s.action.type;
    $("st-bright-on").checked = s.brightness != null; if (s.brightness != null) $("st-bright").value = s.brightness;
    $("st-save").textContent = "Save step"; $("step-box-title").textContent = "Edit step"; $("st-cancel").hidden = false;
    syncStepForm();
  }
  function renderSchedule(v) {
    ui.schedule = v;
    $("sched-released").hidden = !v.released_note; $("sched-released").textContent = v.released_note || "";
    $("sched-warning").hidden = !v.warning; $("sched-warning").textContent = v.warning || "";
    if (document.activeElement && !document.activeElement.id.startsWith("loc-")) {
      $("loc-name").value = v.location.name || ""; $("loc-lat").value = v.location.lat; $("loc-lon").value = v.location.lon;
    }
    $("sched-sun").textContent = `Today${v.location.name ? " in " + v.location.name : ""}: sunrise ${v.today.sunrise || "—"} · ` +
      `sunset ${v.today.sunset || "—"} · times are ${v.timezone} (DST handled)`;
    const ul = $("steps");
    ul.replaceChildren();
    $("steps-empty").hidden = v.steps.length > 0;
    for (const s of v.steps) {
      const what = `${s.trigger_label} · ${daysLabel(s.days)} · ${actionLabel(s.action)}` + (s.brightness != null ? ` · then ${s.brightness}%` : "");
      const meta = el("span", { className: "meta" }, el("div", { className: "name", text: s.name || s.trigger_label }),
        el("div", { className: "muted", text: what }));
      if (s.warning) meta.append(el("div", { className: "warn", text: "⚠ " + s.warning }));
      const en = el("input", { type: "checkbox", checked: s.enabled, title: "Enabled", "aria-label": `Enable ${s.name || s.trigger_label}`,
        on: { change: (e) => saveStep(s.id, { ...stepPayload(s), enabled: e.target.checked }) } });
      const selected = ui.selectedStep && ui.selectedStep.id === s.id ? " selected" : "";
      const li = el("li", { className: (s.enabled ? "" : "steps-off") + selected, "data-step": s.id,
        on: { click: (e) => { if (e.target.closest("button, input")) return; selectStep(s); } } }, en, meta,
        el("span", { className: "next", text: s.enabled ? (s.next_run_label ? `Next: ${s.next_run_label}` : "No upcoming run") : "Disabled" }),
        el("button", { type: "button", className: "ghost small", text: "Run now", on: { click: () => { selectStep(s); runStep(s); } } }),
        el("button", { type: "button", className: "ghost small", text: "Edit", on: { click: () => editStep(s) } }),
        el("button", { type: "button", className: "ghost small", text: "Delete", on: { click: () => deleteStep(s) } }));
      ul.append(li);
    }
    const h = $("sched-history");
    h.replaceChildren();
    $("history-empty").hidden = v.history.length > 0;
    for (const e of v.history.slice(0, 8)) {
      const when = new Date(e.at).toLocaleString([], { weekday: "short", hour: "2-digit", minute: "2-digit" });
      h.append(el("li", { className: e.result, text: `${when} · ${e.name} · ${e.action} · ${e.result}${e.why ? " (" + e.why + ")" : ""}` }));
    }
  }
  const stepPayload = (s) => {
    const out = { name: s.name || "", enabled: s.enabled, days: s.days, trigger: s.trigger, action: s.action };
    if (s.brightness != null) out.brightness = s.brightness;
    return out;
  };
  // Latest request wins: loadSchedule runs from several places (30 s poll, routine reloads, Release,
  // after a save). Under load an older GET could answer after the one started after a save and put back a
  // list without the new step (WebKit smoke: "#steps li" never appeared). Older responses are dropped.
  let schedReq = 0;
  async function loadSchedule() {
    const id = ++schedReq;
    try {
      const v = await api("GET", "/api/schedule");
      if (id === schedReq) renderSchedule(v);
    } catch (e) { if (id === schedReq) toast(e.message, true); }
  }
  async function saveStep(id, body) {
    try {
      if (id) await api("PUT", `/api/schedule/steps/${encodeURIComponent(id)}`, body);
      else await api("POST", "/api/schedule/steps", body);
      return loadSchedule().then(() => true);
    } catch (e) { $("st-error").textContent = e.message; toast(e.message, true); return false; }
  }
  async function runStep(s) {
    try {
      const r = await api("POST", `/api/schedule/steps/${encodeURIComponent(s.id)}/run`);
      toast(`Step ran: ${r.result}${r.entry && r.result !== "sent" ? " (" + r.entry.why + ")" : ""}`, r.result !== "sent");
      loadSchedule();
    } catch (e) { toast(e.message, true); }
  }
  async function deleteStep(s) {
    if (!window.confirm(`Delete step "${s.name || s.trigger_label}"?`)) return;
    try { await api("DELETE", `/api/schedule/steps/${encodeURIComponent(s.id)}`); loadSchedule(); } catch (e) { toast(e.message, true); }
  }
  function initSchedule() {
    $("st-type").addEventListener("change", syncStepForm);
    $("st-action").addEventListener("change", syncStepForm);
    $("st-bright-on").addEventListener("change", syncStepForm);
    const setDays = (on) => { for (const x of document.querySelectorAll(".st-day")) x.checked = on.includes(Number(x.value)); };
    $("st-every").addEventListener("click", () => setDays([0, 1, 2, 3, 4, 5, 6]));
    $("st-weekdays").addEventListener("click", () => setDays([0, 1, 2, 3, 4]));
    $("st-weekends").addEventListener("click", () => setDays([5, 6]));
    $("st-cancel").addEventListener("click", resetStepForm);
    $("st-save").addEventListener("click", async () => {
      $("st-error").textContent = "";
      const body = stepFormBody();
      if (!body.days.length) { $("st-error").textContent = "Pick at least one day."; return; }
      if (await saveStep(ui.editing && ui.editing.id, body)) { toast(ui.editing ? "Step saved" : "Step added"); resetStepForm(); }
    });
    $("loc-save").addEventListener("click", async () => {
      try {
        const v = await api("POST", "/api/schedule/location", { name: $("loc-name").value.trim(),
          lat: Number($("loc-lat").value), lon: Number($("loc-lon").value) });
        $("loc-save").focus();
        schedReq++;              // this answer is newer than any GET still in flight
        renderSchedule(v);
        toast(v.location_warning || "Location saved", !!v.location_warning);
      } catch (e) { toast(e.message, true); }
    });
    resetStepForm();
    setInterval(loadSchedule, 30000);
  }


  // ------------------------------------------------------------ tabs + action bar
  const TABS = ["solid", "effects", "pattern", "routines", "experimental"];
  const TAB_STORAGE = "rgbctl.tab";

  function effectIdHex(code) {
    return Number(code).toString(16).padStart(2, "0");
  }
  function artSlot(id, reduced, still = false) {
    // The <img> must stay rendered while it loads: a lazy image inside a display:none box is never
    // fetched. The CSS placeholder is only switched on after every candidate failed.
    // still: start on the static frame and animate only on demand (slot.setMotion). The Effects grid has
    // ~230 cards; animating every blurred SVG at once pinned WebKit's main thread (14 fps on an idle
    // machine, clicks not handled for 30 s under load: a WebKit loading issue).
    const slot = el("span", { className: "fx-art", "data-effect-id": id, title: id });
    const img = el("img", { alt: "", width: 96, height: 64, loading: "lazy" });
    const anim = `/static/effects/${id}.svg`, calm = `/static/effects/${id}.static.svg`;
    const tries = reduced || still ? [calm, anim, `/static/effects/${id}.webp`] : [anim, `/static/effects/${id}.webp`];
    let moving = false;
    const applyMotion = () => {
      if (reduced || !still || !slot.dataset.loaded || slot.classList.contains("fallback")) return;
      const want = moving ? anim : calm;
      if (img.src.endsWith(want)) return;
      i = tries.indexOf(want);
      img.src = want;
    };
    slot.setMotion = (on) => { moving = !!on; applyMotion(); };
    let i = 0;
    img.addEventListener("error", () => {
      i += 1;
      if (i < tries.length) img.src = tries[i];
      else { img.remove(); slot.classList.add("fallback"); }
    });
    img.addEventListener("load", () => { slot.classList.remove("fallback"); slot.dataset.loaded = "1"; applyMotion(); });
    img.src = tries[0];
    slot.append(img);
    return slot;
  }
  function effectArtSlot(code, reduced) {
    return artSlot(effectIdHex(code), reduced, true);
  }
  // Effect cards animate while hovered or focused, and while they are the active effect, only while the
  // Effects tab is shown: WebKit keeps running the animation of an SVG <img> inside a hidden panel.
  function setCardMotion(card, hover) {
    const art = card.querySelector(".fx-art");
    const shown = !$("panel-effects").hidden;
    if (art && art.setMotion) art.setMotion(shown && (hover || card.getAttribute("aria-pressed") === "true"));
  }
  function fillArtSlot(host, id, reduced) {
    if (!host) return;
    host.replaceChildren(artSlot(id, reduced));
  }

  function showTab(name, { persist = true } = {}) {
    if (!TABS.includes(name)) name = "solid";
    ui.tab = name;
    for (const t of TABS) {
      const tab = $("tab-" + t);
      const panel = $("panel-" + t);
      const on = t === name;
      if (tab) {
        tab.setAttribute("aria-selected", on ? "true" : "false");
        tab.tabIndex = on ? 0 : -1;
      }
      if (panel) panel.hidden = !on;
    }
    for (const card of document.querySelectorAll("#effect-families .fx-card[aria-pressed=true]")) setCardMotion(card, false);
    if (persist) {
      try { localStorage.setItem(TAB_STORAGE, name); } catch (_) { /* ignore */ }
      const hash = "#" + name;
      if (location.hash !== hash) history.replaceState(null, "", hash);
    }
    updateActionBar();
  }
  function initTabs() {
    const fromHash = (location.hash || "").replace(/^#/, "");
    let initial = TABS.includes(fromHash) ? fromHash : null;
    if (!initial) {
      try { initial = localStorage.getItem(TAB_STORAGE); } catch (_) { initial = null; }
    }
    showTab(initial || "solid", { persist: false });
    $("tab-list").addEventListener("click", (e) => {
      const btn = e.target.closest("[role=tab]");
      if (btn && btn.dataset.tab) { showTab(btn.dataset.tab); btn.focus(); }
    });
    $("tab-list").addEventListener("keydown", (e) => {
      const i = TABS.indexOf(ui.tab);
      if (e.key === "ArrowRight" || e.key === "ArrowLeft") {
        e.preventDefault();
        const next = TABS[(i + (e.key === "ArrowRight" ? 1 : TABS.length - 1)) % TABS.length];
        showTab(next);
        $("tab-" + next).focus();
      } else if (e.key === "Home") { e.preventDefault(); showTab(TABS[0]); $("tab-solid").focus(); }
      else if (e.key === "End") { e.preventDefault(); showTab(TABS[TABS.length - 1]); $("tab-experimental").focus(); }
    });
    window.addEventListener("hashchange", () => {
      const name = (location.hash || "").replace(/^#/, "");
      if (TABS.includes(name)) showTab(name);
    });
    document.addEventListener("keydown", (e) => {
      if ((e.metaKey || e.ctrlKey) && e.key >= "1" && e.key <= "5") {
        e.preventDefault();
        showTab(TABS[Number(e.key) - 1]);
      }
    });
  }
  function initInApp() {
    if (new URLSearchParams(location.search).get("app") === "1") document.documentElement.classList.add("in-app");
    // Unified title bar + toolbar: dragging any empty part moves the native window (WKWebView ignores app-region).
    for (const id of ["app-header", "toolbar"]) {
      const bar = $(id);
      if (!bar) continue;
      bar.addEventListener("mousedown", (e) => {
        const w = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.rgbctlDrag;
        if (!w || e.button !== 0) return;
        if (e.target.closest("button, a, input, select, textarea, [role=tab], [role=status]")) return;
        try { w.postMessage({}); } catch (_) { /* ignore */ }
      });
    }
  }
  // Appearance: follow macOS (prefers-color-scheme) unless the user picks Light or Dark (stored locally).
  const THEME_STORAGE = "rgbctl.theme";
  function applyTheme(v) {
    if (v === "light" || v === "dark") document.documentElement.dataset.theme = v;
    else delete document.documentElement.dataset.theme;
  }
  function initTheme() {
    let v = "system";
    try { v = localStorage.getItem(THEME_STORAGE) || "system"; } catch (_) { /* ignore */ }
    applyTheme(v);
    const sel = $("appearance");
    if (!sel) return;
    sel.value = v;
    sel.addEventListener("change", () => {
      applyTheme(sel.value);
      try { localStorage.setItem(THEME_STORAGE, sel.value); } catch (_) { /* ignore */ }
    });
  }
  // Native-looking sliders: WebKit/Blink need the filled part as a CSS variable.
  function syncRange(r) {
    if (!r) return;
    const min = Number(r.min || 0), max = Number(r.max || 100), v = Number(r.value);
    r.style.setProperty("--pct", `${max > min ? ((v - min) / (max - min)) * 100 : 0}%`);
  }
  function initRanges() {
    document.addEventListener("input", (e) => { if (e.target.matches && e.target.matches("input[type=range]")) syncRange(e.target); }, true);
    const all = () => document.querySelectorAll("input[type=range]").forEach(syncRange);
    all();
    setInterval(all, 1000);      // values set from code (routines, settings) without an input event
  }

  function applyChrome(state) {
    if (!state) return;
    ui.chrome.prestep = state.prestep || null;
    ui.chrome.release_timer = state.release_timer || null;
    ui.chrome.last_state = state.last_state || null;
    ui.chrome.menubar = state.menubar || null;
    ui.chrome.warnings = state.warnings || [];
    ui.chrome.keep_awake = state.keep_awake || null;
    ui.chrome.restore_last_state = state.restore_last_state;
  }
  async function refreshChrome() {
    try {
      const state = await api("GET", "/api/state");
      applyChrome(state);
      if (state.status) {
        // update without toggling schedule reload side-effects more than renderStatus already does
        renderStatus(state.status);
      }
      updateActionBar();
    } catch (_) { /* ignore poll failures; EventSource handles server-down */ }
  }

  function selectRoutine(r) {
    ui.selectedRoutine = r;
    ui.selectedStep = null;
    for (const li of document.querySelectorAll("#routines li")) li.classList.toggle("selected", li.dataset.routine === r.id);
    for (const li of document.querySelectorAll("#steps li")) li.classList.remove("selected");
    updateActionBar();
  }
  function selectStep(s) {
    ui.selectedStep = s;
    ui.selectedRoutine = null;
    for (const li of document.querySelectorAll("#steps li")) li.classList.toggle("selected", li.dataset.step === s.id);
    for (const li of document.querySelectorAll("#routines li")) li.classList.remove("selected");
    updateActionBar();
  }

  function sendSpec() {
    const tab = ui.tab;
    if (tab === "solid") return { label: "Send color", path: "/api/color", body: { color: $("color").value } };
    if (tab === "effects") {
      if (ui.effect == null) return { label: "Send effect", disabled: "Pick an effect to send" };
      return { label: "Send effect", path: "/api/effect", body: { code: ui.effect } };
    }
    if (tab === "pattern") return { label: "Send pattern", path: "/api/pattern", body: typeof patternBody === "function" ? patternBody() : null };
    if (tab === "routines") {
      if (ui.selectedRoutine) return { label: "Run routine", path: `/api/routines/${encodeURIComponent(ui.selectedRoutine.id)}/apply`, body: {} };
      if (ui.selectedStep) return { label: "Run step", path: `/api/schedule/steps/${encodeURIComponent(ui.selectedStep.id)}/run`, body: {} };
      if (ui.schedule && ui.schedule.desired) {
        return { label: "Run current step", path: `/api/schedule/steps/${encodeURIComponent(ui.schedule.desired.id)}/run`, body: {} };
      }
      return { label: "Send", disabled: "Select a routine or schedule step" };
    }
    if (tab === "experimental") return { label: "Start twinkle", path: "/api/twinkle/start", body: typeof twinkleBody === "function" ? twinkleBody() : {} };
    return { label: "Send", disabled: "Nothing to send" };
  }

  function updateActionBar() {
    const bar = $("action-bar");
    const send = $("action-send");
    const statusEl = $("action-status");
    const count = $("release-countdown");
    if (!bar || !send) return;
    const s = ui.status || {};
    const parts = [];
    const ble = bleState(s);
    if (ble) parts.push(s.message || BLE_TITLE[ble]);
    else if (s.state === "released") parts.push(s.message || "Released — lights free for other apps");
    else parts.push((s.state && ({ connected: "Connected", connecting: "Connecting…", disconnected: "Disconnected", unavailable: "Not connected" }[s.state] || s.state)) || "Starting…");
    if (s.device) parts.push(s.device);
    if (s.retry_in) parts.push(`retry in ${Math.round(s.retry_in)}s`);
    const pre = ui.chrome.prestep;
    if (pre && pre.status && pre.status !== "idle" && (pre.status === "reconnecting" || pre.started)) {
      let when = pre.at || "";
      try { if (pre.at) when = new Date(pre.at).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" }); } catch (_) { /* keep */ }
      parts.push(`Reconnecting for ${pre.step || "next step"} at ${when}`);
    }
    if (s.state === "released" && ui.schedule && ui.schedule.desired) {
      parts.push(`Schedule: ${ui.schedule.desired.name} at ${ui.schedule.desired.at} will apply on Connect`);
    }
    const mb = ui.chrome.menubar;
    if (mb && mb.expected && !mb.active && mb.error) parts.push("Menu bar: " + mb.error);
    for (const w of ui.chrome.warnings || []) {
      const msg = typeof w === "string" ? w : (w && w.message);
      if (msg) parts.push(msg);
    }
    const timer = ui.chrome.release_timer;
    const hint = $("release-hint");
    if (hint) {   // L21: pre-step ends a Release (by design); say so where the Release is chosen
      const lead = Number(pre && pre.lead_s) || 60;
      const early = lead % 60 === 0 ? `${lead / 60} min` : `${lead} s`;
      setText(hint, `A scheduled step will reconnect ${early} early.`);
      if (count) count.title = hint.textContent;
    }
    if (count) {
      if (timer && timer.mode === "timed" && timer.remaining_s != null) {
        const m = Math.floor(timer.remaining_s / 60), sec = timer.remaining_s % 60;
        count.hidden = false;
        setText(count, `Reconnect in ${m}:${String(sec).padStart(2, "0")}`);
      } else { count.hidden = true; setText(count, ""); }
    }
    setText(statusEl, parts.filter(Boolean).join(" · "));
    const bh = $("ble-help");
    if (bh) {   // Bluetooth denied / off / missing: say so, offer the settings pane (denied) and a retry
      if (bh.hidden !== !ble) bh.hidden = !ble;
      if (ble) setText($("ble-title"), BLE_TITLE[ble]);
      const showOpen = ble === "denied";
      if ($("ble-open").hidden !== !showOpen) $("ble-open").hidden = !showOpen;
      if ($("link-btn") && $("link-btn").hidden !== !!ble) $("link-btn").hidden = !!ble;
      if ($("release-menu") && $("release-menu").hidden !== !!ble) $("release-menu").hidden = !!ble;
    }

    const spec = sendSpec();
    setText(send, spec.label);
    let reason = "";
    if (ble) reason = BLE_TITLE[ble];
    else if (s.state === "released") reason = "Released — Connect to send";
    else if (s.state && s.state !== "connected") reason = "Disconnected";
    else if (spec.disabled) reason = spec.disabled;
    send.disabled = !!reason;
    send.title = reason;
    send.dataset.reason = reason;
  }

  async function sendCurrent() {
    const send = $("action-send");
    if (send.disabled) return;
    const spec = sendSpec();
    if (!spec.path) return;
    const r = await cmd(spec.path, spec.body);
    if (!r) return;
    if (spec.path === "/api/pattern" && r.coverage && (r.coverage.note || r.coverage.warning)) {
      toast("Pattern sent. " + (r.coverage.note || r.coverage.warning), true, 9000);
    } else if (spec.path === "/api/twinkle/start") {
      renderTwinkleStatus(r);
    } else {
      toast(spec.label.replace(/^Send /, "Sent ").replace(/^Start /, "Started ").replace(/^Run /, "Ran "));
    }
    updateActionBar();
  }

  function initActionBar() {
    $("ble-open").addEventListener("click", () => api("POST", "/api/bluetooth/open-settings")
      .then(() => toast("Opened System Settings › Privacy & Security › Bluetooth. Allow RGB Lights, then Try again."))
      .catch((e) => toast(e.message, true, 9000)));
    $("ble-retry").addEventListener("click", () => cmd("/api/connect"));
    if ($("link-btn")) $("link-btn").addEventListener("click", () => {
      if (ui.status && ui.status.state === "released") cmd("/api/connect");
      else cmd("/api/release");
      const menu = $("release-menu");
      if (menu) menu.open = false;
    });
    if ($("release-menu")) $("release-menu").addEventListener("click", (e) => {
      const b = e.target.closest("[data-release-s]");
      if (!b) return;
      e.preventDefault();
      const raw = b.getAttribute("data-release-s");
      const body = raw === "" ? { until: "reconnect" } : { for_s: Number(raw) };
      cmd("/api/release", body);
      $("release-menu").open = false;
    });
    $("action-send").addEventListener("click", () => sendCurrent());
    document.addEventListener("keydown", (e) => {
      if ((e.metaKey || e.ctrlKey) && e.key === "Enter") {
        e.preventDefault();
        sendCurrent();
      }
    });
  }

  function initRestoreLast(state) {
    const box = $("restore-last");
    if (!box) return;
    box.checked = state.restore_last_state !== false;
    const note = $("restore-last-note");
    const ls = state.last_state || {};
    note.textContent = ls.kind ? `Last saved: ${ls.kind}` : "No last state saved yet";
    box.addEventListener("change", async () => {
      try {
        const r = await api("POST", "/api/app-settings", { restore_last_state: box.checked });
        box.checked = r.restore_last_state !== false;
      } catch (e) { toast(e.message, true); box.checked = !box.checked; }
    });
  }

  // ------------------------------------------------------------ boot
  async function boot() {
    initTheme();
    initTabs();
    initInApp();
    initRanges();
    initActionBar();
    initBasics();
    try {
      const [state, fx, diy, settings, tws] = await Promise.all([api("GET", "/api/state"), api("GET", "/api/effects"),
        api("GET", "/api/diy"), api("GET", "/api/settings"), api("GET", "/api/twinkle")]);
      ui.totalPixels = state.total_pixels;
      ui.bannerDelay = state.banner_delay_s;
      ui.spacingMs = state.spacing_ms;
      if (state.routines_warning) { $("routines-warning").textContent = state.routines_warning; $("routines-warning").hidden = false; }
      ui.maxSections = state.max_sections;
      if (Array.isArray(state.swatches) && state.swatches.length) ui.swatches = state.swatches;
      setVividUi(state.vivid !== false);
      ui.minColorsFull = state.min_colors_full_coverage;
      applyChrome(state);
      applyPowerInfo(state.power_state);
      renderStatus(state.status);
      initEffects(fx);
      initPattern(diy);
      initStrip(settings);
      initPainter(settings);
      initTwinkle(tws);
      initSchedule();
      initVivid();
      initRestoreLast(state);
      initColorTools();
      updateActionBar();
    } catch (e) { toast(e.message, true); }
    initDevice();
    initConnLog();
    connectEvents();
    loadRoutines().then(loadSchedule);
    setInterval(refreshChrome, 2000);
    setInterval(refreshPower, 2000);   // other phones / schedules can change the remembered power
  }
  document.addEventListener("DOMContentLoaded", boot);
})();
