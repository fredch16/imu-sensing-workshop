/*
  GOAL
  Track orientation with a quaternion and push the MPU6050 to its technical limits.

  NEW IN THIS CHECKPOINT
  - 1 kHz sampling through the MPU6050's on-chip FIFO: no lost samples, dt from the sensor's own clock
  - 400 kHz I2C, gyro-locked PLL clock, ±2000 °/s gyro, ±4 g accelerometer, 42 Hz digital low-pass filter
  - Orientation stored as a quaternion and integrated as an exact rotation (no gimbal lock in the filter)
  - Mahony filter: gravity corrects roll/pitch, an integral term learns leftover gyro bias
  - Accelerometer gating: shaking and linear acceleration do not corrupt the gravity reference
  - Stillness detection keeps re-learning the gyro bias, which slows yaw drift
  - Absolute roll/pitch from gravity at startup; automatic recovery if the sensor drops out

  UNLOCKED API
  See API.md in this folder.

  SUCCESS LOOKS LIKE
  Serial Monitor shows a few "# ..." lines, then about 100 records per second such as: 1.234/-2.345/3.456
  Lying still, roll and pitch hold steady to a few hundredths of a degree and yaw barely creeps.

  THINK ABOUT
  - Why can a quaternion never hit gimbal lock when roll/pitch/yaw can?
  - Why can gravity correct roll and pitch, but never yaw?
  - What does the accelerometer "see" as gravity while you shake the board?
*/
#include <Arduino.h>
#include <Wire.h>
#include <math.h>

// ---------------------------------------------------------------- wiring
const int SDA_PIN = 25;
const int SCL_PIN = 26;
const uint32_t I2C_HZ = 400000;              // MPU6050 fast-mode maximum
const uint8_t MPU_ADDRESS = 0x68;            // AD0 low

// ---------------------------------------------------------------- registers
const uint8_t REG_SMPLRT_DIV = 0x19;
const uint8_t REG_CONFIG = 0x1A;
const uint8_t REG_GYRO_CONFIG = 0x1B;
const uint8_t REG_ACCEL_CONFIG = 0x1C;
const uint8_t REG_FIFO_EN = 0x23;
const uint8_t REG_INT_ENABLE = 0x38;
const uint8_t REG_INT_STATUS = 0x3A;
const uint8_t REG_TEMP_OUT_H = 0x41;
const uint8_t REG_SIGNAL_PATH_RESET = 0x68;
const uint8_t REG_USER_CTRL = 0x6A;
const uint8_t REG_PWR_MGMT_1 = 0x6B;
const uint8_t REG_FIFO_COUNT_H = 0x72;
const uint8_t REG_FIFO_R_W = 0x74;
const uint8_t REG_WHO_AM_I = 0x75;

// ---------------------------------------------------------------- sensor setup
const float SAMPLE_HZ = 1000.0f;             // DLPF on: 1 kHz / (1 + SMPLRT_DIV), SMPLRT_DIV = 0
const float DT = 1.0f / SAMPLE_HZ;           // exact, because the sensor's clock paces the FIFO
const float ACCEL_LSB_PER_G = 8192.0f;       // ±4 g
const float GYRO_LSB_PER_DPS = 16.4f;        // ±2000 °/s
const size_t SAMPLE_BYTES = 12;              // accel XYZ then gyro XYZ, big-endian int16
const size_t FIFO_BYTES = 1024;
const size_t MAX_BATCH = 10;                 // 120 bytes per read fits the 128-byte Wire buffer

