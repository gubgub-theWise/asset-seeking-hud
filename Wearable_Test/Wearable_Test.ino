// Wearable_Test.ino
// WEARABLE (blue): RYUW122 in ANCHOR mode polls 4 fixed nodes (TAG mode),
// collects distances and computes position by least-squares trilateration.
//   4 fresh nodes at different heights -> 3D (x, y, z)
//   3 fresh nodes, or nodes all at one height -> 2D (x, y), z = WEARABLE_Z
// Based on xreef/RYUW122 example anchor_serial (Renzo Mischianti).
// Arduino IDE on Windows, board: ESP32 Dev Module, 115200 baud.
// ONLY flash this onto the blue board (sets ANCHOR mode; odd units go silent in it).

#include <Arduino.h>
#include <RYUW122.h>

#define ASCI_MAP_ENABLE
#define PLOTTER_MODE   // Tools > Serial Plotter. Comment out for text status + map in Serial Monitor.
#define NUM_NODES 4

#ifdef PLOTTER_MODE
const unsigned long PRINT_MS = 250;    // plotter update rate (ms)
#else
const unsigned long PRINT_MS = 1000;   // text status rate (ms)
#endif

// Network and addresses
const char* NETWORK_ID = "Anchor12";
const char* MASTER_ADDRESS = "WEAR0001";

// Fixed nodes: black, red, yellow, odd unit #1
const char* targetTagAddresses[NUM_NODES] = { "NODE0001", "NODE0002", "NODE0003", "NODE0004" };

// Node coordinates in meters, measured from NODE0001's antenna.
// z = height above NODE0001. For 3D: raise 2 nodes on DIAGONAL corners (e.g. 2 and 4)
// at least MIN_Z_SPREAD higher, and enter their heights. All z equal = 2D only.
// Placeholders: replace with measured values.
struct Point { double x; double y; double z; };
Point tagPositions[NUM_NODES] = {
  {0.0, 0.0, 0.0},   // NODE0001 black
  {1.5, 0.0, 0.0},   // NODE0002 red
  {1.5, 1.0, 0.0},   // NODE0003 yellow
  {0.0, 1.0, 0.0}    // NODE0004 odd
};

// Wearable height above NODE0001 (m), used only in 2D mode
const double WEARABLE_Z = 0.0;
// Minimum node height difference (m) before 3D is attempted
const double MIN_Z_SPREAD = 0.2;

// Pins (ESP32-DevKitC-32)
#define RX_PIN 16    // RYUW122 TXD
#define TX_PIN 17    // RYUW122 RXD
#define RESET_PIN 4  // RYUW122 NRST (active LOW)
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

void printStatusToSerial();
void printPlotterLine();
void printAsciiMap();
void onAnchorDataReceived(const char* tagAddress, int payloadLength, const char* data, int distanceCm, int rssi);
bool tryTrilateration();

void printStatusToSerial() {
  Serial.println();
  Serial.println(F("---- STATUS ----"));
  Serial.print(F("Network: ")); Serial.println(NETWORK_ID);
  Serial.print(F("This (master) addr: ")); Serial.println(MASTER_ADDRESS);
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
    Serial.println(is3D ? F(" m (3D)") : F(" m (2D, z assumed)"));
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

  // nodes '1'..'4'
  for (int i = 0; i < NUM_NODES; i++) {
    int gx = (int)((tagPositions[i].x - minx) * sx + 0.5);
    int gy = (int)((tagPositions[i].y - miny) * sy + 0.5);
    if (gx < 0) gx = 0; if (gx >= W) gx = W - 1; if (gy < 0) gy = 0; if (gy >= H) gy = H - 1;
    grid[gy][gx] = '1' + i;
  }
  // wearable 'X'
  if (havePosition) {
    int gx = (int)((estimatedX - minx) * sx + 0.5);
    int gy = (int)((estimatedY - miny) * sy + 0.5);
    if (gx < 0) gx = 0; if (gx >= W) gx = W - 1; if (gy < 0) gy = 0; if (gy >= H) gy = H - 1;
    grid[gy][gx] = 'X';
  }

  Serial.println(F("--- ASCII MAP (top view) ---"));
  Serial.print('+'); for (int i = 0; i < W; i++) Serial.print('-'); Serial.println('+');
  for (int y = 0; y < H; y++) { Serial.print('|'); Serial.print(grid[y]); Serial.println('|'); }
  Serial.print('+'); for (int i = 0; i < W; i++) Serial.print('-'); Serial.println('+');
  Serial.println(F("--- END MAP ---"));
}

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

  // Solve only; printing happens on a timer in loop()
  havePosition = tryTrilateration();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println(F("\n=== RYUW122 Positioning - Wearable (4 nodes, 3D) ==="));

  Serial.println(F("Init UWB module..."));
  if (!uwb.begin()) {
    Serial.println(F("UWB Init FAILED! Check wiring / reset"));
    for (;;);
  }
  Serial.println(F("RYUW122 module OK"));
  delay(200);

  if (!uwb.setMode(RYUW122Mode::ANCHOR)) Serial.println(F("Failed to set ANCHOR mode"));
  uwb.setNetworkId(NETWORK_ID);
  uwb.setAddress(MASTER_ADDRESS);
  uwb.onAnchorReceive(onAnchorDataReceived);

  Serial.println(F("READY"));
  Serial.print(F("Net: ")); Serial.println(NETWORK_ID);
  Serial.print(F("Addr: ")); Serial.println(MASTER_ADDRESS);

  lastPollTime = millis();
  lastPrintTime = millis();
}

void loop() {
  if (millis() - lastPollTime >= SEND_INTERVAL) {
    const char* payload = "P";
    const char* target = targetTagAddresses[pollIndex];
    uwb.anchorSendData(target, strlen(payload), payload);
    pollIndex = (pollIndex + 1) % NUM_NODES;
    lastPollTime = millis();
  }

  uwb.loop();

  if (millis() - lastPrintTime >= PRINT_MS) {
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
  if (fabs(D) < 1e-9) return false;   // nodes on one plane (e.g. high nodes on the same side)
  double Mx[3][3], My[3][3], Mz[3][3];
  for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { Mx[r][c] = M[r][c]; My[r][c] = M[r][c]; Mz[r][c] = M[r][c]; }
  for (int r = 0; r < 3; r++) { Mx[r][0] = v[r]; My[r][1] = v[r]; Mz[r][2] = v[r]; }
  estimatedX = det3(Mx) / D;
  estimatedY = det3(My) / D;
  estimatedZ = det3(Mz) / D;
  return true;
}

// 2D least squares over n >= 3 fresh nodes, distances projected to z = WEARABLE_Z
static bool solve2D(const int* idx, int n) {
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

// 3D when 4 fresh nodes span enough height, otherwise 2D (needs >= 3 fresh nodes)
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

  if (n >= 4 && (zmax - zmin) >= MIN_Z_SPREAD && solve3D(idx, n)) { is3D = true; return true; }
  if (solve2D(idx, n)) { is3D = false; return true; }
  return false;
}