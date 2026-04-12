#pragma once

/* ============================================================
 * config.h — Non-secret firmware defaults
 *
 * WiFi credentials, MQTT settings and the Headwind MAC address
 * are configured at runtime via the captive portal web UI and
 * stored in NVS.  Only timing constants and similar non-secret
 * values live here.
 * ============================================================ */

/* --- Reconnect delays --- */
#define CONFIG_WIFI_RECONNECT_DELAY_MS  3000
#define CONFIG_MQTT_RECONNECT_DELAY_MS  3000

/* --- BLE --- */
#define CONFIG_BLE_SCAN_TIMEOUT_SECONDS 30
#define CONFIG_BLE_RECONNECT_DELAY_MS   5000

/* --- Logging --- */
#define CONFIG_LOG_LEVEL                ESP_LOG_INFO

/* --- Factory reset: hold BOOT button (GPIO 0) for this long at startup --- */
#define CONFIG_FACTORY_RESET_HOLD_MS    3000