// ---------------------------------------------------------------- filter tuning
const float KP = 1.0f;                       // gravity correction strength (rad/s per unit error)
const float KP_STARTUP = 10.0f;              // converge quickly in the first second
const float STARTUP_S = 1.0f;
const float KI = 0.02f;                      // learns leftover roll/pitch gyro bias
const float KI_LIMIT = 0.05f;                // rad/s cap on the learned correction (~3 °/s)
const float ACCEL_GATE_G = 0.15f;            // no gravity correction when |a| is this far from 1 g
const float STILL_GYRO_DPS = 2.0f;           // "still" = slower than this ...
const float STILL_ACCEL_G = 0.04f;           // ... and |a| within this of 1 g ...
const float STILL_TIME_S = 0.5f;             // ... for at least this long
const float BIAS_TIME_CONSTANT_S = 4.0f;     // how quickly bias follows while still
const uint16_t OUTPUT_DIVIDER = 10;          // 1000 Hz / 10 = 100 records per second

const float RAD_PER_DEG = PI / 180.0f;
const float DEG_PER_RAD = 180.0f / PI;

// ---------------------------------------------------------------- state
struct Sample { float ax, ay, az, gx, gy, gz; };   // g and °/s, before bias correction

float q0 = 1, q1 = 0, q2 = 0, q3 = 0;        // orientation: body → world, scalar first
float gyroBias[3];                           // °/s
float integralFb[3];                         // rad/s, Mahony integral term
float stillTime = 0;
float runTime = 0;
uint16_t outputCounter = 0;
uint16_t consecutiveErrors = 0;
uint32_t lastRecoveryMs = 0;
uint32_t overflowCount = 0;

// ================================================================ I2C helpers
bool writeRegister(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPU_ADDRESS);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission(true) == 0;
}

bool readRegisters(uint8_t firstRegister, uint8_t *data, size_t count) {
  Wire.beginTransmission(MPU_ADDRESS);
  Wire.write(firstRegister);
  if (Wire.endTransmission(false) != 0) return false;
  size_t received = Wire.requestFrom(MPU_ADDRESS, count, true);
  if (received != count) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (size_t i = 0; i < count; i++) data[i] = Wire.read();
  return true;
}

int16_t signedWord(const uint8_t *data) {
  return (int16_t)((uint16_t(data[0]) << 8) | data[1]);
}

// ================================================================ sensor
bool resetFifo() {
  uint8_t status;
  return writeRegister(REG_FIFO_EN, 0x00) &&          // stop filling
         writeRegister(REG_USER_CTRL, 0x04) &&        // FIFO_RESET
         writeRegister(REG_FIFO_EN, 0x78) &&          // accel + gyro X/Y/Z into the FIFO
         writeRegister(REG_USER_CTRL, 0x40) &&        // FIFO_EN
         readRegisters(REG_INT_STATUS, &status, 1);   // clear any stale overflow flag
}

bool configureSensor(bool verbose) {
  if (!writeRegister(REG_PWR_MGMT_1, 0x80)) return false;   // full device reset
  delay(100);
  if (!writeRegister(REG_SIGNAL_PATH_RESET, 0x07)) return false;
  delay(100);

  uint8_t who = 0;
  if (!readRegisters(REG_WHO_AM_I, &who, 1)) return false;
  if (verbose) {
    Serial.print("# WHO_AM_I 0x");
    Serial.print(who, HEX);
    Serial.println(who == 0x68 ? " (MPU6050)" : " (unexpected: clone or wrong chip, continuing)");
  }

  return writeRegister(REG_PWR_MGMT_1, 0x01) &&       // wake, clock = PLL on gyro X (more stable)
         writeRegister(REG_SMPLRT_DIV, 0x00) &&       // 1 kHz sample rate
         writeRegister(REG_CONFIG, 0x03) &&           // DLPF: accel 44 Hz, gyro 42 Hz
         writeRegister(REG_GYRO_CONFIG, 0x18) &&      // ±2000 °/s
         writeRegister(REG_ACCEL_CONFIG, 0x08) &&     // ±4 g
         writeRegister(REG_INT_ENABLE, 0x10) &&       // latch FIFO overflow in INT_STATUS
         resetFifo();
}

float readTemperatureC() {
  uint8_t data[2];
  if (!readRegisters(REG_TEMP_OUT_H, data, 2)) return NAN;
  return signedWord(data) / 340.0f + 36.53f;
}

