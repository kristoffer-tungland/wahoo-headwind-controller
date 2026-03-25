#pragma once

/* ============================================================
 * Wahoo Headwind Controller - Configuration
 *
 * Edit the values in this file before flashing.
 * ============================================================ */

/* --- WiFi --- */
#define CONFIG_WIFI_SSID                "your_wifi_ssid"
#define CONFIG_WIFI_PASSWORD            "your_wifi_password"
#define CONFIG_WIFI_RECONNECT_DELAY_MS  3000

/* --- MQTT Broker --- */
#define CONFIG_MQTT_BROKER_HOST         "192.168.1.100"
#define CONFIG_MQTT_BROKER_PORT         1883
#define CONFIG_MQTT_USERNAME            ""
#define CONFIG_MQTT_PASSWORD            ""
#define CONFIG_MQTT_CLIENT_ID           "esp32-headwind"
#define CONFIG_MQTT_TOPIC_PREFIX        "headwind"
#define CONFIG_MQTT_RECONNECT_DELAY_MS  3000

/* --- BLE / Headwind ---
 * MAC bytes in wire order (most-significant byte first).
 * Default: E0:8C:A0:AA:AC:E0
 */
#define HEADWIND_MAC_BYTES              { 0xE0, 0x8C, 0xA0, 0xAA, 0xAC, 0xE0 }
#define CONFIG_BLE_SCAN_TIMEOUT_SECONDS 30
#define CONFIG_BLE_RECONNECT_DELAY_MS   5000

/* --- Logging --- */
#define CONFIG_LOG_LEVEL                ESP_LOG_INFO
