# Wahoo Headwind Controller

ESP32 firmware that controls a **Wahoo Headwind** fan over BLE and exposes control and status through **MQTT** for Home Assistant integration.

> **Why this exists:** ESPHome's BLE client is insufficient for the Headwind. The fan requires a lower-level GATT client flow with **write-with-response** (`ESP_GATT_WRITE_TYPE_RSP`), which this firmware implements directly using ESP-IDF APIs.

---

## Hardware

| Component | Notes |
|---|---|
| ESP32-WROOM-32 | Any `esp32dev`-compatible board |
| Wahoo Headwind fan | BLE, MAC `E0:8C:A0:AA:AC:E0` (configurable) |
| Wi-Fi network | 2.4 GHz, WPA2 |
| MQTT broker | e.g. Mosquitto on Home Assistant OS |

---

## Project structure

```
src/
  main.c       — Full firmware (WiFi, MQTT, BLE, protocol, HA discovery)
  config.h     — All user-configurable settings (edit before flashing)
  CMakeLists.txt
CMakeLists.txt
platformio.ini
specs/
  spec.md      — Original project specification
examples/
  example.ino  — Arduino BLE reference (not used in firmware)
  example2.java — nRF/Embassy BLE reference (not used in firmware)
```

---

## Setup

### 1. Install VS Code + ESP-IDF extension