// Reads up to maxSamples from the FIFO.
// Returns the number read, -1 on an I2C error, -2 after an overflow (FIFO is reset).
int readFifo(Sample *out, size_t maxSamples) {
  uint8_t countBytes[2];
  if (!readRegisters(REG_FIFO_COUNT_H, countBytes, 2)) return -1;
  uint16_t count = (uint16_t(countBytes[0]) << 8) | countBytes[1];

  // Only a (nearly) full FIFO means samples were lost and the 12-byte framing may be broken.
  // A count that is not a multiple of 12 is normal: the chip is part-way through writing a sample.
  if (count >= FIFO_BYTES - SAMPLE_BYTES) {
    overflowCount++;
    return resetFifo() ? -2 : -1;
  }

  // Leave the newest sample in the queue: it may still be being written.
  size_t complete = count / SAMPLE_BYTES;
  size_t n = min(complete > 0 ? complete - 1 : 0, maxSamples);
  if (n == 0) return 0;

  uint8_t data[MAX_BATCH * SAMPLE_BYTES];
  if (!readRegisters(REG_FIFO_R_W, data, n * SAMPLE_BYTES)) return -1;

  for (size_t i = 0; i < n; i++) {
    const uint8_t *d = data + i * SAMPLE_BYTES;
    out[i].ax = signedWord(d + 0) / ACCEL_LSB_PER_G;
    out[i].ay = signedWord(d + 2) / ACCEL_LSB_PER_G;
    out[i].az = signedWord(d + 4) / ACCEL_LSB_PER_G;
    out[i].gx = signedWord(d + 6) / GYRO_LSB_PER_DPS;
    out[i].gy = signedWord(d + 8) / GYRO_LSB_PER_DPS;
    out[i].gz = signedWord(d + 10) / GYRO_LSB_PER_DPS;
  }
  return (int)n;
}

// ================================================================ calibration
// Averages 1.5 s of samples. Only accepts the result if the board was genuinely still,
// so a bump during startup can't bake a wrong bias into every later reading.
bool calibrate(float accelMean[3]) {
  const int SETTLE = 200, COUNT = 1500;
  Serial.println("# Keep still: calibrating gyro");

  for (int attempt = 1; attempt <= 8; attempt++) {
    double gSum[3] = {0}, gSq[3] = {0}, aSum[3] = {0};
    int seen = 0, used = 0, errors = 0;
    Sample batch[MAX_BATCH];
    if (!resetFifo()) return false;

    while (used < COUNT) {
      int n = readFifo(batch, MAX_BATCH);
      if (n < 0) {
        if (n == -1 && ++errors > 50) return false;
        continue;
      }
      for (int i = 0; i < n && used < COUNT; i++) {
        if (seen++ < SETTLE) continue;                 // let the filters settle after reset
        const float g[3] = {batch[i].gx, batch[i].gy, batch[i].gz};
        for (int k = 0; k < 3; k++) { gSum[k] += g[k]; gSq[k] += g[k] * g[k]; }
        aSum[0] += batch[i].ax; aSum[1] += batch[i].ay; aSum[2] += batch[i].az;
        used++;
      }
      if (n == 0) delay(2);
    }

    bool still = true;
    for (int k = 0; k < 3; k++) {
      float mean = gSum[k] / COUNT;
      float stdev = sqrtf(fmaxf(0.0f, gSq[k] / COUNT - mean * mean));
      if (stdev > 0.3f) still = false;
      gyroBias[k] = mean;
      accelMean[k] = aSum[k] / COUNT;
    }
    float aNorm = sqrtf(accelMean[0] * accelMean[0] + accelMean[1] * accelMean[1] + accelMean[2] * accelMean[2]);
    if (fabsf(aNorm - 1.0f) > 0.15f) still = false;

    if (still) {
      Serial.print("# Gyro bias ");
      Serial.print(gyroBias[0], 3); Serial.print(' ');
      Serial.print(gyroBias[1], 3); Serial.print(' ');
      Serial.print(gyroBias[2], 3);
      Serial.print(" deg/s at ");
      Serial.print(readTemperatureC(), 1);
      Serial.println(" C");
      return true;
    }
    Serial.println("# Movement detected: hold still, recalibrating");
  }
  return false;
}

