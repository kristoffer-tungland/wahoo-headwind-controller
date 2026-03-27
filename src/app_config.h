#pragma once

/* ============================================================
 * app_config.h — Runtime configuration stored in NVS
 *
 * WiFi credentials, MQTT settings, and Headwind MAC address
 * are loaded from NVS on startup and configured via the
 * captive portal web UI on first boot (or after a factory reset).
 * ============================================================ */

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define APP_CFG_WIFI_SSID_LEN      64
#define APP_CFG_WIFI_PASS_LEN      64
#define APP_CFG_MQTT_HOST_LEN      64
#define APP_CFG_MQTT_USER_LEN      64
#define APP_CFG_MQTT_PASS_LEN      64
#define APP_CFG_MQTT_CLIENT_ID_LEN 32
#define APP_CFG_MQTT_PREFIX_LEN    32

typedef struct {
    char    wifi_ssid[APP_CFG_WIFI_SSID_LEN];
    char    wifi_password[APP_CFG_WIFI_PASS_LEN];
    char    mqtt_host[APP_CFG_MQTT_HOST_LEN];
    int     mqtt_port;
    char    mqtt_user[APP_CFG_MQTT_USER_LEN];
    char    mqtt_pass[APP_CFG_MQTT_PASS_LEN];
    char    mqtt_client_id[APP_CFG_MQTT_CLIENT_ID_LEN];
    char    mqtt_topic_prefix[APP_CFG_MQTT_PREFIX_LEN];
    uint8_t headwind_mac[6];
} app_config_t;

/**
 * Load configuration from NVS.
 * Returns ESP_OK on success, ESP_ERR_NVS_NOT_FOUND if not yet configured.
 */
esp_err_t app_config_load(app_config_t *cfg);

/**
 * Save configuration to NVS.
 */
esp_err_t app_config_save(const app_config_t *cfg);

/**
 * Erase all stored configuration from NVS (triggers reconfiguration on reboot).
 */
esp_err_t app_config_erase(void);

/**
 * Returns true if a valid configuration has been stored (WiFi SSID non-empty).
 */
bool app_config_is_set(const app_config_t *cfg);
