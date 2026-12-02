#include <Wire.h>

void setup() {
  Serial.begin(115200);
  delay(500);
  Wire.begin(21, 22);  // SDA, SCL

  Serial.println("I2C scan:");
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) Serial.printf("  found 0x%02X\n", a);
  }

  Wire.beginTransmission(0x68);
  Wire.write(0x75);              // WHO_AM_I register
  Wire.endTransmission(false);
  Wire.requestFrom(0x68, 1);
  if (Wire.available()) Serial.printf("WHO_AM_I = 0x%02X\n", Wire.read());
  else Serial.println("no reply from 0x68");
}

void loop() {}