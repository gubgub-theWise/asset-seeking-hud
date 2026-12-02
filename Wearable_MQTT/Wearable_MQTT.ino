// Wearable_MQTT.ino
// SCANNER (blue): Wearable_Test.ino + Wi-Fi MQTT publishing of the live (x, y) position.
// RYUW122 in ANCHOR mode polls 4 fixed nodes (TAG mode) and computes position by
// least-squares trilateration. Node positions self-calibrate: press BOOT (or type c in
// Serial Monitor). Nodes 1-3 (Node_Cal.ino) range each other and report over ESP-NOW;
// the scanner computes all 4 node positions, saves them to flash, and resumes tracking.
// MQTT: publishes {"id","x","y","t"} to MQTT_TOPIC every PUB_MS (retained) on broker.emqx.io.
// Calibration drops Wi-Fi and moves to ESP-NOW channel 1 (where the nodes listen), then
// reconnects Wi-Fi when calibration is done.
// Wi-Fi name/password live in secrets.h (same folder). ESP32 needs a 2.4 GHz network.
// Library: PubSubClient (Nick O'Leary) from Library Manager.
// Placement: TALL_NODE is the raised one (black by default). The other three sit on the
// floor and must go COUNTERCLOCKWISE in number order seen from above
// (with black tall: red -> yellow -> white). Clockwise gives a mirrored map.
// Based on xreef/RYUW122 example anchor_serial (Renzo Mischianti).
// Arduino IDE on Windows, board: ESP32 Dev Module, 115200 baud.
// ONLY flash this onto the blue board (sets ANCHOR mode; odd units go silent in it).

#include <Arduino.h>
#include <RYUW122.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_arduino_version.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASS

#define ASCI_MAP_ENABLE
// #define PLOTTER_MODE   // Tools > Serial Plotter. Uncomment for plotter output instead of text status + map.
#define NUM_NODES 4
#define TALL_NODE 1    // which node is raised: 1 = black, 2 = red, 3 = yellow, 4 = white

#ifdef PLOTTER_MODE
const unsigned long PRINT_MS = 250;    // plotter update rate (ms)
#else
const unsigned long PRINT_MS = 1000;   // text status rate (ms)
#endif

// ---------- MQTT ----------
const char* MQTT_HOST = "broker.emqx.io";      // public broker: anyone can read these topics
const uint16_t MQTT_PORT = 1883;
const char* MQTT_TOPIC = "uwbhud-7f3a/blue/pos";
const unsigned long PUB_MS = 500;              // position publish rate (ms)
const uint8_t ESPNOW_CH = 1;                   // channel the fixed nodes listen on
WiFiClient net;
PubSubClient mqtt(net);
unsigned long lastWifiTry = 0;
unsigned long lastMqttTry = 0;
unsigned long lastPub = 0;
bool wifiTried = false;

// Network and addresses
const char* NETWORK_ID = "Anchor12";
const char* MASTER_ADDRESS = "WEAR0001";

// Fixed nodes: black, red, yellow, white
const char* targetTagAddresses[NUM_NODES] = { "NODE0001", "NODE0002", "NODE0003", "NODE0004" };

// Node coordinates (m). Overwritten by calibration and loaded from flash at boot.
struct Point { double x; double y; double z; };
Point tagPositions[NUM_NODES] = {
  {0.0, 0.0, 0.0},   // NODE0001 black
  {1.5, 0.0, 0.0},   // NODE0002 red
  {1.5, 1.0, 0.0},   // NODE0003 yellow
  {0.0, 1.0, 0.0}    // NODE0004 white
};
bool calibrated = false;

// Scanner height above the floor nodes (m), used only when 3D can't be solved
const double WEARABLE_Z = 0.0;
// Minimum node height difference (m) before 3D is attempted
const double MIN_Z_SPREAD = 0.15;
// Raised node's height above the floor nodes (m). Fixed by the 6-inch block, so it is not measured.
const double TALL_Z = 0.206;
// Live tracking: 0 = x, y only (reliable), 1 = also solve height (rough with this node layout)
#define LIVE_3D 0

// Pins (ESP32-DevKitC-32)
#define RX_PIN 16    // RYUW122 TXD
#define TX_PIN 17    // RYUW122 RXD
#define RESET_PIN 4  // RYUW122 NRST (active LOW)
#define BOOT_PIN 0   // BOOT button
RYUW122 uwb(TX_PIN, RX_PIN, &Serial1, RESET_PIN);

