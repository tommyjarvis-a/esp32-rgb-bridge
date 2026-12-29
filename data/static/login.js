// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
"use strict";
(function () {
  var form = document.getElementById("login-form");
  var note = document.getElementById("login-note");
  // Only these pages on this board may be opened after sign-in.
  var allowed = ["/", "/wifi", "/pair"];
  var next = new URLSearchParams(location.search).get("next") || "/";
  if (allowed.indexOf(next) < 0) next = "/";
  form.addEventListener("submit", async function (ev) {
    ev.preventDefault();
    var token = document.getElementById("token").value.trim();
    note.textContent = "Checking…";
    try {
      var res = await fetch("/api/login", {
        method: "POST",
        credentials: "same-origin",
        headers: { "Content-Type": "application/json", "X-Requested-With": "RGBLights" },
        body: JSON.stringify({ token: token })
      });
      if (res.ok) {
        try { localStorage.removeItem("rgb-access-token"); } catch (e) { /* ignore */ }
        location.href = next;
        return;
      }
      var d = null; try { d = await res.json(); } catch (e) { /* ignore */ }
      if (res.status === 429) note.textContent = (d && d.detail) || "Too many wrong attempts. Try again later.";
      else note.textContent = res.status === 401 ? "That access token is not right." : "Sign-in failed (HTTP " + res.status + ").";
    } catch (e) {
      note.textContent = "Could not reach the ESP32.";
    }
  });
})();
