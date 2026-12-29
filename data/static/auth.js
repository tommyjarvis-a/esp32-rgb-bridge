// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
// Sign-in handling for the RGB Lights page.
// Signing in creates a server-side session. The browser keeps only a random session ID,
// in an HttpOnly cookie that scripts cannot read. The access token itself is not stored.
"use strict";
(function () {
  try { localStorage.removeItem("rgb-access-token"); } catch (e) { /* old stored token, no longer used */ }

  var nativeFetch = window.fetch.bind(window);
  function withAuth(opts) {
    opts = Object.assign({}, opts || {});
    var h = new Headers(opts.headers || {});
    h.set("X-Requested-With", "RGBLights");
    opts.headers = h;
    if (!opts.credentials) opts.credentials = "same-origin";
    return opts;
  }
  window.fetch = function (input, opts) { return nativeFetch(input, withAuth(opts)); };

  var open = XMLHttpRequest.prototype.open;
  var send = XMLHttpRequest.prototype.send;
  var setHeader = XMLHttpRequest.prototype.setRequestHeader;
  XMLHttpRequest.prototype.open = function () { this.__rgbAuth = true; return open.apply(this, arguments); };
  XMLHttpRequest.prototype.send = function (body) {
    if (this.__rgbAuth) {
      try { setHeader.call(this, "X-Requested-With", "RGBLights"); } catch (e) { /* ignore */ }
      if (body instanceof FormData) {
        var pw = window.rgbAuth.otaPassword();
        if (pw) { try { setHeader.call(this, "X-OTA-Password", pw); } catch (e) { /* ignore */ } }
      }
    }
    return send.apply(this, arguments);
  };

  function login(token) {
    return nativeFetch("/api/login", {
      method: "POST",
      credentials: "same-origin",
      headers: { "Content-Type": "application/json", "X-Requested-With": "RGBLights" },
      body: JSON.stringify({ token: token })
    });
  }

  function showSignOutError(text) {
    var note = document.getElementById("sign-out-note");
    if (!note) {
      note = document.createElement("p");
      note.id = "sign-out-note";
      note.className = "muted device-note";
      note.setAttribute("role", "alert");
      var b = document.getElementById("sign-out");
      if (b && b.parentNode) b.parentNode.insertBefore(note, b.nextSibling);
      else document.body.append(note);
    }
    note.textContent = text;
  }

  async function signOut() {
    var b = document.getElementById("sign-out");
    if (b) b.disabled = true;
    var ok = false;
    var why = "";
    try {
      var res = await fetch("/api/logout", { method: "POST" });
      ok = res.ok;
      if (!ok) why = "Sign-out failed (HTTP " + res.status + "). You are still signed in.";
    } catch (e) {
      why = "Sign-out failed: could not reach the ESP32. You are still signed in.";
    }
    if (b) b.disabled = false;
    if (!ok) { showSignOutError(why); return; }
    try { localStorage.removeItem("rgb-access-token"); } catch (e) { /* ignore */ }
    location.href = "/login";
  }

  window.rgbAuth = {
    login: login,
    signOut: signOut,
    otaPassword: function () {
      var el = document.getElementById("ota-password");
      return el ? el.value : "";
    }
  };

  function showLogin(message) {
    if (document.getElementById("rgb-login")) return;
    var box = document.createElement("div");
    box.id = "rgb-login";
    box.className = "rgb-login";
    var form = document.createElement("form");
    var title = document.createElement("h2");
    title.textContent = "Sign in to RGB Lights";
    var help = document.createElement("p");
    help.textContent = "Enter the access token from BRIDGE_API_TOKEN in include/secrets.h. This browser stays signed in for 12 hours.";
    var input = document.createElement("input");
    input.type = "password";
    input.autocomplete = "current-password";
    input.required = true;
    input.setAttribute("aria-label", "Access token");
    var btn = document.createElement("button");
    btn.type = "submit";
    btn.textContent = "Sign in";
    var note = document.createElement("p");
    note.className = "rgb-login-note";
    note.textContent = message || "";
    form.append(title, help, input, btn, note);
    box.append(form);
    document.body.append(box);
    input.focus();
    form.addEventListener("submit", async function (ev) {
      ev.preventDefault();
      btn.disabled = true;
      note.textContent = "Checking…";
      try {
        var res = await login(input.value.trim());
        if (res.ok) { location.reload(); return; }
        var d = null; try { d = await res.json(); } catch (e) { /* ignore */ }
        if (res.status === 429) note.textContent = (d && d.detail) || "Too many wrong attempts. Try again later.";
        else note.textContent = res.status === 401 ? "That access token is not right." : "Sign-in failed (HTTP " + res.status + ").";
      } catch (e) {
        note.textContent = "Could not reach the ESP32.";
      }
      btn.disabled = false;
    });
  }

  function addSignOut() {
    if (document.getElementById("sign-out")) return;
    var b = document.createElement("button");
    b.type = "button";
    b.id = "sign-out";
    b.className = "btn small sign-out";
    b.textContent = "Sign out";
    b.addEventListener("click", signOut);
    var host = document.getElementById("device-card") || document.body;
    host.append(b);
  }

  async function ensureSignedIn() {
    addSignOut();
    try {
      var probe = await nativeFetch("/api/status", { credentials: "same-origin", cache: "no-store" });
      if (probe.status === 401) showLogin("");
      if (probe.status === 429) showLogin("Too many wrong attempts. Try again later.");
    } catch (e) { /* offline */ }
  }

  document.addEventListener("DOMContentLoaded", ensureSignedIn);
})();