// Received distances and flags (meters)
double tagDistances[NUM_NODES] = { 0.0 };
bool anchorHave[NUM_NODES] = { false };
unsigned long anchorTimestamps[NUM_NODES] = { 0 };

// Trilateration result
double estimatedX = 0.0;
double estimatedY = 0.0;
double estimatedZ = 0.0;
bool havePosition = false;
bool is3D = false;

// Polling state
int pollIndex = 0;
unsigned long lastPollTime = 0;
unsigned long lastPrintTime = 0;
const unsigned long SEND_INTERVAL = 300;      // ms between polls (4 nodes -> ~1.2 s per full cycle)
const unsigned long FRESH_MS = 3000;          // distances older than this are ignored

// Statistics
unsigned long packetsReceived = 0;

// ---------- Calibration (ESP-NOW, must match Node_Cal.ino) ----------
const uint32_t CAL_MAGIC = 0x55574231;
enum : uint8_t { MSG_START = 1, MSG_RESULT = 2 };
struct CalMsg {
  uint32_t magic;
  uint8_t type;
  uint8_t from;             // node number 1..4, 0 = scanner
  uint8_t cnt[NUM_NODES];
  float d[NUM_NODES];       // meters
};
const unsigned long CAL_SLOT_MS = 9000;                          // = SLOT_MS in Node_Cal.ino
const unsigned long CAL_TIMEOUT_MS = 500 + 3 * CAL_SLOT_MS + 5000;
const int CAL_NODES = 3;                                         // nodes 1..3 report

uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
volatile bool calActive = false;
volatile bool calGot[NUM_NODES] = { false };
CalMsg calRes[NUM_NODES];
unsigned long calStart = 0;
Preferences prefs;

void printStatusToSerial();
void printPlotterLine();
void printAsciiMap();
void onAnchorDataReceived(const char* tagAddress, int payloadLength, const char* data, int distanceCm, int rssi);
bool tryTrilateration();

static void handleRecv(const uint8_t* data, int len) {
  if (len != (int)sizeof(CalMsg)) return;
  CalMsg m; memcpy(&m, data, sizeof(m));
  if (m.magic != CAL_MAGIC || m.type != MSG_RESULT) return;
  if (m.from < 1 || m.from > NUM_NODES || !calActive) return;
  calRes[m.from - 1] = m;
  calGot[m.from - 1] = true;
}
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) { handleRecv(data, len); }
#else
static void onRecv(const uint8_t* mac, const uint8_t* data, int len) { handleRecv(data, len); }
#endif

void loadCalibration() {
  if (prefs.begin("uwbcal", true)) {
    if (prefs.getBytesLength("pos") == sizeof(tagPositions)) {
      prefs.getBytes("pos", tagPositions, sizeof(tagPositions));
      calibrated = true;
    }
    prefs.end();
  }
}

void saveCalibration() {
  prefs.begin("uwbcal", false);
  prefs.putBytes("pos", tagPositions, sizeof(tagPositions));
  prefs.end();
}

void printNodePositions() {
  for (int i = 0; i < NUM_NODES; i++) {
    Serial.print(F("  Node ")); Serial.print(i + 1); Serial.print(F(": x="));
    Serial.print(tagPositions[i].x, 3); Serial.print(F(" y="));
    Serial.print(tagPositions[i].y, 3); Serial.print(F(" z="));
    Serial.println(tagPositions[i].z, 3);
  }
}

void startCalibration() {
  // Leave Wi-Fi so the radio can sit on the nodes' ESP-NOW channel
  mqtt.disconnect();
  WiFi.disconnect();
  delay(100);
  esp_wifi_set_channel(ESPNOW_CH, WIFI_SECOND_CHAN_NONE);

  for (int i = 0; i < NUM_NODES; i++) calGot[i] = false;
  calStart = millis();
  calActive = true;
  CalMsg m;
  memset(&m, 0, sizeof(m));
  m.magic = CAL_MAGIC; m.type = MSG_START; m.from = 0;
  for (int k = 0; k < 3; k++) { esp_now_send(BCAST, (uint8_t*)&m, sizeof(m)); delay(30); }
  Serial.println(F("\n=== CALIBRATING: Wi-Fi off, nodes are measuring each other (~30 s). Don't move the nodes. ==="));
}

// Distance between nodes i and j (0-based), averaged over both directions; -1 if missing
double pairDist(int i, int j) {
  double s = 0; int n = 0;
  if (i < CAL_NODES && calGot[i] && calRes[i].cnt[j]) { s += calRes[i].d[j]; n++; }
  if (j < CAL_NODES && calGot[j] && calRes[j].cnt[i]) { s += calRes[j].d[i]; n++; }
  return n ? s / n : -1.0;
}