1. Install [VS Code](https://code.visualstudio.com/)
2. Install the [ESP-IDF extension](https://marketplace.visualstudio.com/items?itemName=espressif.esp-idf-extension)
3. Run **ESP-IDF: Configure ESP-IDF Extension** and install ESP-IDF 5.x

### 2. Configure the firmware

Edit **`src/config.h`** before building:

```c
/* WiFi */
#define CONFIG_WIFI_SSID       "your_wifi_ssid"
#define CONFIG_WIFI_PASSWORD   "your_wifi_password"

/* MQTT broker */
#define CONFIG_MQTT_BROKER_HOST  "192.168.1.100"
#define CONFIG_MQTT_BROKER_PORT  1883
#define CONFIG_MQTT_USERNAME     ""   /* leave empty if no auth */
#define CONFIG_MQTT_PASSWORD     ""
#define CONFIG_MQTT_CLIENT_ID    "esp32-headwind"
#define CONFIG_MQTT_TOPIC_PREFIX "headwind"

/* Wahoo Headwind MAC address — bytes in wire order */
#define HEADWIND_MAC_BYTES  { 0xE0, 0x8C, 0xA0, 0xAA, 0xAC, 0xE0 }
```

### 3. Build and flash

**Via VS Code command palette** (`Ctrl+Shift+P`):

- `ESP-IDF: Build your project`
- `ESP-IDF: Flash your project`
- `ESP-IDF: Monitor your device`

**Or from terminal** (with IDF environment activated):

```bash
idf.py build
idf.py -p COM3 flash monitor   # replace COM3 with your port
```

---

## MQTT topics

### Command topics (subscribe to these from HA)

| Topic | Payload | Action |
|---|---|---|
| `headwind/command/power` | `ON` | Switch to Heart Rate mode |
| `headwind/command/power` | `OFF` | Turn fan off |
| `headwind/command/mode` | `heart_rate` | Heart Rate mode |
| `headwind/command/mode` | `manual` | Manual mode |
| `headwind/command/mode` | `speed` | Speed mode |
| `headwind/command/mode` | `off` | Turn fan off |
| `headwind/command/speed` | `20`–`100` | Set manual speed (switch to manual first) |

### State topics (published by firmware)

| Topic | Values | Notes |
|---|---|---|
| `headwind/state/ble` | `scanning` `connecting` `connected` `disconnected` | BLE connection state |
| `headwind/state/mqtt` | `connected` `disconnected` | Also used as LWT |
| `headwind/state/mode` | `off` `heart_rate` `speed` `manual` `sleep` `unknown` | Current fan mode |
| `headwind/state/speed` | `0`–`100` | Current speed (manual mode) |
| `headwind/state/raw` | e.g. `FD010005` | Raw notification bytes (hex) |
| `headwind/state/last_command` | e.g. `04020000` | Last command sent (hex) |
| `headwind/state/last_result` | `ok` `write_failed` `not_connected` `service_not_found` `char_not_found` `notify_register_failed` | Result of last operation |

---

## Home Assistant integration

### Auto-discovery (recommended)

The firmware publishes **MQTT Discovery** payloads automatically on connect. Home Assistant picks them up immediately with no manual YAML required — just ensure MQTT integration is configured in HA.

Entities created:

| Entity | Type | Notes |
|---|---|---|
| Wahoo Headwind Fan | `fan` | Power + speed percentage |
| Headwind Heart Rate | `switch` | On = heart rate mode, Off = off |
| Headwind Off | `button` | Press to turn fan off |
| Headwind Speed | `number` | 0–100, step 20 |
| Headwind Mode | `sensor` | Current mode string |
| Headwind BLE State | `sensor` | BLE connection state |
| Headwind Raw Notify | `sensor` | Last raw notification hex |

### Manual MQTT YAML (alternative)

If you prefer manual configuration, add to `configuration.yaml`:

```yaml
mqtt:
  fan:
    - name: "Wahoo Headwind"
      command_topic: "headwind/command/power"
      state_topic: "headwind/state/mode"
      state_value_template: >
        {% if value in ['off','unknown'] %}OFF{% else %}ON{% endif %}
      percentage_command_topic: "headwind/command/speed"
      percentage_state_topic: "headwind/state/speed"
      speed_range_min: 20
      speed_range_max: 100
      availability_topic: "headwind/state/mqtt"
      payload_available: connected
      payload_not_available: disconnected

  sensor:
    - name: "Headwind Mode"
      state_topic: "headwind/state/mode"
    - name: "Headwind BLE"
      state_topic: "headwind/state/ble"
```

---

## BLE details

| Parameter | Value |
|---|---|
| Service UUID | `a026ee0c-0a7d-4ab3-97fa-f1500f9feb8b` |
| Characteristic UUID | `a026e038-0a7d-4ab3-97fa-f1500f9feb8b` |
| Write type | `ESP_GATT_WRITE_TYPE_RSP` (write with response) |
| Notification byte 0 | `0xFD` = state update, `0xFE` = ACK |

### Command byte format

| Command | Bytes |
|---|---|
| Off | `04 01 00 00` |
| Heart Rate mode | `04 02 00 00` |
| Speed mode | `04 03 00 00` |
| Manual mode | `04 04 00 00` |
| Set speed `N` | `02 <N> 00 00` |

### Notification byte format

| Byte 0 | Byte 3 | Meaning |
|---|---|---|
| `FD` | `01` | Off |
| `FD` | `02` | Heart Rate |
| `FD` | `03` | Speed |
| `FD` | `04` | Manual (byte 2 = speed) |
| `FD` | `05` | Sleep |
| `FE` | — | ACK (logged, not used for state) |

---

## Connection behavior

- **WiFi:** retries indefinitely with a configurable delay (`CONFIG_WIFI_RECONNECT_DELAY_MS`)
- **MQTT:** auto-reconnects; re-subscribes and re-publishes HA discovery on each connect
- **BLE:** scans for target MAC → connects → discovers service/char → enables notifications via CCCD write → ready; if disconnected at any point, a timer triggers a new scan

---

## Troubleshooting

| Symptom | Check |
|---|---|
| Fan not found | Verify `HEADWIND_MAC_BYTES` in `config.h`. The Headwind may advertise as a random address — the firmware handles both public and random types. |
| Commands ignored | Check `headwind/state/ble` — must be `connected`. Check `headwind/state/last_result`. |
| MQTT not connecting | Verify broker host/port/credentials. Check that broker allows unauthenticated clients if username is empty. |
| Build error: missing component | Ensure ESP-IDF 5.x is active and the `bt` / `mqtt` components are available. |
| Notifications not received | BLE requires CCCD write after `register_for_notify` — this is done automatically. Check serial monitor for `Notifications enabled — BLE READY`. |

---

## License

MIT
