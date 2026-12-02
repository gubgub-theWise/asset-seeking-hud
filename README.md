# Asset Seeking HUD

Hands-free asset finding with UWB positioning, passive NFC tags, MQTT, Ignition, and a Godot HUD on AR display glasses.

IIoT term project, Fall 2026. Gwen Eging.

![System architecture](docs/architecture.png)

## Project summary

Assets on a warehouse or factory floor get lost. Finding one usually means walking around with a clipboard or tablet and trusting that someone logged the location correctly. The location data may exist, but it sits on a screen, not with the worker.

This project gives an operator hands-free guidance to a tagged asset, and gives a manager a live view that can dispatch the operator to find it. A handheld scanner (ESP32 + REYAX RYUW122 UWB) ranges to four fixed UWB nodes and computes its own x, y position on the device. When the operator taps a passive NFC sticker with an Android phone, the asset is saved at the operator's current position. Everything is published over MQTT. A Godot HUD on AiRA display glasses shows a minimap and the distance to the target asset, and an Ignition Perspective view shows every asset on a live map and table. Either side can set the target.

The whole system runs on low-cost parts (about $25 per UWB module, pennies per NFC sticker) and standard IIoT tools (MQTT, Ignition).

## System overview

| Layer | What runs there |
|---|---|
| Device | 4 fixed nodes and 1 handheld scanner, each an ESP32-DevKitC-32 + REYAX RYUW122 UWB module. NTAG NFC stickers on assets. Android phone (NFC reader). THINKAR AiRA display glasses |
| Edge | Scanner ESP32: two-way ranging to each node, drops ranges older than 3 s, least-squares trilateration to x, y, publishes JSON. Phone: NFC tap saves asset ID + current position |
| Network | UWB ranging (scanner to nodes), ESP-NOW (node self-calibration only), 2.4 GHz Wi-Fi via phone hotspot, MQTT (TCP 1883 for ESP32 and Ignition, WSS 8084 for the browser) |
| Cloud / Platform | Public MQTT broker `broker.emqx.io`, Netlify (hosts the HUD web build), Ignition 8.3 gateway + Cirrus Link MQTT Engine |
| Application | Godot 4 web HUD on the glasses (operator), Ignition Perspective manager view |

### MQTT topics

All topics live under the root `uwbhud-7f3a` and are retained.

| Topic | Payload | Written by |
|---|---|---|
| `uwbhud-7f3a/blue/pos` | `{"id":"WEAR0001","x":0.49,"y":0.81,"t":795674}` | Scanner, every 500 ms |
| `uwbhud-7f3a/assets/<tag id>` | `{"id","label","x","y","t"}`, empty payload = removed | Phone, on NFC tap |
| `uwbhud-7f3a/target` | `{"id","label","by","lock","t"}`, `id` "" = no target | Ignition (manager) or HUD (operator) |

## Repo layout

| Path | What it is |
|---|---|
| `Wearable_MQTT/` | Scanner firmware (the handheld). Ranging, trilateration, self-calibration, MQTT publish |
| `node_cal/` | Fixed node firmware for nodes 1 to 3 (answers pings, self-calibration) |
| `asset-hud/` | Godot 4 project for the HUD (`hud.tscn`, `HUD.gd`, `hudbridge.js`) |
| `asset-hud/HUD/` | Web export of the HUD, ready to host |
| `NTF_Test/` | Standalone Web NFC test page |
| `IMU_*`, `RYU_Test`, `Node_Test`, `Wearable_Test`, `wearable_test_v2` | Bring-up and test sketches from development |
| `sample_data/` | Recorded MQTT messages and calibration output for testing without hardware |
| `docs/` | Architecture diagram and screenshots |

## How to run the project

### What you need