void calFail(const __FlashStringHelper* why) {
  Serial.print(F("CALIBRATION FAILED: ")); Serial.println(why);
  Serial.println(F("Previous node positions kept. Press BOOT to retry."));
}

void finishCalibration() {
  calActive = false;
  wifiTried = false;   // reconnect Wi-Fi right away
  Serial.println(F("\n=== CALIBRATION RESULT ==="));
  for (int i = 0; i < CAL_NODES; i++) {
    Serial.print(F("Node ")); Serial.print(i + 1);
    Serial.println(calGot[i] ? F(" reported") : F(" did NOT report"));
  }

  for (int i = 0; i < NUM_NODES; i++)
    for (int j = i + 1; j < NUM_NODES; j++)
      Serial.printf("d%d%d=%.3f ", i + 1, j + 1, pairDist(i, j));
  Serial.println();

  // Tall node t; floor nodes a, b, c in number order
  const int t = TALL_NODE - 1;
  int base[3]; int nb = 0;
  for (int i = 0; i < NUM_NODES; i++) if (i != t) base[nb++] = i;
  const int a = base[0], b = base[1], c = base[2];

  double dAB = pairDist(a, b), dAC = pairDist(a, c), dBC = pairDist(b, c);
  double dAT = pairDist(a, t), dBT = pairDist(b, t), dCT = pairDist(c, t);

  if (dAB < 0 || dAC < 0 || dBC < 0 || dAT < 0 || dBT < 0 || dCT < 0) { calFail(F("missing node-to-node distances")); return; }
  if (dAB < 0.3) { calFail(F("first two floor nodes are too close (< 0.3 m)")); return; }

  // Floor triangle: node a = origin, node b = +x, node c = +y side
  double xB = dAB;
  double xC = (dAB * dAB + dAC * dAC - dBC * dBC) / (2.0 * dAB);
  double yCsq = dAC * dAC - xC * xC;
  if (yCsq < 0.09) { calFail(F("the 3 floor nodes are nearly in a line; spread them into a triangle")); return; }
  double yC = sqrt(yCsq);

  // Raised node: x, y from its distances (height cancels out), height is the fixed TALL_Z
  double xT = (dAT * dAT - dBT * dBT + xB * xB) / (2.0 * xB);
  double yT = (dAT * dAT - dCT * dCT + xC * xC + yC * yC - 2.0 * xC * xT) / (2.0 * yC);
  double zT = TALL_Z;

  tagPositions[a] = { 0.0, 0.0, 0.0 };
  tagPositions[b] = { xB, 0.0, 0.0 };
  tagPositions[c] = { xC, yC, 0.0 };
  tagPositions[t] = { xT, yT, zT };
  calibrated = true;
  saveCalibration();

  Serial.println(F("Node positions (saved):"));
  printNodePositions();

  for (int i = 0; i < NUM_NODES; i++) anchorHave[i] = false;   // start fresh in the new frame
  havePosition = false;
  lastPollTime = millis();
  lastPrintTime = millis();
}

// ---------- Network (Wi-Fi + MQTT), non-blocking retries ----------

void netLoop() {
  if (calActive) return;

  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiTried || millis() - lastWifiTry > 10000) {
      wifiTried = true;
      lastWifiTry = millis();
      Serial.println(F("WiFi: connecting..."));
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    return;
  }

  if (!mqtt.connected()) {
    if (lastMqttTry == 0 || millis() - lastMqttTry > 5000) {
      lastMqttTry = millis();
      String cid = "blue-" + String((uint32_t)ESP.getEfuseMac(), HEX);
      if (mqtt.connect(cid.c_str())) {
        Serial.println(F("MQTT: connected"));
      } else {
        Serial.print(F("MQTT: connect failed, state ")); Serial.println(mqtt.state());
      }
    }
    return;
  }

  mqtt.loop();

  if (havePosition && millis() - lastPub >= PUB_MS) {
    lastPub = millis();
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"id\":\"%s\",\"x\":%.3f,\"y\":%.3f,\"t\":%lu}",
             MASTER_ADDRESS, estimatedX, estimatedY, (unsigned long)millis());
    mqtt.publish(MQTT_TOPIC, buf, true);   // retained: new subscribers get the last position at once
  }
}

// ---------- Output ----------

