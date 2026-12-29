// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
"use strict";
(function () {
  var nets = document.getElementById("nets");
  if (nets) {
    nets.addEventListener("change", function () {
      if (nets.value) document.getElementById("ssid").value = nets.value;
    });
  }
  var st = document.getElementById("st");
  if (!st) return;
  var afterSave = document.title.indexOf("Connecting") === 0;
  var timer = setInterval(async function () {
    try {
      var res = await fetch("/api/wifi/status", { cache: "no-store" });
      if (res.status === 401) { location.href = "/login?next=/wifi"; return; }
      var j = await res.json();
      if (j.connected) {
        st.textContent = "";
        var line = document.createElement("div");
        line.textContent = "Connected to " + j.ssid + ".";
        var a = document.createElement("a");
        a.href = "http://" + j.ip + "/";
        a.textContent = "http://" + j.ip + "/";
        var b = document.createElement("a");
        b.href = "http://" + (j.hostname || "rgb-lights.local") + "/";
        b.textContent = "http://" + (j.hostname || "rgb-lights.local") + "/";
        var p = document.createElement("div");
        p.append("Open ", a, " or ", b, " from your home Wi-Fi.");
        st.append(line, p);
        if (afterSave && j.ap_active && j.ap_stops_in >= 0) {
          var g = document.createElement("div");
          g.textContent = "This setup network stays on for about " + j.ap_stops_in + " more seconds, then turns off.";
          st.append(g);
        } else {
          clearInterval(timer);
        }
        return;
      }
      var m = "Status: " + j.state;
      if (j.state === "failed") {
        m += ". Check name and password and try again.";
        clearInterval(timer);
      }
      st.textContent = m;
    } catch (e) { /* board may be switching networks */ }
  }, 2000);
})();