- 5x ESP32-DevKitC-32 and 5x REYAX RYUW122 UWB modules
- NTAG213/215 NFC stickers
- Android phone with NFC and Chrome
- AR display glasses that take USB-C video (optional, the HUD also runs on the phone screen)
- A Windows PC for Ignition
- Arduino IDE with board package "esp32" and libraries **RYUW122** (xreef) and **PubSubClient** (Nick O'Leary)

### 1. Wire each ESP32 to its UWB module

| RYUW122 pin | ESP32 pin |
|---|---|
| TXD | GPIO16 |
| RXD | GPIO17 |
| NRST | GPIO4 |
| VDD | 3V3 (not 5 V) |
| GND | GND |

### 2. Flash the fixed nodes

Board: **ESP32 Dev Module**, 115200 baud.

1. Open `node_cal/node_cal.ino`.
2. Set `#define NODE_NUM` to `1`, flash the first node. Repeat with `2` and `3` for the next two.
3. Node 4 runs the RYUW122 library's `tag_node` example (File > Examples > RYUW122) with address `NODE0004` and network ID `Anchor12`.

Serial Monitor on a node should show `Module answered: YES`.

### 3. Flash the scanner

1. In `Wearable_MQTT/`, create a file named `secrets.h` with your 2.4 GHz Wi-Fi:
   ```cpp
   #pragma once
   #define WIFI_SSID "your-wifi-name"
   #define WIFI_PASS "your-wifi-password"
   ```
   `secrets.h` is in `.gitignore`. Never commit it.
2. Flash `Wearable_MQTT/Wearable_MQTT.ino`. Keep **Erase All Flash Before Sketch Upload** disabled so saved calibration survives reflashing.
3. Serial Monitor should show `module says ANCHOR`, then `WiFi: connecting...` and `MQTT: connected`.

To run your own isolated copy on the public broker, change the topic root `uwbhud-7f3a` in three places: `MQTT_TOPIC` in `Wearable_MQTT.ino`, `ROOT` in `asset-hud/hudbridge.js`, and the Ignition namespace subscription in step 6.

### 4. Place and calibrate the nodes

1. Put node 1 on a 6 inch (0.206 m) riser. Put nodes 2, 3 and 4 on the floor in a triangle, counterclockwise in number order seen from above, at least 1 m apart.
2. Power all 5 units. Keep everything still.
3. Press **BOOT** on the scanner. The nodes measure each other for about 30 s.
4. The scanner prints `Node positions (saved)`. Positions are kept in flash, so recalibrate only after moving a node.

The scanner only publishes once 3 or more nodes answer.

### 5. Host and open the HUD

1. Godot 4: open `asset-hud/project.godot`. The web export preset loads `hudbridge.js` through **Export > Web > HTML > Head Include**.
2. Export to Web (or use the existing `asset-hud/HUD/` folder) and host the folder over https. Netlify Drop works: drag the folder onto app.netlify.com/drop.
3. On the Android phone, open the https link in **Chrome**, with NFC turned on.
4. Tap **Start NFC**. Tap an NFC sticker to save it as an asset at your current position. If the sticker has a text record (written with the NFC Tools app), that text becomes the asset label.
5. Optional: plug the AR glasses into the phone's USB-C port to mirror the HUD.

### 6. Set up the Ignition manager view

1. Install Ignition 8.3 (trial mode is fine) and open the gateway at `http://localhost:8088`.
2. Download the Cirrus Link **MQTT Engine** module from Inductive Automation's third-party modules page and install it under **Platform > System > Modules > Install or Upgrade Module**.
3. **Connections > MQTT Engine > Configuration > Servers**: add `tcp://broker.emqx.io:1883`.
4. **Namespaces > Custom**: add a namespace with subscription `uwbhud-7f3a/#` and payload format **JSON**.
5. If no tags appear, disable and re-enable MQTT Engine under **General Settings**.
6. In the Designer, switch the Tag Browser provider to **MQTT Engine**. Tags for `blue/pos`, `assets/<tag id>` and `target` appear automatically, one tag per JSON field.
7. Import the manager view: Designer, **File > Import**, choose `ignition/term_project.zip`. It has the map, asset table, dispatch and lock. To dispatch a target from your own script, publish to `uwbhud-7f3a/target`:
   ```python
   system.cirruslink.engine.publish("Term_Proj", "uwbhud-7f3a/target", payload, 0, True)
   ```
   where `Term_Proj` is the server name from step 3 and `payload` is the target JSON as bytes.

Ignition trial mode stops after 2 hours. Reset the trial on the gateway page before a demo.

### Test without hardware

You can drive the HUD and Ignition with no ESP32s by publishing the files in `sample_data/` with an MQTT client such as MQTTX (`mqtt://broker.emqx.io:1883`):

| File | Publish to | Retain |
|---|---|---|
| `blue_pos.jsonl` (one line every 500 ms) | `uwbhud-7f3a/blue/pos` | off, so the HUD treats it as live |
| `assets_example.jsonl` (one line each) | `uwbhud-7f3a/assets/<id from the line>` | on |
| `target_example.json` | `uwbhud-7f3a/target` | on |

`calibration_serial.txt` is real scanner output from a calibration run, for comparison with your own.

## Expected output

**Scanner serial output:** distance to each node, its age, and the solved position, with an ASCII top-view map.

![Scanner serial output](docs/serial_output.png)

**MQTT messages:** one position message about every 500 ms on `uwbhud-7f3a/blue/pos`.

![MQTTX showing position messages](docs/mqttx.png)

**HUD:** minimap with the operator (dot) and assets (squares), and the target readout `> LABEL d m` under it.

![HUD on the glasses](docs/hud.png)

**Ignition manager view:** live map and asset table with distance to the operator and last scanned time. Double-click a row to dispatch that asset to the operator.

![Ignition manager view](docs/ignition.png)

## Known limits and future work

- The public broker has no login, and the ESP32 link is plain TCP. Next step: a private broker with TLS and authentication.
- Position is 2D. Height was unreliable with about 10 cm ranging noise at this node spacing. More nodes with a wider height spread would allow 3D.
- The HUD minimap is map-up. Adding IMU heading would let it turn with the operator.
- No historical database yet. Ignition's tag history would allow search history and heatmaps.
- Line of sight matters: a board between two antennas added about 40 cm of error.
