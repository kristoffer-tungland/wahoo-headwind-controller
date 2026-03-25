Here’s a handoff spec you can give to an AI coding agent.

---

# Project Spec: ESP32 Wahoo Headwind Controller via MQTT

## Goal

Build a standalone firmware project for an **ESP32-WROOM-32 / esp32dev** board using **ESP-IDF** in **VS Code**, to control a **Wahoo Headwind** fan over BLE and expose control/status through **MQTT** for Home Assistant.

The main reason for this project is that ESPHome BLE client was not sufficient for this device. The Headwind appears to require a lower-level BLE GATT client flow and likely **write with response** behavior.

## Hardware

* ESP32 board: generic **ESP32-WROOM-32**, use board target compatible with `esp32dev`
* Wahoo Headwind BLE fan
* Wi-Fi network available
* MQTT broker available on local network
* Development environment: **VS Code**
* Framework: **ESP-IDF**, not Arduino, not ESPHome

## Development environment requirements

* Use **VS Code**
* Use **ESP-IDF extension for VS Code**
* Target framework: **ESP-IDF 5.x**
* Language: **C++**
* Build system: native ESP-IDF / CMake
* No ESPHome
* No Arduino core

## High-level behavior

The firmware should:

1. Connect to Wi-Fi
2. Connect to MQTT broker
3. Scan for and connect to the Wahoo Headwind by MAC address
4. Discover the Headwind service and characteristic
5. Subscribe to notifications on the Headwind characteristic
6. Accept MQTT commands to:

   * turn fan off
   * set heart rate mode
   * set manual speed
7. Publish MQTT state updates:

   * BLE connection state
   * current Headwind mode/state from notifications
   * command success/failure
   * last raw notification bytes
8. Automatically reconnect to:

   * Wi-Fi
   * MQTT
   * BLE fan

## Known Headwind BLE details

### BLE address

Current known MAC:

* `E0:8C:A0:AA:AC:E0`

This should be configurable.

### Service UUID

* `a026ee0c-0a7d-4ab3-97fa-f1500f9feb8b`

### Characteristic UUID

* `a026e038-0a7d-4ab3-97fa-f1500f9feb8b`

### Characteristic properties

* read
* notify
* write
* write without response

### Command payloads

Use these 4-byte commands:

* Off:

  * `04 01 00 00`
* Heart Rate mode:

  * `04 02 00 00`
* Speed mode:

  * `04 03 00 00`
* Manual mode:

  * `04 04 00 00`
* Set manual speed:

  * `02 <speed> 00 00`

Speed should be integer 0–100, but UI can restrict to 20-step values:

* 20, 40, 60, 80, 100

### Notifications observed

Status notifications are 4 bytes and look like:

* `FD 01 00 05`

The first byte `FD` appears to indicate a state update.
The 4th byte appears to be mode/state:

* `01` = Off
* `02` = Heart Rate
* `03` = Speed
* `04` = Manual
* `05` = Sleep

The implementation should parse and expose these states.

There may also be ACK responses beginning with:

* `FE`

The code should log and parse these if received.

## Important BLE implementation requirements

The AI agent must implement BLE using **ESP-IDF GATT client APIs**, not wrappers.

Use:

* `esp_bt_controller_init`
* `esp_bt_controller_enable`
* `esp_bluedroid_init`
* `esp_bluedroid_enable`
* `esp_ble_gattc_register_callback`
* `esp_ble_gattc_app_register`
* `esp_ble_gap_set_scan_params`
* `esp_ble_gap_start_scanning`
* `esp_ble_gattc_open`
* `esp_ble_gattc_search_service`
* `esp_ble_gattc_get_char_by_uuid`
* `esp_ble_gattc_register_for_notify`
* write CCCD descriptor for notifications
* `esp_ble_gattc_write_char`

### Critical requirement

When sending commands, use:

* **`ESP_GATT_WRITE_TYPE_RSP`**

This is the main reason this project exists.

The code should not rely on write-without-response unless explicitly testing fallback behavior.

## MQTT requirements

Use MQTT as the integration layer to Home Assistant.

### Configurable MQTT settings

* broker host
* port
* username
* password
* topic prefix
* client id

### Suggested MQTT topic structure

Assume topic prefix:

* `headwind`

Use topics like:

#### Command topics

* `headwind/command/power`
* `headwind/command/mode`
* `headwind/command/speed`

Accepted payloads:

* `headwind/command/power`

  * `ON`
  * `OFF`
* `headwind/command/mode`

  * `heart_rate`
  * `manual`
  * `off`
* `headwind/command/speed`

  * integer string, e.g. `20`, `40`, `60`, `80`, `100`

#### State topics

* `headwind/state/ble`
* `headwind/state/mqtt`
* `headwind/state/mode`
* `headwind/state/speed`
* `headwind/state/raw`
* `headwind/state/last_command`
* `headwind/state/last_result`

Suggested payloads:

* `headwind/state/ble`

  * `disconnected`
  * `scanning`
  * `connecting`
  * `connected`
* `headwind/state/mqtt`

  * `connected`
  * `disconnected`
