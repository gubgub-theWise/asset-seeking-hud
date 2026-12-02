// hudbridge.js
// Loaded by the Godot web export (Export > Web > HTML > Head Include).
// Does MQTT (wss) and Web NFC in the browser; Godot reads window.hud.state() and only draws.
// Topics (root uwbhud-7f3a):
//   blue/pos      <- {"id","x","y","t"} from the scanner (retained)
//   blue/nodes    <- optional {"nodes":[{"x","y"},...]} (retained)
//   assets/<id>   <-> {"id","label","x","y","t"} one per tag (retained); empty payload = removed
//   target        <-> {"id","label","by","lock","t"} asset to go find, set by manager (Ignition) or operator
//                     (label buttons under the map, or tapping a square on the minimap); id "" = none (retained)
//                     lock true (manager only) = operator cannot change or clear it
// Asset label: text record written on the tag if present, else serial digits 3-8.
(function () {
  const BROKER = "wss://broker.emqx.io:8084/mqtt";
  const ROOT = "uwbhud-7f3a";
  const MQTT_LIB = "https://unpkg.com/mqtt@5/dist/mqtt.min.js";
  const FRESH_MS = 3000;   // position older than this is not used for a new asset

  const st = {
    mqtt: "loading",
    nfc: "off",
    op: null,        // latest scanner position {x, y}
    opT: 0,          // Date.now() when it arrived (0 = retained/old)
    assets: {},      // id -> record
    nodes: [],
    target: null,    // {id, label, by, t} or null
    msg: "",         // short status shown in the HUD
    msgT: 0,
  };
  let client = null;
  let nfcBtn = null;
  let bar = null;
  let chips = null;     // asset label buttons under the control buttons
  let chipKey = "";

  function say(text) { st.msg = text; st.msgT = Date.now(); }
  function buzz(pattern) { if (navigator.vibrate) navigator.vibrate(pattern); }

  // ---------- MQTT ----------
  function loadMqtt() {
    const s = document.createElement("script");
    s.src = MQTT_LIB;
    s.onload = connect;
    s.onerror = () => { st.mqtt = "lib failed"; };
    document.head.appendChild(s);
  }

  function connect() {
    st.mqtt = "connecting";
    client = mqtt.connect(BROKER, {
      clientId: "hud-" + Math.random().toString(16).slice(2, 10),
      clean: true,
      reconnectPeriod: 2000,
      connectTimeout: 10000,
    });
    client.on("connect", () => {
      st.mqtt = "ok";
      client.subscribe([ROOT + "/blue/pos", ROOT + "/blue/nodes", ROOT + "/assets/+", ROOT + "/target"]);
    });
    client.on("reconnect", () => { st.mqtt = "connecting"; });
    client.on("offline", () => { st.mqtt = "offline"; });
    client.on("close", () => { if (st.mqtt === "ok") st.mqtt = "offline"; });
    client.on("message", (topic, payload, packet) => {
      const txt = payload.toString();
      if (topic === ROOT + "/blue/pos") {
        try {
          const p = JSON.parse(txt);
          st.op = { x: p.x, y: p.y };
          st.opT = packet && packet.retain ? 0 : Date.now();
        } catch (e) { /* ignore bad JSON */ }
      } else if (topic === ROOT + "/blue/nodes") {
        try { st.nodes = JSON.parse(txt).nodes || []; } catch (e) { /* ignore */ }
      } else if (topic === ROOT + "/target") {
        try {
          const t = JSON.parse(txt || "{}");
          const changed = !st.target || !t.id || st.target.id !== t.id;
          st.target = t && t.id ? t : null;
          if (st.target && st.target.by === "manager" && (changed || st.target.lock)) {
            say("manager: find " + (st.target.label || st.target.id) + (st.target.lock ? " (locked)" : ""));
            buzz([150, 80, 150]);
          }
        } catch (e) { st.target = null; }
      } else if (topic.startsWith(ROOT + "/assets/")) {
        const id = topic.slice((ROOT + "/assets/").length);
        if (!txt) { delete st.assets[id]; return; }
        try { st.assets[id] = JSON.parse(txt); } catch (e) { /* ignore */ }
      }
    });
  }

  // ---------- Assets ----------
  function saveAsset(serial, text) {
    const id = (serial || "unknown").replace(/:/g, "").toLowerCase();
    const fresh = st.op && st.opT && Date.now() - st.opT < FRESH_MS;
    if (!fresh) { say("no live position"); buzz([80, 80, 80]); return; }
    const rec = { id: id, label: text || id.slice(2, 8).toUpperCase(), x: st.op.x, y: st.op.y, t: Date.now() };
    st.assets[id] = rec;
    if (client && st.mqtt === "ok") client.publish(ROOT + "/assets/" + id, JSON.stringify(rec), { qos: 0, retain: true });
    say("saved " + rec.label);
    buzz(200);
  }

  function locked() { return !!(st.target && st.target.lock && st.target.by === "manager"); }

  function publishTarget(a) {
    const t = { id: a ? a.id : "", label: a ? a.label : "", by: "operator", lock: false, t: Date.now() };
    st.target = a ? t : null;
    if (client && st.mqtt === "ok") client.publish(ROOT + "/target", JSON.stringify(t), { qos: 0, retain: true });
  }

  function clearAssets() {
    for (const id of Object.keys(st.assets)) {
      if (client && st.mqtt === "ok") client.publish(ROOT + "/assets/" + id, "", { qos: 0, retain: true });
    }
    st.assets = {};
    if (!locked()) publishTarget(null);
    say("assets cleared");
  }

  function sortedAssets() {
    return Object.values(st.assets).sort((p, q) =>
      String(p.label).localeCompare(String(q.label)) || String(p.id).localeCompare(String(q.id)));
  }

  // Operator picks a target (label button or minimap tap). Same asset again, or "" = clear.
  function setTarget(id) {
    if (locked()) { say("locked by manager"); buzz([80, 80, 80]); return; }
    const a = id ? st.assets[id] : null;
    if (!a || (st.target && st.target.id === id)) {
      publishTarget(null);
      say("target cleared");
    } else {
      publishTarget(a);
      say("target " + a.label);
    }
    buzz(60);
  }

  // ---------- NFC ----------
  function tagText(message) {
    try {
      for (const rec of message.records) {
        if (rec.recordType === "text") {
          return new TextDecoder(rec.encoding || "utf-8").decode(rec.data).trim();
        }
      }
    } catch (e) { /* no text record */ }
    return "";
  }

  async function startNfc() {
    if (!("NDEFReader" in window)) { st.nfc = "unsupported"; say("NFC needs Chrome on Android"); return; }
    try {
      const reader = new NDEFReader();
      await reader.scan();
      st.nfc = "on";
      if (nfcBtn) nfcBtn.textContent = "NFC on";
      reader.onreading = (ev) => saveAsset(ev.serialNumber, tagText(ev.message));
      reader.onreadingerror = () => { say("tag read error"); };
    } catch (e) {
      st.nfc = "error";
      say("NFC: " + e.name);
    }
  }

  // ---------- Overlay buttons (dim, bottom-left) ----------
  function makeButton(text, onClick) {
    const b = document.createElement("button");
    b.textContent = text;
    b.style.cssText = "margin-right:8px;padding:10px 14px;background:#111;color:#777;" +
      "border:1px solid #333;border-radius:6px;font:14px sans-serif;";
    b.addEventListener("click", onClick);
    return b;
  }

  function addOverlay() {
    bar = document.createElement("div");
    bar.style.cssText = "position:fixed;left:12px;bottom:12px;z-index:1000;";   // moved under the map by place()
    nfcBtn = makeButton("Start NFC", startNfc);
    bar.appendChild(nfcBtn);
    bar.appendChild(makeButton("Clear", clearAssets));
    document.body.appendChild(bar);

    chips = document.createElement("div");
    chips.style.cssText = "position:fixed;right:12px;bottom:70px;z-index:1000;display:flex;flex-wrap:wrap;";
    document.body.appendChild(chips);
    setInterval(renderChips, 300);
  }

  // One button per asset; the target is drawn orange. Rebuilt only when assets or target change.
  function renderChips() {
    if (!chips) return;
    const list = sortedAssets();
    const key = list.map((a) => a.id + ":" + a.label).join("|") + "#" + (st.target ? st.target.id : "") + "#" + locked();
    if (key === chipKey) return;
    chipKey = key;
    chips.innerHTML = "";
    for (const a of list) {
      const b = makeButton(String(a.label || a.id), () => setTarget(a.id));
      b.style.margin = "0 6px 6px 0";
      if (st.target && st.target.id === a.id) {
        b.style.color = "#ff7a1a";
        b.style.borderColor = "#ff7a1a";
      } else if (locked()) {
        b.style.opacity = "0.35";
      }
      chips.appendChild(b);
    }
  }

  // ---------- Read by Godot ----------
  window.hud = {
    state: function () {
      const now = Date.now();
      return {
        mqtt: st.mqtt,
        nfc: st.nfc,
        op: st.op ? { x: st.op.x, y: st.op.y, age: st.opT ? now - st.opT : 999999 } : null,
        assets: Object.values(st.assets),
        nodes: st.nodes,
        target: st.target,
        msg: now - st.msgT < 3000 ? st.msg : "",
      };
    },
    // Called by Godot when the minimap is tapped ("" = empty spot = clear)
    setTarget: function (id) { setTarget(id); return true; },
    // Godot passes a point in its own units + its width + the map width; converted to page pixels here.
    // Control buttons go at (x, y); label buttons go right under them, as wide as the map.
    place: function (x, y, godotW, mapW) {
      const c = document.querySelector("canvas");
      if (!bar || !c || !godotW) return false;
      const r = c.getBoundingClientRect();
      const k = r.width / godotW;
      bar.style.left = (r.left + x * k) + "px";
      bar.style.top = (r.top + y * k) + "px";
      bar.style.bottom = "auto";
      if (chips) {
        chips.style.left = (r.left + x * k) + "px";
        chips.style.right = "auto";
        chips.style.bottom = "auto";
        chips.style.top = (bar.getBoundingClientRect().bottom + 8) + "px";
        if (mapW) chips.style.width = (mapW * k) + "px";
      }
      return true;
    },
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", () => { addOverlay(); loadMqtt(); });
  } else {
    addOverlay();
    loadMqtt();
  }
})();
