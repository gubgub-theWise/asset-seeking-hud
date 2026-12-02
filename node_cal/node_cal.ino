// Node_Cal.ino  (v7, library: mode -> reset -> network + address)
// FIXED NODE 1, 2 or 3 (normal units only). Set NODE_NUM before flashing each one.
// Node 4 (odd unit) keeps its current firmware (library tag_node example).
// Uses the same xreef/RYUW122 library calls as the scanner sketch.
// Normal operation: RYUW122 in TAG mode, answers scanner pings.
// On a "calibrate" broadcast from the scanner (ESP-NOW), waits for its time slot,
// switches to ANCHOR mode, ranges the other 3 nodes, switches back to TAG,
// and sends the averaged distances to the scanner over ESP-NOW.
// Arduino IDE on Windows, board: ESP32 Dev Module.

#include <Arduino.h>
#include <RYUW122.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_arduino_version.h>

#define NODE_NUM 3          // 1 = black, 2 = red, 3 = yellow. CHANGE BEFORE FLASHING EACH NODE.

// Pins (same as the scanner sketch)
#define RX_PIN 16           // RYUW122 TXD
#define TX_PIN 17           // RYUW122 RXD
#define RESET_PIN 4         // RYUW122 NRST (active LOW)
RYUW122 uwb(TX_PIN, RX_PIN, &Serial1, RESET_PIN);

const char* NETWORK_ID = "Anchor12";
#define NUM_NODES 4

const unsigned long SLOT_MS  = 9000;   // each node's calibration slot (must match scanner)
const int SAMPLES            = 8;      // pings per target node
const unsigned long REPLY_MS = 400;    // wait for each ping reply

// ESP-NOW message (must match scanner)
const uint32_t CAL_MAGIC = 0x55574231;
enum : uint8_t { MSG_START = 1, MSG_RESULT = 2 };
struct CalMsg {
  uint32_t magic;
  uint8_t type;
  uint8_t from;             // node number 1..4, 0 = scanner
  uint8_t cnt[NUM_NODES];   // samples averaged per target
  float d[NUM_NODES];       // meters, index 0..3 = node 1..4
};

uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
char myAddr[9];

volatile bool calRequested = false;
bool calScheduled = false;
unsigned long calAt = 0;

// Last ranging reply (filled by the library callback)
char waitTarget[9] = "";
volatile int replyCm = -1;
volatile int anyReplies = 0;

static void handleRecv(const uint8_t* data, int len) {
  if (len != (int)sizeof(CalMsg)) return;
  CalMsg m; memcpy(&m, data, sizeof(m));
  if (m.magic == CAL_MAGIC && m.type == MSG_START) calRequested = true;
}
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) { handleRecv(data, len); }
#else
static void onRecv(const uint8_t* mac, const uint8_t* data, int len) { handleRecv(data, len); }
#endif

void onAnchorDataReceived(const char* tagAddress, int payloadLength, const char* data, int distanceCm, int rssi) {
  anyReplies++;
  if (String(tagAddress).equalsIgnoreCase(waitTarget)) replyCm = distanceCm;
}

// Mode is saved in the module's flash; AT+RESET restarts it so the new mode is active
bool resetModule() {
  bool r = uwb.reset();        // AT+RESET -> +RESET, then +READY
  delay(1000);
  for (int i = 0; i < 50; i++) { uwb.loop(); delay(2); }   // drain +READY
  return r;
}

// Returns true only if the module answered every command.
// Order: mode, reset (so the mode is active), THEN network + address (so the reset can't undo them).
bool setRole(RYUW122Mode mode, const char* name) {
  bool m = uwb.setMode(mode);
  bool r = resetModule();
  bool n = uwb.setNetworkId(NETWORK_ID);
  bool a = uwb.setAddress(myAddr);
  Serial.printf("  set %s mode: %s | network: %s | address: %s | reset: %s\n", name,
                m ? "OK" : "NO ANSWER", n ? "OK" : "NO ANSWER", a ? "OK" : "NO ANSWER", r ? "OK" : "NO ANSWER");
  return m && n && a;
}

