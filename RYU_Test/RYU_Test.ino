// ESP32 <-> RYUW122 line-buffered passthrough (debug)
#define UWB_RX  16
#define UWB_TX  17
#define UWB_RST 4

String line;

void setup() {
  Serial.begin(115200);

  pinMode(UWB_RST, OUTPUT);
  digitalWrite(UWB_RST, HIGH);  delay(50);
  digitalWrite(UWB_RST, LOW); delay(500);
  digitalWrite(UWB_RST, HIGH);  delay(50);

  Serial2.begin(115200, SERIAL_8N1, UWB_RX, UWB_TX);
  delay(100);
  while (Serial2.available()) Serial2.read();   // flush boot junk
  Serial.println("ready - type a command");
}

void loop() {
  // build a line from USB, ignore whatever line ending the monitor adds
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (line.length()) {
        String out = line + "\r\n";
        Serial.print(">> ");
        for (char b : out) Serial.printf("%02X ", (uint8_t)b);
        Serial.println();
        Serial2.print(out);
        line = "";
      }
    } else {
      line += c;
    }
  }

  // print module replies
  while (Serial2.available()) Serial.write(Serial2.read());
}