void printStatusToSerial() {
  Serial.println();
  Serial.println(F("---- STATUS ----"));
  Serial.print(F("Network: ")); Serial.println(NETWORK_ID);
  Serial.print(F("This (master) addr: ")); Serial.println(MASTER_ADDRESS);
  Serial.print(F("WiFi: ")); Serial.print(WiFi.status() == WL_CONNECTED ? F("connected") : F("--"));
  Serial.print(F(" | MQTT: ")); Serial.println(mqtt.connected() ? F("connected") : F("--"));
  Serial.print(F("Node positions: ")); Serial.println(calibrated ? F("calibrated") : F("PLACEHOLDER, press BOOT to calibrate"));
  Serial.print(F("Packets received: ")); Serial.println(packetsReceived);
  for (int i = 0; i < NUM_NODES; i++) {
    Serial.print(F("Node ")); Serial.print(i + 1); Serial.print(F(" (")); Serial.print(targetTagAddresses[i]); Serial.print(F("): "));
    if (anchorHave[i]) {
      Serial.print(tagDistances[i], 3); Serial.print(F(" m"));
      unsigned long age = millis() - anchorTimestamps[i];
      Serial.print(F(" (age ")); Serial.print(age); Serial.println(F(" ms)"));
    } else {
      Serial.println(F(" --"));
    }
  }
  if (havePosition) {
    Serial.print(F("Estimated position: x=")); Serial.print(estimatedX, 3);
    Serial.print(F(" m, y=")); Serial.print(estimatedY, 3);
    Serial.print(F(" m, z=")); Serial.print(estimatedZ, 3);
    Serial.println(is3D ? F(" m (3D)") : F(" m (z assumed)"));
  } else {
    Serial.println(F("Estimated position: waiting..."));
  }
#ifdef ASCI_MAP_ENABLE
  printAsciiMap();
#endif
}

// One line per update for Tools > Serial Plotter
void printPlotterLine() {
  for (int i = 0; i < NUM_NODES; i++) {
    Serial.print(F("d")); Serial.print(i + 1); Serial.print(':');
    Serial.print(tagDistances[i], 3); Serial.print(',');
  }
  Serial.print(F("x:")); Serial.print(estimatedX, 3);
  Serial.print(F(",y:")); Serial.print(estimatedY, 3);
  Serial.print(F(",z:")); Serial.println(estimatedZ, 3);
}

void printAsciiMap() {
  const int W = 40; const int H = 12;
  double minx = tagPositions[0].x, maxx = tagPositions[0].x;
  double miny = tagPositions[0].y, maxy = tagPositions[0].y;
  for (int i = 1; i < NUM_NODES; i++) {
    if (tagPositions[i].x < minx) minx = tagPositions[i].x;
    if (tagPositions[i].x > maxx) maxx = tagPositions[i].x;
    if (tagPositions[i].y < miny) miny = tagPositions[i].y;
    if (tagPositions[i].y > maxy) maxy = tagPositions[i].y;
  }
  if (havePosition) {
    if (estimatedX < minx) minx = estimatedX;
    if (estimatedX > maxx) maxx = estimatedX;
    if (estimatedY < miny) miny = estimatedY;
    if (estimatedY > maxy) maxy = estimatedY;
  }
  double padx = max(0.5, (maxx - minx) * 0.2);
  double pady = max(0.5, (maxy - miny) * 0.2);
  minx -= padx; maxx += padx; miny -= pady; maxy += pady;
  double sx = (double)(W - 1) / max(1e-6, (maxx - minx));
  double sy = (double)(H - 1) / max(1e-6, (maxy - miny));

  char grid[H][W + 1];
  for (int y = 0; y < H; y++) { for (int x = 0; x < W; x++) grid[y][x] = ' '; grid[y][W] = '\0'; }

  for (int i = 0; i < NUM_NODES; i++) {
    int gx = (int)((tagPositions[i].x - minx) * sx + 0.5);
    int gy = (H - 1) - (int)((tagPositions[i].y - miny) * sy + 0.5);
    if (gx < 0) gx = 0; if (gx >= W) gx = W - 1; if (gy < 0) gy = 0; if (gy >= H) gy = H - 1;
    grid[gy][gx] = '1' + i;
  }
  if (havePosition) {
    int gx = (int)((estimatedX - minx) * sx + 0.5);
    int gy = (H - 1) - (int)((estimatedY - miny) * sy + 0.5);
    if (gx < 0) gx = 0; if (gx >= W) gx = W - 1; if (gy < 0) gy = 0; if (gy >= H) gy = H - 1;
    grid[gy][gx] = 'X';
  }

  Serial.println(F("--- ASCII MAP (top view) ---"));
  Serial.print('+'); for (int i = 0; i < W; i++) Serial.print('-'); Serial.println('+');
  for (int y = 0; y < H; y++) { Serial.print('|'); Serial.print(grid[y]); Serial.println('|'); }
  Serial.print('+'); for (int i = 0; i < W; i++) Serial.print('-'); Serial.println('+');
  Serial.println(F("--- END MAP ---"));
}

