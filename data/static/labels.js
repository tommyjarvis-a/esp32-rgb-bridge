// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
(function () {
  var map = {"Solid Color":"Solid","Pattern Designer":"Pattern","Experimental":"Extra"};
  function apply() {
    var phone = window.matchMedia("(max-width: 760px)").matches;
    document.querySelectorAll("#tab-list [role=tab]").forEach(function (b) {
      var full = b.getAttribute("data-full") || b.textContent.trim();
      b.setAttribute("data-full", full);
      var label = phone && map[full] ? map[full] : full;
      b.childNodes.forEach(function (n) { if (n.nodeType === 3) n.nodeValue = ""; });
      b.appendChild(document.createTextNode(label));
    });
  }
  apply();
  window.matchMedia("(max-width: 760px)").addEventListener("change", apply);
})();
