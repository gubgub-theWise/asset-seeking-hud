#include <Wire.h>
#define MPU 0x68

float gzBias = 0, heading = 0;
uint32_t lastUs;

int16_t readGz() {
  Wire.beginTransmission(MPU);
  Wire.write(0x47);
  Wire.endTransmission(false);
  Wire.requestFrom(MPU, 2);
  return (Wire.read() << 8) | Wire.read();
}

void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);
  Wire.beginTransmission(MPU);
  Wire.write(0x6B); Wire.write(0x00);   // PWR_MGMT_1: wake up
  Wire.endTransmission();

  Wire.beginTransmission(MPU);
  Wire.write(0x1A); Wire.write(0x03);   // CONFIG: low-pass ~44 Hz
  Wire.endTransmission();
  delay(3000);                           // warm-up

  long sum = 0;
  for (int i = 0; i < 2000; i++) { sum += readGz(); delay(2); }
  gzBias = sum / 2000.0;
  Serial.printf("bias = %.2f deg/s\n", gzBias / 131.0);
  lastUs = micros();
}

void loop() {
  float rate = (readGz() - gzBias) / 131.0;   // deg/s
  if (fabs(rate) < 0.3) rate = 0;             // deadband
  uint32_t now = micros();
  heading += rate * (now - lastUs) / 1e6;
  lastUs = now;
  Serial.printf("%.2f\t%.1f\n", rate, heading);
  delay(10);
}