// ---------- UWB ----------

void onAnchorDataReceived(const char* tagAddress, int payloadLength, const char* data, int distanceCm, int rssi) {
  String addr = String(tagAddress);
  int idx = -1;
  for (int i = 0; i < NUM_NODES; i++) if (addr.equalsIgnoreCase(String(targetTagAddresses[i]))) { idx = i; break; }
  if (idx < 0) {
    Serial.print(F("Received from unknown address: ")); Serial.println(addr);
    return;
  }

  tagDistances[idx] = (double)distanceCm / 100.0;
  anchorHave[idx] = true;
  anchorTimestamps[idx] = millis();
  packetsReceived++;

  havePosition = tryTrilateration();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println(F("\n=== RYUW122 Positioning - Scanner (4 nodes, self-calibrating, MQTT) ==="));
  pinMode(BOOT_PIN, INPUT_PULLUP);

  Serial.println(F("Init UWB module..."));
  if (!uwb.begin()) {
    Serial.println(F("UWB Init FAILED! Check wiring / reset"));
    for (;;);
  }
  Serial.println(F("RYUW122 module OK"));
  delay(200);

  // Same order as Node_Cal.ino: mode, reset (makes the mode active), then network + address
  bool modeOk = false;
  for (int tries = 0; tries < 3 && !modeOk; tries++) {
    modeOk = uwb.setMode(RYUW122Mode::ANCHOR);
    if (!modeOk) delay(300);
  }
  uwb.reset();
  delay(1000);
  for (int i = 0; i < 50; i++) { uwb.loop(); delay(2); }   // drain +READY
  bool netOk = uwb.setNetworkId(NETWORK_ID);
  bool addrOk = uwb.setAddress(MASTER_ADDRESS);
  RYUW122Mode modeNow = uwb.getMode();
  Serial.printf("UWB setup: mode %s | network %s | address %s | module says %s\n",
                modeOk ? "OK" : "NO ANSWER", netOk ? "OK" : "NO ANSWER", addrOk ? "OK" : "NO ANSWER",
                modeNow == RYUW122Mode::ANCHOR ? "ANCHOR" : (modeNow == RYUW122Mode::TAG ? "TAG" : "UNKNOWN"));
  uwb.onAnchorReceive(onAnchorDataReceived);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);   // netLoop() reconnects, so it can stay off during calibration
  if (esp_now_init() != ESP_OK) Serial.println(F("ESP-NOW init FAILED"));
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer;
  memset(&peer, 0, sizeof(peer));
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0; peer.encrypt = false;
  esp_now_add_peer(&peer);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setSocketTimeout(3);

  loadCalibration();
  if (calibrated) { Serial.println(F("Loaded saved node positions:")); printNodePositions(); }
  else Serial.println(F("No saved node positions. Press BOOT (or type c) to calibrate."));

  Serial.println(F("READY"));
  lastPollTime = millis();
  lastPrintTime = millis();
}

void loop() {
  // BOOT button or 'c' in Serial Monitor starts calibration
  static bool lastBtn = HIGH;
  bool btn = digitalRead(BOOT_PIN);
  if (lastBtn == HIGH && btn == LOW && !calActive) startCalibration();
  lastBtn = btn;
  while (Serial.available()) {
    char ch = Serial.read();
    if ((ch == 'c' || ch == 'C') && !calActive) startCalibration();
  }

  if (calActive) {
    bool all = true;
    for (int i = 0; i < CAL_NODES; i++) if (!calGot[i]) all = false;
    if (all || millis() - calStart > CAL_TIMEOUT_MS) finishCalibration();
  } else if (millis() - lastPollTime >= SEND_INTERVAL) {
    const char* payload = "P";
    const char* target = targetTagAddresses[pollIndex];
    uwb.anchorSendData(target, strlen(payload), payload);
    pollIndex = (pollIndex + 1) % NUM_NODES;
    lastPollTime = millis();
  }

  uwb.loop();
  netLoop();

  if (!calActive && millis() - lastPrintTime >= PRINT_MS) {
    lastPrintTime = millis();
#ifdef PLOTTER_MODE
    printPlotterLine();
#else
    printStatusToSerial();
#endif
  }

  delay(10);
}

