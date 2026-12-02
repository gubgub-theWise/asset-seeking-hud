// hudbridge.js
// Loaded by the Godot web export (Export > Web > HTML > Head Include).
// Does MQTT (wss) and Web NFC in the browser; Godot reads window.hud.state() and only draws.
// Topics (root uwbhud-7f3a):
//   blue/pos      <- {"id","x","y","t"} from the scanner (retained)
//   blue/nodes    <- optional {"nodes":[{"x","y"},...]} (retained)
//   assets/<id>   <-> {"id","label","x","y","t"} one per tag (retained); empty payload = removed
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
    msg: "",         // short status shown in the HUD
    msgT: 0,
  };
  let client = null;
  let nfcBtn = null;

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
      client.subscribe([ROOT + "/blue/pos", ROOT + "/blue/nodes", ROOT + "/assets/+"]);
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
      } else if (topic.startsWith(ROOT + "/assets/")) {
        const id = topic.slice((ROOT + "/assets/").length);
        if (!txt) { delete st.assets[id]; return; }
        try { st.assets[id] = JSON.parse(txt); } catch (e) { /* ignore */ }
      }
    });
  }

  // ---------- Assets ----------
  function saveAsset(serial) {
    const id = (serial || "unknown").replace(/:/g, "").toLowerCase();
    const fresh = st.op && st.opT && Date.now() - st.opT < FRESH_MS;
    if (!fresh) { say("no live position"); buzz([80, 80, 80]); return; }
    const rec = { id: id, label: id.slice(-4).toUpperCase(), x: st.op.x, y: st.op.y, t: Date.now() };
    st.assets[id] = rec;
    if (client && st.mqtt === "ok") client.publish(ROOT + "/assets/" + id, JSON.stringify(rec), { qos: 0, retain: true });
    say("saved " + rec.label);
    buzz(200);
  }

  function clearAssets() {
    for (const id of Object.keys(st.assets)) {
      if (client && st.mqtt === "ok") client.publish(ROOT + "/assets/" + id, "", { qos: 0, retain: true });
    }
    st.assets = {};
    say("assets cleared");
  }

  // ---------- NFC ----------
  async function startNfc() {
    if (!("NDEFReader" in window)) { st.nfc = "unsupported"; say("NFC needs Chrome on Android"); return; }
    try {
      const reader = new NDEFReader();
      await reader.scan();
      st.nfc = "on";
      if (nfcBtn) nfcBtn.textContent = "NFC on";
      reader.onreading = (ev) => saveAsset(ev.serialNumber);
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
    const bar = document.createElement("div");
    bar.style.cssText = "position:fixed;left:12px;bottom:12px;z-index:1000;";
    nfcBtn = makeButton("Start NFC", startNfc);
    bar.appendChild(nfcBtn);
    bar.appendChild(makeButton("Clear", clearAssets));
    document.body.appendChild(bar);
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
        msg: now - st.msgT < 3000 ? st.msg : "",
      };
    },
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", () => { addOverlay(); loadMqtt(); });
  } else {
    addOverlay();
    loadMqtt();
  }
})();
