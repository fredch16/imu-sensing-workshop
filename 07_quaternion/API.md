# Level 07 API — Quaternions at the sensor's limit

## Mission

Replace the three-angle filter with a **quaternion** that is updated from **every** sample the MPU6050 can produce (1000 per second), corrected by gravity, and protected against shaking and gyro drift. Keep the same `roll/pitch/yaw` output so the visualizer works unchanged, now at 100 records per second.

Everything from [Level 06](../06_final_serial/API.md) remains unlocked.

## Unlocked: faster, sharper sensor setup

| Register | Address | Value | Effect |
| --- | --- | --- | --- |
| `PWR_MGMT_1` | `0x6B` | `0x80`, then `0x01` | Full reset, then wake with the gyro-locked PLL clock (more stable than the internal oscillator) |
| `SIGNAL_PATH_RESET` | `0x68` | `0x07` | Reset the gyro, accel and temperature signal paths |
| `SMPLRT_DIV` | `0x19` | `0x00` | Sample rate = 1 kHz / (1 + divider) = **1 kHz** |
| `CONFIG` | `0x1A` | `0x03` | Digital low-pass filter: accel 44 Hz, gyro 42 Hz (removes vibration before it aliases) |
| `GYRO_CONFIG` | `0x1B` | `0x18` | ±2000 °/s, **16.4 LSB per °/s**, so fast flicks never saturate |
| `ACCEL_CONFIG` | `0x1C` | `0x08` | ±4 g, **8192 LSB per g**, so headroom for shakes |
| `WHO_AM_I` | `0x75` | read | `0x68` on a genuine MPU6050 |
| `TEMP_OUT_H` | `0x41` | read 2 bytes | °C = raw / 340 + 36.53 |

### `Wire.begin(int sda, int scl, uint32_t frequency)`

Use `400000`: the MPU6050's fast-mode maximum.

### `Wire.setTimeOut(uint16_t milliseconds)`

Limits how long a transfer may block, so a loose wire can't freeze the program.

## Unlocked: the FIFO

The MPU6050 can queue samples in a 1024-byte FIFO, timed by its own clock. Reading the queue means you never miss a sample and every sample is exactly `1 / 1000` s apart.

| Register | Address | Value | Effect |
| --- | --- | --- | --- |
| `FIFO_EN` | `0x23` | `0x78` | Queue accel X/Y/Z and gyro X/Y/Z (12 bytes per sample) |
| `USER_CTRL` | `0x6A` | `0x04`, then `0x40` | Reset the FIFO, then enable it |
| `INT_ENABLE` | `0x38` | `0x10` | Latch FIFO overflow in `INT_STATUS` (`0x3A`) |
| `FIFO_COUNT_H` | `0x72` | read 2 bytes | Number of bytes waiting (big-endian) |
| `FIFO_R_W` | `0x74` | read N bytes | Pops queued bytes in order |

Each 12-byte sample is `AX AY AZ GX GY GZ`, every value a big-endian `int16_t`.

```cpp
uint16_t count = (uint16_t(countBytes[0]) << 8) | countBytes[1];
size_t complete = count / 12;
size_t samples = min(complete > 0 ? complete - 1 : 0, 10);   // keep the newest; 10 × 12 = 120 bytes fits the Wire buffer
```

A `count` that is not a multiple of 12 is normal: the chip is part-way through writing a sample. Always leave the newest sample in the queue, because reading a half-written sample returns garbage and shifts every later sample out of line. Only a count near the 1024-byte limit means the queue overflowed and lost samples: reset it and carry on.

## Unlocked: quaternions

A unit quaternion `q = (q0, q1, q2, q3)` stores an orientation as one rotation, with no gimbal lock. Keep it at length 1:

```cpp
float n = sqrtf(q0*q0 + q1*q1 + q2*q2 + q3*q3);
q0 /= n; q1 /= n; q2 /= n; q3 /= n;
```

### Rotating by the gyro

For body rates `w` (rad/s) over one sample `dt`, rotate exactly by the angle `|w|·dt`:

```cpp
float rate = sqrtf(wx*wx + wy*wy + wz*wz);
float half = 0.5f * rate * dt;
float s = sinf(half) / rate;                 // guard rate ≈ 0
// p = (cosf(half), wx*s, wy*s, wz*s);  then  q = q ⊗ p
```

Quaternion product `r = q ⊗ p`:

```cpp
r0 = q0*p0 - q1*p1 - q2*p2 - q3*p3;
r1 = q0*p1 + q1*p0 + q2*p3 - q3*p2;
r2 = q0*p2 - q1*p3 + q2*p0 + q3*p1;
r3 = q0*p3 + q1*p2 - q2*p1 + q3*p0;
```

### Back to roll/pitch/yaw for the wire protocol

```cpp
roll  = atan2f(2*(q0*q1 + q2*q3), 1 - 2*(q1*q1 + q2*q2));
pitch = asinf(constrain(2*(q0*q2 - q3*q1), -1, 1));
yaw   = atan2f(2*(q0*q3 + q1*q2), 1 - 2*(q2*q2 + q3*q3));
```

## Unlocked: the Mahony filter

Predict where gravity should point from `q`, compare with the normalised accelerometer, and nudge the gyro rates toward agreement:

```cpp
vx = 2*(q1*q3 - q0*q2);  vy = 2*(q0*q1 + q2*q3);  vz = q0*q0 - q1*q1 - q2*q2 + q3*q3;
ex = ay*vz - az*vy;  ey = az*vx - ax*vz;  ez = ax*vy - ay*vx;   // measured × predicted
w += Kp * e + integral;          integral += Ki * e * dt;
```

| Term | Role | Value used |
| --- | --- | --- |
| `Kp` | How hard gravity pulls roll/pitch back | `1.0` (`10` for the first second) |
| `Ki` | Learns leftover roll/pitch gyro bias | `0.02`, capped at ±0.05 rad/s |

## Unlocked: protecting the estimate

- **Accelerometer gating:** gravity is only trustworthy when `|a| ≈ 1 g`. Scale the correction by `1 - |‖a‖ - 1| / 0.15` and skip it below zero.
- **Still-calibration:** at startup, average 1.5 s of gyro readings, but only accept them if the standard deviation stays under 0.3 °/s. Otherwise ask the user to hold still and try again.
- **Bias tracking:** once the board has been still (rate < 2 °/s, `|a|` within 0.04 g of 1 g) for 0.5 s, let each bias drift toward the raw reading with a 4 s time constant. This is the only thing that slows yaw drift without a magnetometer.
- **Absolute start:** build the first quaternion from the averaged accelerometer, so level means level, and set yaw to 0.
- **Recovery:** after 50 failed reads in a row, re-run the register setup once a second until the sensor answers.

## Protocol

Unchanged from Level 06: `roll/pitch/yaw` with a newline, diagnostics starting with `#`. Print every 10th sample for **100 records per second**. Call `Serial.setTxBufferSize(1024)` before `Serial.begin()` so printing never holds up the 1 kHz loop.

## Build hint

Loop: read the FIFO, run the filter once per sample with `dt = 0.001`, print every tenth. Compare with [`07_quaternion.ino`](07_quaternion.ino), then watch the difference in the visualizer's Cube view.