// ---------- Trilateration ----------

static double det3(double m[3][3]) {
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
       - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
       + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// 3D least squares over n >= 4 fresh nodes. False if geometry is degenerate.
static bool solve3D(const int* idx, int n) {
  double x0 = tagPositions[idx[0]].x, y0 = tagPositions[idx[0]].y, z0 = tagPositions[idx[0]].z;
  double r0 = tagDistances[idx[0]];
  double M[3][3] = {{0,0,0},{0,0,0},{0,0,0}};
  double v[3] = {0,0,0};
  for (int k = 1; k < n; k++) {
    int i = idx[k];
    double xi = tagPositions[i].x, yi = tagPositions[i].y, zi = tagPositions[i].z, ri = tagDistances[i];
    double a[3] = { 2 * (xi - x0), 2 * (yi - y0), 2 * (zi - z0) };
    double b = r0 * r0 - ri * ri + xi * xi - x0 * x0 + yi * yi - y0 * y0 + zi * zi - z0 * z0;
    for (int r = 0; r < 3; r++) {
      for (int c = 0; c < 3; c++) M[r][c] += a[r] * a[c];
      v[r] += a[r] * b;
    }
  }
  double D = det3(M);
  if (fabs(D) < 1e-9) return false;
  double Mx[3][3], My[3][3], Mz[3][3];
  for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { Mx[r][c] = M[r][c]; My[r][c] = M[r][c]; Mz[r][c] = M[r][c]; }
  for (int r = 0; r < 3; r++) { Mx[r][0] = v[r]; My[r][1] = v[r]; Mz[r][2] = v[r]; }
  estimatedX = det3(Mx) / D;
  estimatedY = det3(My) / D;
  estimatedZ = det3(Mz) / D;
  return true;
}

// Least squares with z fixed at WEARABLE_Z (only when 3D can't be solved: 3 fresh nodes or tall node too low)
static bool solveFixedZ(const int* idx, int n) {
  double x0 = tagPositions[idx[0]].x, y0 = tagPositions[idx[0]].y, z0 = tagPositions[idx[0]].z;
  double r0 = tagDistances[idx[0]];
  double h0 = r0 * r0 - (z0 - WEARABLE_Z) * (z0 - WEARABLE_Z); if (h0 < 0) h0 = 0;
  double a00 = 0, a01 = 0, a11 = 0, b0 = 0, b1 = 0;
  for (int k = 1; k < n; k++) {
    int i = idx[k];
    double xi = tagPositions[i].x, yi = tagPositions[i].y, zi = tagPositions[i].z, ri = tagDistances[i];
    double hi = ri * ri - (zi - WEARABLE_Z) * (zi - WEARABLE_Z); if (hi < 0) hi = 0;
    double ax = 2 * (xi - x0), ay = 2 * (yi - y0);
    double b  = h0 - hi + xi * xi - x0 * x0 + yi * yi - y0 * y0;
    a00 += ax * ax; a01 += ax * ay; a11 += ay * ay;
    b0  += ax * b;  b1  += ay * b;
  }
  double det = a00 * a11 - a01 * a01;
  if (fabs(det) < 1e-9) return false;
  estimatedX = ( a11 * b0 - a01 * b1) / det;
  estimatedY = (-a01 * b0 + a00 * b1) / det;
  estimatedZ = WEARABLE_Z;
  return true;
}

bool tryTrilateration() {
  int idx[NUM_NODES]; int n = 0;
  for (int i = 0; i < NUM_NODES; i++)
    if (anchorHave[i] && tagDistances[i] > 0 && millis() - anchorTimestamps[i] < FRESH_MS) idx[n++] = i;
  if (n < 3) return false;

  double zmin = tagPositions[idx[0]].z, zmax = zmin;
  for (int k = 1; k < n; k++) {
    double z = tagPositions[idx[k]].z;
    if (z < zmin) zmin = z;
    if (z > zmax) zmax = z;
  }

  if (LIVE_3D && n >= 4 && (zmax - zmin) >= MIN_Z_SPREAD && solve3D(idx, n)) { is3D = true; return true; }
  if (solveFixedZ(idx, n)) { is3D = false; return true; }
  return false;
}