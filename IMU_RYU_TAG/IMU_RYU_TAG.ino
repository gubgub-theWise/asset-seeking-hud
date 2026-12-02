// TAG: IMU heading + RYUW122 tag. Heading rides on every anchor ping.
#include <Wire.h>

#define UWB_RX  16
#define UWB_TX  17
#define UWB_RST 4
#define MPU     0x68

float gzBias = 0, heading = 0;
uint32_t lastUs, lastSendMs = 0;
String usbLine, uwbLine;
bool autoSend = true;

int16_t readGz() {
  Wire.beginTransmission(MPU);
  Wire.write(0x47);
  Wire.endTransmission(false);
  Wire.requestFrom(MPU, 2);
  return (Wire.read() << 8) | Wire.read();
}

void imuInit() {
  Wire.begin(21, 22);
  Wire.beginTransmission(MPU); Wire.write(0x6B); Wire.write(0x00); Wire.endTransmission(); // wake
  Wire.beginTransmission(MPU); Wire.write(0x1A); Wire.write(0x03); Wire.endTransmission(); // DLPF
  delay(3000);                                   // warm-up
  long sum = 0;
  for (int i = 0; i < 2000; i++) { sum += readGz(); delay(2); }
  gzBias = sum / 2000.0;
  lastUs = micros();
}

void uwbInit() {
  pinMode(UWB_RST, OUTPUT);
  digitalWrite(UWB_RST, HIGH); delay(50);
  digitalWrite(UWB_RST, LOW);  delay(500);
  digitalWrite(UWB_RST, HIGH); delay(50);
  Serial2.begin(115200, SERIAL_8N1, UWB_RX, UWB_TX);
  delay(100);
  while (Serial2.available()) Serial2.read();
}

void updateHeading() {
  float rate = (readGz() - gzBias) / 131.0;
  if (fabs(rate) < 0.3) rate = 0;                // deadband
  uint32_t now = micros();
  heading += rate * (now - lastUs) / 1e6;
  lastUs = now;
  if (heading >= 180) heading -= 360;            // wrap to -180..180
  if (heading < -180) heading += 360;
}

void setup() {
  Serial.begin(115200);
  Serial.println("calibrating gyro, keep still...");
  imuInit();
  uwbInit();
  Serial.println("ready");
}

void loop() {
  updateHeading();

  // every 200 ms: preload heading as tag data + print it
  if (autoSend && millis() - lastSendMs >= 200) {
    lastSendMs = millis();
    char buf[8];
    int n = snprintf(buf, sizeof(buf), "%.1f", heading);
    Serial2.printf("AT+TAG_SEND=%d,%s\r\n", n, buf);
    Serial.printf("HDG %s\n", buf);
  }

  // UWB -> USB, line by line, hide +OK spam
  while (Serial2.available()) {
    char c = Serial2.read();
    if (c == '\n') {
      uwbLine.trim();
      if (uwbLine.length() && !(autoSend && uwbLine == "+OK")) Serial.println("UWB< " + uwbLine);
      uwbLine = "";
    } else uwbLine += c;
  }

  // USB -> UWB passthrough for manual AT commands
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (usbLine == "!") {
        autoSend = !autoSend;
        Serial.println(autoSend ? "auto ON" : "auto OFF");
      } else if (usbLine.length()) {
        Serial2.print(usbLine + "\r\n");
      }
      usbLine = "";
    } else usbLine += c;
  }

  delay(5);
}