* `headwind/state/mode`

  * `off`
  * `heart_rate`
  * `speed`
  * `manual`
  * `sleep`
  * `unknown`
* `headwind/state/speed`

  * numeric string
* `headwind/state/raw`

  * hex string like `FD010005`
* `headwind/state/last_command`

  * e.g. `04020000`
* `headwind/state/last_result`

  * `ok`
  * `write_failed`
  * `not_connected`
  * `service_not_found`
  * `char_not_found`
  * `notify_register_failed`

### MQTT discovery for Home Assistant

Implement Home Assistant MQTT Discovery so the device appears automatically.

At minimum create:

1. Button or switch for Heart Rate mode
2. Button for Off
3. Number entity for Manual Speed
4. Sensor for BLE state
5. Sensor for current mode
6. Sensor for raw notification bytes

Optional:

* a Home Assistant `fan` entity via MQTT if practical
* otherwise separate entities are acceptable

## Connection behavior

### Wi-Fi

* Retry until connected
* Publish MQTT availability once connected

### MQTT

* Auto reconnect
* Resubscribe to command topics after reconnect

### BLE

* Scan for target MAC
* Connect to device
* Discover service
* Discover characteristic
* Register for notifications
* Write CCCD to enable notifications
* If BLE disconnects, restart scan/connect automatically

## Internal software design

Recommended modules:

* `wifi_manager`
* `mqtt_manager`
* `headwind_ble_client`
* `headwind_protocol`
* `app_controller`
* `config`

### headwind_protocol responsibilities

* build command byte arrays
* parse notify payloads
* parse ACK payloads
* map mode codes to strings

### headwind_ble_client responsibilities

* BLE lifecycle
* GATT callbacks
* service/characteristic discovery
* notification registration
* command sending
* expose callbacks/events to app layer

### mqtt_manager responsibilities

* connect/reconnect
* receive command topics
* publish state topics
* publish Home Assistant discovery

## Configuration requirements

Provide a simple config mechanism.

Preferred:

* `sdkconfig.defaults` for IDF settings
* `main/config.h` or `main/app_config.h` for constants
* optionally Kconfig-based settings if convenient

Configurable values:

* Wi-Fi SSID/password
* MQTT broker settings
* MQTT topic prefix
* Headwind MAC address
* BLE scan timeout
* reconnect delays
* log level

## Logging requirements

Use ESP-IDF logging.

Log:

* Wi-Fi connect/disconnect
* MQTT connect/disconnect
* BLE scan results for target device
* GATT connection state
* service discovery results
* characteristic discovery results
* notify registration result
* every command sent as hex
* every notification received as hex
* write result status codes
* parsed mode updates

## Minimum acceptance criteria

The project is acceptable when all of these work:

1. Builds successfully in VS Code using ESP-IDF
2. ESP32 connects to Wi-Fi
3. ESP32 connects to MQTT
4. ESP32 connects to Headwind over BLE
5. Service and characteristic are discovered correctly
6. Notifications are received and parsed
7. MQTT command `headwind/command/mode = heart_rate` sets Headwind to Heart Rate mode
8. MQTT command `headwind/command/power = OFF` turns fan off
9. MQTT command `headwind/command/speed = 40` puts fan in manual mode and sets speed 40
10. Current mode is published back to MQTT
11. BLE reconnect works after power cycling the fan

## Nice-to-have features

* Publish RSSI of Headwind device
* Debounce repeated MQTT commands
* Queue commands until BLE ready
* Track last requested mode and republish after reconnect
* Optional watchdog/recovery if BLE gets stuck
* OTA update support later, but not required now
* Small web status page is optional, not required

## Known implementation cautions

* The Headwind may advertise as a random address type
* The characteristic must be written using **write with response**
* Notifications must be enabled by writing the CCCD descriptor, not only calling register-for-notify
* Do not assume service start handle equals characteristic handle
* Proper characteristic discovery is required
* Avoid mixing ESPHome BLE components or wrappers
* BLE + Wi-Fi coexistence on ESP32 can be finicky; reconnection logic should be robust

## Deliverables expected from the AI agent

1. Complete ESP-IDF project structure
2. `CMakeLists.txt` and `idf_component.yml` if useful
3. Source files for BLE, MQTT, protocol parsing, and main app
4. Config header(s)
5. README with:

   * VS Code setup
   * build/flash steps
   * MQTT topics
   * Home Assistant integration notes
6. Example Home Assistant MQTT config or discovery payloads
7. Clear notes about where to edit Wi-Fi, MQTT, and MAC settings

## Suggested first implementation milestone

Phase 1:

* Wi-Fi
* MQTT
* BLE connect
* Service/char discovery
* manual test command hardcoded on boot

Phase 2:

* MQTT command handling
* state publish
* notification parsing

Phase 3:

* Home Assistant discovery
* reconnect hardening
* code cleanup

## Example user flow

1. Flash firmware from VS Code
2. Device boots and joins Wi-Fi
3. Device connects to MQTT
4. Device scans and connects to Headwind
5. User publishes:

   * `headwind/command/mode = heart_rate`
6. Fan enters Heart Rate mode
7. Device publishes:

   * `headwind/state/mode = heart_rate`