bool setTagMode() { return setRole(RYUW122Mode::TAG, "TAG"); }

bool lastSendOk = false;

// One ping to a node; distance in cm, or -1 if no reply
int rangeOnce(const char* target) {
  strncpy(waitTarget, target, sizeof(waitTarget));
  replyCm = -1;
  const char* payload = "C";
  lastSendOk = uwb.anchorSendData(target, strlen(payload), payload);   // true = module said +OK
  unsigned long t0 = millis();
  while (millis() - t0 < REPLY_MS && replyCm < 0) {
    uwb.loop();
    delay(1);
  }
  return replyCm;
}

void runCalibration() {
  Serial.println("CAL: switching to ANCHOR mode");
  CalMsg res;
  memset(&res, 0, sizeof(res));
  res.magic = CAL_MAGIC; res.type = MSG_RESULT; res.from = NODE_NUM;
  long sum[NUM_NODES] = { 0 };
  unsigned long tStart = millis();
  anyReplies = 0;

  bool anchorOk = setRole(RYUW122Mode::ANCHOR, "ANCHOR");
  RYUW122Mode modeNow = uwb.getMode();
  Serial.printf("  module says its mode is: %s\n",
                modeNow == RYUW122Mode::ANCHOR ? "ANCHOR" : (modeNow == RYUW122Mode::TAG ? "TAG" : "UNKNOWN / no answer"));

  if (anchorOk) {
    delay(100);
    for (int s = 0; s < SAMPLES && millis() - tStart < SLOT_MS - 2500; s++) {   // leave time to switch back to TAG
      for (int j = 1; j <= NUM_NODES; j++) {
        if (j == NODE_NUM) continue;
        char target[9]; snprintf(target, sizeof(target), "NODE%04d", j);
        int cm = rangeOnce(target);
        if (s == 0) Serial.printf("  first ping %s: send %s -> %s\n", target,
                                  lastSendOk ? "accepted (+OK)" : "REJECTED",
                                  cm >= 0 ? (String(cm) + " cm").c_str() : "no reply");
        if (cm >= 0) { sum[j - 1] += cm; res.cnt[j - 1]++; }
        delay(50);
      }
    }
    Serial.printf("  replies seen from any node: %d\n", anyReplies);
  }

  Serial.println("CAL: switching back to TAG mode");
  setTagMode();

  for (int j = 0; j < NUM_NODES; j++) {
    res.d[j] = res.cnt[j] ? (sum[j] / (float)res.cnt[j]) / 100.0f : 0.0f;
    Serial.printf("CAL: to node %d = %.3f m (%d samples)\n", j + 1, res.d[j], res.cnt[j]);
  }
  for (int k = 0; k < 3; k++) { esp_now_send(BCAST, (uint8_t*)&res, sizeof(res)); delay(30); }
  Serial.println("CAL: done");
}

void setup() {
  Serial.begin(115200);
  delay(200);
  snprintf(myAddr, sizeof(myAddr), "NODE%04d", NODE_NUM);

  Serial.printf("\n=== Node_Cal v7 (library) as %s ===\n", myAddr);
  uwb.begin();                 // starts serial + resets module (does not talk to it)
  delay(200);
  bool ok = setTagMode();      // first real conversation with the module
  Serial.println(ok ? "Module answered: YES" : "Module answered: NO");
  uwb.onAnchorReceive(onAnchorDataReceived);

  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) Serial.println("ESP-NOW init FAILED");
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer;
  memset(&peer, 0, sizeof(peer));
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0; peer.encrypt = false;
  esp_now_add_peer(&peer);

  Serial.printf("Node %s ready (TAG mode)\n", myAddr);
}

void loop() {
  if (calRequested) {
    calRequested = false;
    if (!calScheduled) {
      calScheduled = true;
      calAt = millis() + 500 + (NODE_NUM - 1) * SLOT_MS;
      Serial.printf("CAL: request received, my slot starts in %lu ms\n", calAt - millis());
    }
  }
  if (calScheduled && (long)(millis() - calAt) >= 0) {
    runCalibration();
    calScheduled = false;
  }

  uwb.loop();
  delay(2);
}