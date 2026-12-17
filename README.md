# wall-verticality-iot-qa
# Closed-Loop Wall Verticality Monitoring (ESP32 + MQTT + Node-RED)

An embedded mechatronics and IoT prototype built on the **ESP32** that estimates wall tilt using an **MPU6050** complementary filter, reads a simulated gap distance (`0.0–100.0 cm`) via a potentiometer, computes a bounded corrective servo angle around `90°`, evaluates `PASS`/`FAIL` against a configurable tolerance (`0.5°–45.0°`), gives local OLED and buzzer alerts, and communicates over **MQTT** with a **Node-RED** dashboard.

## Why This Project Is Useful
- **Automated Verticality & Gap Check:** Combines tilt estimation (`fusedTiltDeg`), gap distance (`distanceCm`), and a clear `PASS`/`FAIL` threshold (`|tilt| <= tolerance`) instead of relying only on raw sensor numbers.
- **Local + Remote Visibility:** Operates locally with a `128x64` SSD1306 OLED display, push-button trigger, and `2000 Hz` buzzer feedback (`1` beep for `PASS`, `3` beeps for `FAIL`) while streaming live telemetry (`wallcheck/data`) and check results (`wallcheck/result`) over MQTT.
- **Non-Blocking Embedded Design:** Uses `millis()` intervals for telemetry (`1000 ms`), Wi-Fi retry spacing (`20000 ms`), and MQTT reconnection (`3000 ms`) alongside `60 ms` software button debouncing.

## Hardware & Pin Mapping

| Component | Pin / Bus / Address | Role in Firmware |
| :--- | :--- | :--- |
| **ESP32** | Microcontroller (`115200` baud Serial) | Edge controller, sensor fusion, check logic, and MQTT client |
| **MPU6050** | `SDA = GPIO21`, `SCL = GPIO22` (`I2C`) | Accelerometer (`±4G`) & gyroscope (`±500°/s`, `21 Hz` filter) for tilt |
| **SSD1306 OLED** | `SDA = GPIO21`, `SCL = GPIO22`, Addr `0x3C` | Displays tolerance, tilt, gap distance, servo angle, sequence, and status |
| **Servo Motor** | `GPIO18` (`50 Hz` PWM, `500–2400 µs`) | Counter-steers around `90°` (`clamp(-tilt, -45°, 45°)`, `0–180°`) on check |
| **Buzzer** | `GPIO25` (`tone()` at `2000 Hz`) | `1` beep (`90 ms` on / `50 ms` off) for `PASS`; `3` beeps (`100 ms` on / `80 ms` off) for `FAIL` |
| **Push Button** | `GPIO27` (`INPUT_PULLUP`, `60 ms` debounce) | Local trigger (`LOW` press) to run `runWallCheck()` |
| **Potentiometer** | `GPIO34` (`12`-bit ADC, `0–4095`) | Maps linearly to `0.0–100.0 cm` simulated gap distance |

## MQTT Topics & Payloads
- **Broker:** `broker.hivemq.com` on port `1883` (`512`-byte MQTT buffer, random client ID `wokwi-wallqa-<1000..9999>`)
- **`wallcheck/data` (Published every `1000 ms`):**
  ```json
  {
    "tilt": 0.00,
    "distance_cm": 0.0,
    "servo": 90,
    "tolerance": 5.0,
    "seq": 1
  }
