/* ============================================================
 * app_config.c — Runtime configuration stored in NVS
 * ============================================================ */

#include "app_config.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <string.h>

#define NVS_NAMESPACE "headwind_cfg"

esp_err_t app_config_load(app_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    size_t len;

    len = sizeof(cfg->wifi_ssid);
    err = nvs_get_str(h, "wifi_ssid", cfg->wifi_ssid, &len);
    if (err != ESP_OK) goto done;

    len = sizeof(cfg->wifi_password);
    nvs_get_str(h, "wifi_pass", cfg->wifi_password, &len);

    len = sizeof(cfg->mqtt_host);
    nvs_get_str(h, "mqtt_host", cfg->mqtt_host, &len);

    int32_t port = 1883;
    nvs_get_i32(h, "mqtt_port", &port);
    cfg->mqtt_port = (int)port;

    len = sizeof(cfg->mqtt_user);
    nvs_get_str(h, "mqtt_user", cfg->mqtt_user, &len);

    len = sizeof(cfg->mqtt_pass);
    nvs_get_str(h, "mqtt_pass", cfg->mqtt_pass, &len);

    len = sizeof(cfg->mqtt_client_id);
    nvs_get_str(h, "mqtt_client_id", cfg->mqtt_client_id, &len);

    len = sizeof(cfg->mqtt_topic_prefix);
    nvs_get_str(h, "mqtt_prefix", cfg->mqtt_topic_prefix, &len);

    len = sizeof(cfg->headwind_mac);
    nvs_get_blob(h, "ble_mac", cfg->headwind_mac, &len);

done:
    nvs_close(h);
    return err;
}

esp_err_t app_config_save(const app_config_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    nvs_set_str(h, "wifi_ssid",     cfg->wifi_ssid);
    nvs_set_str(h, "wifi_pass",     cfg->wifi_password);
    nvs_set_str(h, "mqtt_host",     cfg->mqtt_host);
    nvs_set_i32(h, "mqtt_port",     (int32_t)cfg->mqtt_port);
    nvs_set_str(h, "mqtt_user",     cfg->mqtt_user);
    nvs_set_str(h, "mqtt_pass",     cfg->mqtt_pass);
    nvs_set_str(h, "mqtt_client_id", cfg->mqtt_client_id);
    nvs_set_str(h, "mqtt_prefix",   cfg->mqtt_topic_prefix);
    nvs_set_blob(h, "ble_mac",      cfg->headwind_mac, sizeof(cfg->headwind_mac));

    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_erase(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

bool app_config_is_set(const app_config_t *cfg)
{
    return (cfg->wifi_ssid[0] != '\0');
}