// ================================================================ quaternion maths
void normalizeQuaternion() {
  float n = sqrtf(q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3);
  if (n <= 0.0f) { q0 = 1; q1 = q2 = q3 = 0; return; }
  q0 /= n; q1 /= n; q2 /= n; q3 /= n;
}

// Start from gravity: absolute roll/pitch, yaw = 0 (gravity says nothing about heading)
void initialiseFromAccel(const float a[3]) {
  float roll = atan2f(a[1], a[2]);
  float pitch = atan2f(-a[0], sqrtf(a[1] * a[1] + a[2] * a[2]));
  float cr = cosf(roll * 0.5f), sr = sinf(roll * 0.5f);
  float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
  q0 = cr * cp; q1 = sr * cp; q2 = cr * sp; q3 = -sr * sp;   // yaw = 0
  normalizeQuaternion();
}

// Rotate q by the body rate w (rad/s) for one sample, exactly: q ← q ⊗ exp(w·dt/2)
void integrateRotation(float wx, float wy, float wz) {
  float rate = sqrtf(wx * wx + wy * wy + wz * wz);
  float half = 0.5f * rate * DT;
  float c = cosf(half);
  float s = rate > 1e-9f ? sinf(half) / rate : 0.5f * DT;
  float p0 = c, p1 = wx * s, p2 = wy * s, p3 = wz * s;
  float r0 = q0 * p0 - q1 * p1 - q2 * p2 - q3 * p3;
  float r1 = q0 * p1 + q1 * p0 + q2 * p3 - q3 * p2;
  float r2 = q0 * p2 - q1 * p3 + q2 * p0 + q3 * p1;
  float r3 = q0 * p3 + q1 * p2 - q2 * p1 + q3 * p0;
  q0 = r0; q1 = r1; q2 = r2; q3 = r3;
  normalizeQuaternion();
}

// ================================================================ fusion
void updateFilter(const Sample &s) {
  runTime += DT;

  // Bias-corrected rates
  float gDps[3] = {s.gx - gyroBias[0], s.gy - gyroBias[1], s.gz - gyroBias[2]};
  float aNorm = sqrtf(s.ax * s.ax + s.ay * s.ay + s.az * s.az);

  // Stillness: keep re-learning the bias (the only thing that can slow yaw drift without a magnetometer)
  float gMag = sqrtf(gDps[0] * gDps[0] + gDps[1] * gDps[1] + gDps[2] * gDps[2]);
  bool still = gMag < STILL_GYRO_DPS && fabsf(aNorm - 1.0f) < STILL_ACCEL_G;
  stillTime = still ? stillTime + DT : 0.0f;
  if (stillTime > STILL_TIME_S) {
    const float k = DT / BIAS_TIME_CONSTANT_S;
    gyroBias[0] += k * (s.gx - gyroBias[0]);
    gyroBias[1] += k * (s.gy - gyroBias[1]);
    gyroBias[2] += k * (s.gz - gyroBias[2]);
  }

  float wx = gDps[0] * RAD_PER_DEG, wy = gDps[1] * RAD_PER_DEG, wz = gDps[2] * RAD_PER_DEG;

  // Mahony correction: rotate the estimate so its "down" agrees with the measured gravity.
  // Trust drops to zero as |a| moves away from 1 g (shaking, linear acceleration).
  float trust = 1.0f - fabsf(aNorm - 1.0f) / ACCEL_GATE_G;
  if (trust > 0.0f && aNorm > 0.1f) {
    trust = fminf(trust, 1.0f);
    float ax = s.ax / aNorm, ay = s.ay / aNorm, az = s.az / aNorm;
    float vx = 2.0f * (q1 * q3 - q0 * q2);               // gravity direction predicted by q
    float vy = 2.0f * (q0 * q1 + q2 * q3);
    float vz = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
    float ex = ay * vz - az * vy;                        // error = measured × predicted
    float ey = az * vx - ax * vz;
    float ez = ax * vy - ay * vx;

    bool starting = runTime < STARTUP_S;
    float kp = (starting ? KP_STARTUP : KP) * trust;
    if (!starting) {
      float ki = KI * trust * DT;
      integralFb[0] = constrain(integralFb[0] + ki * ex, -KI_LIMIT, KI_LIMIT);
      integralFb[1] = constrain(integralFb[1] + ki * ey, -KI_LIMIT, KI_LIMIT);
      integralFb[2] = constrain(integralFb[2] + ki * ez, -KI_LIMIT, KI_LIMIT);
    }
    wx += kp * ex; wy += kp * ey; wz += kp * ez;
  }
  wx += integralFb[0]; wy += integralFb[1]; wz += integralFb[2];

  integrateRotation(wx, wy, wz);
}

