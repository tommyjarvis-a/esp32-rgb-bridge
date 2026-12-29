// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
"use strict";
(function () {
  var paired = document.getElementById("paired");
  var note = document.getElementById("scan-note");
  var list = document.getElementById("results");

  function showPaired(p) {
    paired.textContent = "";
    if (p && p.saved) {
      paired.textContent = "Saved controller: " + (p.name || "(no name)") + " · " + p.address;
    } else if (p && p.configured_address) {
      paired.textContent = "No controller saved on this page. Using CONTROLLER_BLE_ADDRESS " + p.configured_address + " from secrets.h.";
    } else {
      paired.textContent = "No controller saved. The ESP32 looks for a controller whose name starts with " + ((p && p.auto_name_prefix) || "MELK-OF21") + ".";
    }
  }

  async function loadPaired() {
    try {
      var r = await fetch("/api/bluetooth/paired", { cache: "no-store" });
      if (r.status === 401) { location.href = "/login?next=/pair"; return; }
      showPaired(await r.json());
    } catch (e) {
      paired.textContent = "Could not read the saved controller.";
    }
  }

  function render(devices) {
    list.textContent = "";
    if (!devices.length) {
      note.textContent = "No compatible controllers found. Make sure the lights are on and no phone app is connected to them.";
      return;
    }
    note.textContent = devices.length + " compatible controller" + (devices.length === 1 ? "" : "s") + " found.";
    devices.forEach(function (d) {
      var li = document.createElement("li");
      var label = document.createElement("span");
      label.textContent = (d.name || "(no name)") + " · " + d.address + " · " + d.rssi + " dBm ";
      var b = document.createElement("button");
      b.type = "button";
      b.textContent = "Use this controller";
      b.addEventListener("click", async function () {
        b.disabled = true;
        try {
          var r = await fetch("/api/bluetooth/pair", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ address: d.address })
          });
          var j = await r.json();
          if (!r.ok) { note.textContent = j.detail || ("Could not save (HTTP " + r.status + ")."); b.disabled = false; return; }
          note.textContent = "Saved. The ESP32 is connecting to it.";
          showPaired(j.paired);
        } catch (e) {
          note.textContent = "Could not reach the ESP32.";
          b.disabled = false;
        }
      });
      li.append(label, b);
      list.append(li);
    });
  }

  async function poll() {
    for (var i = 0; i < 20; i++) {
      await new Promise(function (ok) { setTimeout(ok, 700); });
      var r = await fetch("/api/bluetooth/scan", { cache: "no-store" });
      var j = await r.json();
      if (j.state === "done") { render(j.devices || []); return; }
    }
    note.textContent = "The scan did not finish. Try again.";
  }

  document.getElementById("scan").addEventListener("click", async function () {
    note.textContent = "Scanning…";
    list.textContent = "";
    try {
      var r = await fetch("/api/bluetooth/scan", { method: "POST" });
      if (!r.ok) { note.textContent = "Scan failed (HTTP " + r.status + ")."; return; }
      await poll();
    } catch (e) {
      note.textContent = "Could not reach the ESP32.";
    }
  });

  document.getElementById("forget").addEventListener("click", async function () {
    if (!confirm("Forget the saved controller and go back to automatic discovery?")) return;
    try {
      var r = await fetch("/api/bluetooth/forget", { method: "POST" });
      var j = await r.json();
      if (!r.ok) { note.textContent = j.detail || "Could not forget the controller."; return; }
      note.textContent = "Saved controller forgotten.";
      showPaired(j.paired);
    } catch (e) {
      note.textContent = "Could not reach the ESP32.";
    }
  });

  loadPaired();
})();

document.addEventListener("DOMContentLoaded", function () {
  var b = document.getElementById("sign-out");
  if (b) b.addEventListener("click", function () { window.rgbAuth.signOut(); });
});
