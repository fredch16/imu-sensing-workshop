# ESP32 + MPU6050 Orientation Workshop

This workshop builds a register-level orientation tracker one idea at a time. An ESP32 reads an MPU6050, estimates roll and pitch with a complementary filter, integrates gyro-only yaw, and sends the result to a browser-based 3D visualizer.

## Hardware and wiring

- Elegoo ESP32 development board (CP2102 USB chip, USB-C) or any ESP32 Dev Module
- MPU6050 breakout board (GY-521)
- Four jumper wires
- A USB-C **data** cable (some cables only charge)

```text
MPU6050    ESP32
VCC   ->   3V3
GND   ->   GND
SDA   ->   GPIO 25
SCL   ->   GPIO 26
```

The sketches use MPU6050 address `0x68`, I2C at 100 kHz, accelerometer range +/-2 g, gyro range +/-250 degrees/second, and serial at 115200 baud. Some breakout boards accept 5 V, but this workshop deliberately uses the ESP32's 3.3 V supply.

## Setup

1. Install [VS Code](https://code.visualstudio.com/), then the **PlatformIO IDE** extension (Extensions panel, search "PlatformIO").
2. Download this repository as a ZIP (**Code → Download ZIP**) and unzip it.
3. In VS Code, **File → Open Folder…** and pick the unzipped folder: the one that contains `platformio.ini`. Wait for PlatformIO to finish loading.
4. Plug in the ESP32 and click **Build** (✓ in the bottom status bar), then **Upload** (→). The first build downloads the ESP32 toolchain, so it needs internet and takes a few minutes.
5. Click **Serial Monitor** (plug icon). You should see `roll/pitch/yaw` lines at 115200 baud.

Build and Upload always use the `final` firmware unless you pick another environment.

### Switching checkpoints

Each checkpoint folder has its own PlatformIO environment with the same name: `00_starter`, `01_raw_accel`, `02_accel_angles`, `03_raw_gyro`, `04_gyro_integration`, `05_complementary_filter`, `06_final_serial`, `07_quaternion` and `final`. Click **env:final** in the bottom status bar, pick the checkpoint, then Build and Upload as usual. Pick `env:final` again to go back.

To work on a level yourself, edit the `.ino` inside that level's folder and upload its environment.

Keep the sensor still and in the intended startup pose during the roughly 1.5-second gyro calibration. That pose becomes zero roll and pitch in the filtered sketches. Axis signs assume the MPU6050 board's printed X/Y/Z axes; reverse a sign in both the matching accelerometer angle and gyro rate if your physical mounting needs a different convention.

## How the workshop works

Build the project one level at a time. Each checkpoint folder contains two things:

- The `.ino` sketch is a working checkpoint you can compare against when you are stuck.
- `API.md` is the documentation unlocked for that level. It gives you the available functions, parameters, return values, and small usage patterns without giving away the complete solution.

Start with the mission in `00_starter/API.md`. Make your own attempt using only the APIs unlocked so far, upload it, and check the success condition. Move on when it works; open the checkpoint sketch only when you need a hint or want to catch up.

## Levels

| Level | Mission | New unlocks |
| --- | --- | --- |
| [`00_starter`](00_starter/API.md) | Wake and configure the sensor | Serial, timing, and I2C writes |
| [`01_raw_accel`](01_raw_accel/API.md) | Read acceleration in g | I2C reads and raw-byte conversion |
| [`02_accel_angles`](02_accel_angles/API.md) | Derive roll/pitch from gravity | `atan2f()`, `sqrtf()`, and `PI` |
| [`03_raw_gyro`](03_raw_gyro/API.md) | Read calibrated angular velocity | Sampling loops and bias calibration |
| [`04_gyro_integration`](04_gyro_integration/API.md) | Integrate rates and observe drift | `micros()` and elapsed-time integration |
| [`05_complementary_filter`](05_complementary_filter/API.md) | Stabilize roll/pitch with gravity | Reference parameters and sensor fusion |
| [`06_final_serial`](06_final_serial/API.md) | Stream data to the visualizer | The serial wire protocol |
| [`07_quaternion`](07_quaternion/API.md) | Quaternion fusion at the sensor's limit | 1 kHz FIFO, quaternions, Mahony filter, bias tracking |
| `final` | Polished reference implementation |

Yaw has no absolute correction: the MPU6050 has no magnetometer, so yaw is integrated from gyro Z and will drift over time. Accelerometer roll/pitch can also be disturbed by strong linear acceleration.

## Visualizer

Open the visualizer at **[URL — placeholder]** in **Chrome or Edge** (other browsers have no Web Serial).

1. Upload `06_final_serial`, `07_quaternion` or `final`.
2. Close the PlatformIO Serial Monitor; only one program can use the serial port at a time.
3. Click **Connect** and pick the ESP32's port (`CP2102`, `CP210x` or `usbserial`).

A start menu lets you pick a view (`1`/`2`/`3`); **Views** or `V` brings it back at any time.

- **Drone**: a quadcopter whose nose points away from you, like the board in your hand. Orange props and cyan lights mark the front, grey props and red lights the back. The props spin up while data is arriving and wind down when it stops. `A` toggles the sensor axes.
- **Cube**: a plain cube with the sensor's X (red), Y (green) and Z (blue) axes drawn as solid arrows, the fixed world frame (X₀ Y₀ Z₀) as dashed lines, and the live rotation matrix R = Rz(yaw)·Ry(pitch)·Rx(roll). Each column of R is one of the cube's axes in world coordinates. Roll, pitch and yaw are right-handed rotations about X, Y and Z.
- **Breadboard**: the workshop build itself: the ESP32 DevKit and GY-521 on a half-size breadboard with the four jumpers, the sensor axes drawn on the MPU6050 (`A` toggles them), and power LEDs that light while data is streaming. Hold your board with the USB end pointing to your right and the jumpers toward you, and it matches the screen.

**Zero** (or `Z`) takes the current pose as level and resets yaw drift. **Demo** animates the model without hardware. Drag to orbit the camera; double-click (or `R`) resets the view.

The receiver accepts exactly three finite numbers separated by `/` and terminated by a newline. Startup, error, partial, and malformed lines never move the model; the latest one is shown in the status bar.

## Troubleshooting

- **Setup/read failed:** recheck power, common ground, SDA/SCL, and that the module uses address `0x68` (AD0 low).
- **Upload or the visualizer cannot open the port:** close the other program using it (Serial Monitor, another browser tab).
- **No serial port appears:** try another USB-C cable (charge-only cables have no data lines). On Windows, install the Silicon Labs CP210x driver if the board shows up without a port.
- **Upload stuck at "Connecting...":** hold the **BOOT** button on the ESP32 until the upload starts.
- **Connect button greyed out:** the browser has no Web Serial; use desktop Chrome or Edge.
- **Angles move backward or around another axis:** check board orientation and adjust the documented axis convention.
- **Yaw slowly changes while still:** this is expected gyro drift, not an absolute compass heading.