// Quaternion → roll/pitch/yaw (Z-Y-X), the same convention the visualizer expects
void printEuler() {
  float roll = atan2f(2.0f * (q0 * q1 + q2 * q3), 1.0f - 2.0f * (q1 * q1 + q2 * q2));
  float sinPitch = constrain(2.0f * (q0 * q2 - q3 * q1), -1.0f, 1.0f);
  float pitch = asinf(sinPitch);
  float yaw = atan2f(2.0f * (q0 * q3 + q1 * q2), 1.0f - 2.0f * (q2 * q2 + q3 * q3));
  Serial.print(roll * DEG_PER_RAD, 3);
  Serial.print('/');
  Serial.print(pitch * DEG_PER_RAD, 3);
  Serial.print('/');
  Serial.println(yaw * DEG_PER_RAD, 3);
}

// ================================================================ Arduino
bool startSensor() {
  float accelMean[3];
  if (!configureSensor(true) || !calibrate(accelMean)) return false;
  initialiseFromAccel(accelMean);
  integralFb[0] = integralFb[1] = integralFb[2] = 0;
  runTime = 0;
  stillTime = 0;
  return resetFifo();
}

void setup() {
  Serial.setTxBufferSize(1024);               // printing never stalls the 1 kHz loop
  Serial.begin(115200);
  delay(300);
  Wire.begin(SDA_PIN, SCL_PIN, I2C_HZ);
  Wire.setTimeOut(10);                        // a stuck bus can't freeze the loop

  Serial.println("# 07 quaternion: MPU6050 at 1 kHz via FIFO, +-2000 dps, +-4 g, DLPF 42 Hz, I2C 400 kHz");
  while (!startSensor()) {
    Serial.println("# Setup failed: check VCC, GND, SDA (GPIO 25) and SCL (GPIO 26). Retrying...");
    delay(2000);
  }
  Serial.println("# Streaming roll/pitch/yaw at 100 Hz");
}

void loop() {
  Sample batch[MAX_BATCH];
  int n = readFifo(batch, MAX_BATCH);

  if (n == -1) {                               // I2C error: recover if it persists
    if (++consecutiveErrors == 50) Serial.println("# Sensor read failed: reinitialising");
    if (consecutiveErrors >= 50 && millis() - lastRecoveryMs > 1000) {
      lastRecoveryMs = millis();
      if (configureSensor(false)) {            // keeps the learned bias and orientation
        consecutiveErrors = 0;
        Serial.println("# Sensor recovered");
      }
    }
    return;
  }
  consecutiveErrors = 0;
  if (n == -2) {
    Serial.println("# FIFO overflow: resynchronised");
    return;
  }

  for (int i = 0; i < n; i++) {
    updateFilter(batch[i]);
    if (++outputCounter >= OUTPUT_DIVIDER) {
      outputCounter = 0;
      printEuler();
    }
  }
}
