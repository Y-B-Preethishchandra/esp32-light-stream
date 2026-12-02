# ESP32 Light Sensor Stream

An Arduino/PlatformIO project for an ESP32 development board and a digital-output (DO) light sensor module. It samples the sensor, streams state changes to browsers on the same Wi-Fi network with Server-Sent Events, provides a JSON endpoint, and also exposes the state over BLE notifications.

The sensor is digital, so this reports the module's threshold result (light detected / not detected), not a lux measurement. Adjust the threshold using the sensor module's potentiometer, if present.

## Hardware and wiring

- ESP32 development board (PlatformIO `esp32dev`)
- Digital light sensor module with a `DO` output
- Connect sensor `VCC` and `GND` according to its specifications, and connect `DO` to ESP32 GPIO 27.
- Ensure `DO` never exceeds 3.3 V. If the sensor has an open-collector output, provide a suitable pull-up.

The sensor pin and active logic level are configurable in `include/config.h`.

## Configure and upload

1. Install [PlatformIO Core](https://platformio.org/install/cli) or the PlatformIO IDE extension.
2. Copy `include/config.example.h` to `include/config.h`.
3. Set `WIFI_SSID` and `WIFI_PASSWORD`. Change `LIGHT_SENSOR_PIN` or `LIGHT_DETECTED_LEVEL` if your wiring or sensor logic differs.
4. From this directory, build and upload:

   ```sh
   pio run
   pio run --target upload
   pio device monitor
   ```

`config.h` is ignored by Git so Wi-Fi credentials are not committed.

The firmware uses size-oriented compiler settings and disables unused BLE central/scan roles and NimBLE logs to fit the default ESP32 app partition. BLE peripheral advertising and notifications remain enabled.

## Access the live data

After startup, find the ESP32's IP address in the serial monitor (115200 baud) or your router's DHCP client list. The board and viewing device must be on the same local network.

- `http://<esp32-ip>/` — live dashboard; it reconnects automatically and updates on sensor transitions.
- `http://<esp32-ip>/api/state` — current state as JSON, e.g. `{"lightDetected":true,"rawLevel":0,"sampledAtMs":12345}`.
- `http://<esp32-ip>/events` — Server-Sent Events stream. Listen for events named `sensor`.

The BLE device advertises as `ESP32-Light-Sensor`. It exposes a readable/notifiable characteristic under service UUID `f4e3b2a1-6d5c-4b3a-9f8e-7d6c5b4a3210`; the characteristic UUID is `a1b2c3d4-e5f6-4789-abcd-0123456789ab`. To fit BLE's default 20-byte notification payload, its compact JSON value is `{"l":1,"r":0}`: `l` is `lightDetected` and `r` is the raw sensor level (each `0` or `1`). The HTTP endpoint and SSE stream continue to use the full JSON state.
