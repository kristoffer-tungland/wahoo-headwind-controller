/* ============================================================
 * Wahoo Headwind Controller — ESP32 Firmware
 *
 * Controls a Wahoo Headwind fan over BLE (GATT write-with-response)
 * and exposes control / status through MQTT for Home Assistant.
 *
 * Framework : ESP-IDF 5.x
 * Board     : ESP32-WROOM-32 (esp32dev / upesy_wroom)
 *
 * On first boot (or after a factory reset) the device starts a
 * WiFi soft-AP "Headwind-Setup".  Connect to that network and open
 * http://192.168.4.1/ to configure WiFi, MQTT and the fan MAC
 * address.  Settings are stored in NVS and survive reboots.
 *
 * Factory reset: hold the BOOT button (GPIO 0) for
 * CONFIG_FACTORY_RESET_HOLD_MS milliseconds at power-on.
 * ============================================================ */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"

#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "driver/gpio.h"

#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "mqtt_client.h"

#include "config.h"
#include "app_config.h"
#include "captive_portal.h"

/* ============================================================
 * Runtime configuration (loaded from NVS in app_main)
 * ============================================================ */
static app_config_t g_cfg;

/* ============================================================
 * Log tags
 * ============================================================ */
static const char *TAG      = "HEADWIND";
static const char *TAG_WIFI = "HEADWIND_WIFI";
static const char *TAG_MQTT = "HEADWIND_MQTT";
static const char *TAG_BLE  = "HEADWIND_BLE";

/* ============================================================
 * BLE UUIDs — 128-bit, stored little-endian as required by ESP-IDF
 *
 * Service  : a026ee0c-0a7d-4ab3-97fa-f1500f9feb8b
 * Char     : a026e038-0a7d-4ab3-97fa-f1500f9feb8b
 * ============================================================ */
static const uint8_t HEADWIND_SVC_UUID[16] = {
    0x8b, 0xeb, 0x9f, 0x0f, 0x50, 0xf1, 0xfa, 0x97,
    0xb3, 0x4a, 0x7d, 0x0a, 0x0c, 0xee, 0x26, 0xa0
};
static const uint8_t HEADWIND_CHAR_UUID[16] = {
    0x8b, 0xeb, 0x9f, 0x0f, 0x50, 0xf1, 0xfa, 0x97,
    0xb3, 0x4a, 0x7d, 0x0a, 0x38, 0xe0, 0x26, 0xa0
};

/* ============================================================
 * Types
 * ============================================================ */
typedef enum {
    BLE_STATE_IDLE        = 0,
    BLE_STATE_SCANNING    = 1,
    BLE_STATE_CONNECTING  = 2,
    BLE_STATE_CONNECTED   = 3,  /* service/char discovery in progress */
    BLE_STATE_READY       = 4,  /* notifications enabled, commands OK */
    BLE_STATE_DISCONNECTED= 5,
} ble_state_t;

typedef enum {
    MODE_UNKNOWN = 0,
    MODE_OFF     = 1,
    MODE_HR      = 2,
    MODE_SPEED   = 3,
    MODE_MANUAL  = 4,
    MODE_SLEEP   = 5,
} headwind_mode_t;

/* ============================================================
 * Global state
 * ============================================================ */

/* WiFi */
static EventGroupHandle_t s_wifi_eg;
#define WIFI_CONNECTED_BIT BIT0

/* MQTT */
static esp_mqtt_client_handle_t s_mqtt_client = NULL;
static volatile bool s_mqtt_connected = false;
static char *s_mqtt_uri = NULL;

/* BLE */
static volatile ble_state_t s_ble_state = BLE_STATE_IDLE;
static esp_gatt_if_t s_gattc_if = ESP_GATT_IF_NONE;
static uint16_t s_conn_id        = 0xFFFF;
static uint16_t s_char_handle    = 0;
static uint16_t s_svc_start      = 0;
static uint16_t s_svc_end        = 0;
static bool s_svc_found          = false;
static esp_bd_addr_t s_target_bda;
static esp_ble_addr_type_t s_target_addr_type = BLE_ADDR_TYPE_PUBLIC;

static TimerHandle_t s_ble_reconnect_timer = NULL;

/* App */
static headwind_mode_t s_current_mode  = MODE_UNKNOWN;
static uint8_t         s_current_speed = 0;

static uint8_t s_headwind_mac[6];

static esp_ble_scan_params_t s_scan_params = {
    .scan_type          = BLE_SCAN_TYPE_ACTIVE,
    .own_addr_type      = BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_interval      = 0x50,
    .scan_window        = 0x30,
    .scan_duplicate     = BLE_SCAN_DUPLICATE_DISABLE,
};

/* ============================================================
 * Forward declarations
 * ============================================================ */
static void ble_start_scan(void);
static void mqtt_pub(const char *suffix, const char *payload, int retain);
static void pub_ble_state(const char *s);
static void pub_mode(headwind_mode_t mode, uint8_t speed);
static const char *mode_str(headwind_mode_t m);

/* ============================================================
 * Protocol helpers — build 4-byte command payloads
 * ============================================================ */
static void cmd_off(uint8_t b[4])              { b[0]=0x04; b[1]=0x01; b[2]=0x00; b[3]=0x00; }
static void cmd_hr(uint8_t b[4])               { b[0]=0x04; b[1]=0x02; b[2]=0x00; b[3]=0x00; }
static void cmd_speed_mode(uint8_t b[4])       { b[0]=0x04; b[1]=0x03; b[2]=0x00; b[3]=0x00; }
static void cmd_manual(uint8_t b[4])           { b[0]=0x04; b[1]=0x04; b[2]=0x00; b[3]=0x00; }
static void cmd_set_speed(uint8_t b[4], uint8_t spd) { b[0]=0x02; b[1]=spd; b[2]=0x00; b[3]=0x00; }

/* ============================================================
 * Protocol helpers — parse incoming notifications
 * ============================================================ */
static headwind_mode_t parse_notify(const uint8_t *d, uint16_t len)
{
    if (len < 4) return MODE_UNKNOWN;

    if (d[0] == 0xFD) {
        /* periodic state update */
        switch (d[3]) {
            case 0x01: return MODE_OFF;
            case 0x02: return MODE_HR;
            case 0x03: return MODE_SPEED;
            case 0x04: s_current_speed = d[2]; return MODE_MANUAL;
            case 0x05: return MODE_SLEEP;
            default:   return MODE_UNKNOWN;
        }
    }
    if (d[0] == 0xFE) {
        /* ACK — log only, don't update mode */
        ESP_LOGI(TAG_BLE, "ACK: %02X %02X %02X %02X", d[0], d[1], d[2], d[3]);
    }
    return MODE_UNKNOWN;
}

static const char *mode_str(headwind_mode_t m)
{
    switch (m) {
        case MODE_OFF:    return "off";
        case MODE_HR:     return "heart_rate";
        case MODE_SPEED:  return "speed";
        case MODE_MANUAL: return "manual";
        case MODE_SLEEP:  return "sleep";
        default:          return "unknown";
    }
}

/* ============================================================
 * BLE — send a command
 * ============================================================ */
static void ble_send_cmd(const uint8_t cmd[4])
{
    if (s_ble_state != BLE_STATE_READY || s_char_handle == 0) {
        ESP_LOGW(TAG_BLE, "BLE not ready — dropping command");
        mqtt_pub("state/last_result", "not_connected", 1);
        return;
    }

    char hex[10];
    snprintf(hex, sizeof(hex), "%02X%02X%02X%02X", cmd[0], cmd[1], cmd[2], cmd[3]);
    ESP_LOGI(TAG_BLE, "Sending: %s", hex);
    mqtt_pub("state/last_command", hex, 1);

    esp_err_t err = esp_ble_gattc_write_char(
        s_gattc_if, s_conn_id, s_char_handle,
        4, (uint8_t *)cmd,
        ESP_GATT_WRITE_TYPE_RSP,   /* write WITH response — critical requirement */
        ESP_GATT_AUTH_REQ_NONE);

    if (err != ESP_OK) {
        ESP_LOGE(TAG_BLE, "write_char failed: %s", esp_err_to_name(err));
        mqtt_pub("state/last_result", "write_failed", 1);
    }
}

/* ============================================================
 * MQTT helpers
 * ============================================================ */
static void mqtt_pub(const char *suffix, const char *payload, int retain)
{
    if (!s_mqtt_connected || s_mqtt_client == NULL) return;
    char topic[128];
    snprintf(topic, sizeof(topic), "%s/%s", g_cfg.mqtt_topic_prefix, suffix);
    esp_mqtt_client_publish(s_mqtt_client, topic, payload, 0, 1, retain);
}

static void pub_ble_state(const char *s)
{
    ESP_LOGI(TAG_BLE, "BLE state → %s", s);
    mqtt_pub("state/ble", s, 1);
}

static void pub_mode(headwind_mode_t mode, uint8_t speed)
{
    const char *ms = mode_str(mode);
    ESP_LOGI(TAG, "Mode → %s", ms);
    mqtt_pub("state/mode", ms, 1);
    if (mode == MODE_MANUAL) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%d", speed);
        mqtt_pub("state/speed", buf, 1);
    }
}

/* ============================================================
 * MQTT — Home Assistant discovery payloads
 * ============================================================ */
static void publish_ha_discovery(void)
{
    const char *pfx = g_cfg.mqtt_topic_prefix;

    /* Shared device object */
    const char *dev =
        "\"device\":{"
        "\"identifiers\":[\"esp32_headwind\"],"
        "\"name\":\"Wahoo Headwind\","
        "\"model\":\"Headwind\","
        "\"manufacturer\":\"Wahoo\"}";

    char avail[256];
    snprintf(avail, sizeof(avail),
        "\"availability_topic\":\"%s/state/mqtt\","
        "\"payload_available\":\"connected\","
        "\"payload_not_available\":\"disconnected\"",
        pfx);

    #define MQTT_PUBLISH_JSON(topic, fmt, ...) do { \
        int _n = snprintf(NULL, 0, fmt, __VA_ARGS__); \
        if (_n < 0) { \
            ESP_LOGE(TAG_MQTT, "snprintf size calc failed for %s", topic); \
            break; \
        } \
        char *_payload = malloc((size_t)_n + 1); \
        if (_payload == NULL) { \
            ESP_LOGE(TAG_MQTT, "OOM building HA payload for %s", topic); \
            break; \
        } \
        snprintf(_payload, (size_t)_n + 1, fmt, __VA_ARGS__); \
        esp_mqtt_client_publish(s_mqtt_client, topic, _payload, 0, 1, 1); \
        free(_payload); \
    } while (0)

    /* BLE state sensor */
    MQTT_PUBLISH_JSON("homeassistant/sensor/headwind_ble/config",
        "{\"name\":\"Headwind BLE State\","
        "\"unique_id\":\"headwind_ble_state\","
        "\"state_topic\":\"%s/state/ble\","
        "%s,%s}", pfx, avail, dev);

    /* Raw notification sensor (diagnostic) */
    MQTT_PUBLISH_JSON("homeassistant/sensor/headwind_raw/config",
        "{\"name\":\"Headwind Raw Notify\","
        "\"unique_id\":\"headwind_raw\","
        "\"state_topic\":\"%s/state/raw\","
        "%s,%s}", pfx, avail, dev);

    /* Remove previously published entities that are no longer needed */
    esp_mqtt_client_publish(s_mqtt_client,
        "homeassistant/sensor/headwind_mode/config",      "", 0, 1, 1);
    esp_mqtt_client_publish(s_mqtt_client,
        "homeassistant/switch/headwind_heartrate/config", "", 0, 1, 1);
    esp_mqtt_client_publish(s_mqtt_client,
        "homeassistant/button/headwind_off/config",       "", 0, 1, 1);
    esp_mqtt_client_publish(s_mqtt_client,
        "homeassistant/number/headwind_speed/config",     "", 0, 1, 1);

    /* Fan entity — on/off, preset modes (heart_rate/speed/manual), manual speed */
    MQTT_PUBLISH_JSON("homeassistant/fan/headwind/config",
        "{\"name\":\"Headwind Fan\","
        "\"unique_id\":\"headwind_fan\","
        "\"command_topic\":\"%s/command/power\","
        "\"payload_on\":\"ON\","
        "\"payload_off\":\"OFF\","
        "\"state_topic\":\"%s/state/mode\","
        "\"state_value_template\":\"{%% if value in ['off','unknown','sleep'] %%}OFF{%% else %%}ON{%% endif %%}\","
        "\"preset_modes\":[\"heart_rate\",\"speed\",\"manual\"],"
        "\"preset_mode_command_topic\":\"%s/command/mode\","
        "\"preset_mode_state_topic\":\"%s/state/mode\","
        "\"preset_mode_value_template\":\"{%% if value in ['heart_rate','speed','manual'] %%}{{ value }}{%% endif %%}\","
        "\"percentage_command_topic\":\"%s/command/speed\","
        "\"percentage_state_topic\":\"%s/state/speed\","
        "\"speed_range_min\":20,\"speed_range_max\":100,"
        "%s,%s}",
        pfx, pfx, pfx, pfx, pfx, pfx, avail, dev);

    #undef MQTT_PUBLISH_JSON

    ESP_LOGI(TAG_MQTT, "HA discovery published");
}

/* ============================================================
 * MQTT — command handler
 * ============================================================ */
static void handle_mqtt_cmd(const char *topic, const char *pay)
{
    ESP_LOGI(TAG_MQTT, "CMD: %s = %s", topic, pay);
    uint8_t cmd[4];

    if (strstr(topic, "command/power")) {
        if (strcmp(pay, "OFF") == 0 || strcmp(pay, "off") == 0) {
            cmd_off(cmd);  ble_send_cmd(cmd);
        } else if (strcmp(pay, "ON") == 0 || strcmp(pay, "on") == 0) {
            cmd_hr(cmd);   ble_send_cmd(cmd);
        }
    } else if (strstr(topic, "command/mode")) {
        if (strcmp(pay, "heart_rate") == 0) {
            cmd_hr(cmd);         ble_send_cmd(cmd);
        } else if (strcmp(pay, "manual") == 0) {
            cmd_manual(cmd);     ble_send_cmd(cmd);
        } else if (strcmp(pay, "speed") == 0) {
            cmd_speed_mode(cmd); ble_send_cmd(cmd);
        } else if (strcmp(pay, "off") == 0 || strcmp(pay, "OFF") == 0) {
            cmd_off(cmd);        ble_send_cmd(cmd);
        }
    } else if (strstr(topic, "command/speed")) {
        int spd = atoi(pay);
        if (spd >= 0 && spd <= 100) {
            /* Switch to manual mode first, then set speed */
            cmd_manual(cmd); ble_send_cmd(cmd);
            vTaskDelay(pdMS_TO_TICKS(300));
            cmd_set_speed(cmd, (uint8_t)spd); ble_send_cmd(cmd);
        }
    }
}

/* ============================================================
 * MQTT — event handler
 * ============================================================ */
static void mqtt_event_handler(void *arg, esp_event_base_t base,
                                int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {

        case MQTT_EVENT_CONNECTED: {
            ESP_LOGI(TAG_MQTT, "Connected to broker");
            s_mqtt_connected = true;

            char state_topic[128];
            snprintf(state_topic, sizeof(state_topic),
                     "%s/state/mqtt", g_cfg.mqtt_topic_prefix);
            esp_mqtt_client_publish(s_mqtt_client,
                state_topic, "connected", 0, 1, 1);

            char sub[128];
            snprintf(sub, sizeof(sub), "%s/command/#", g_cfg.mqtt_topic_prefix);
            esp_mqtt_client_subscribe(s_mqtt_client, sub, 1);
            ESP_LOGI(TAG_MQTT, "Subscribed to %s", sub);

            publish_ha_discovery();

            /* Re-publish current BLE state */
            const char *bs =
                s_ble_state == BLE_STATE_READY       ? "connected"    :
                s_ble_state == BLE_STATE_SCANNING    ? "scanning"     :
                s_ble_state == BLE_STATE_CONNECTING  ? "connecting"   :
                s_ble_state == BLE_STATE_CONNECTED   ? "connecting"   : "disconnected";
            pub_ble_state(bs);
            break;
        }

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG_MQTT, "Disconnected from broker");
            s_mqtt_connected = false;
            break;

        case MQTT_EVENT_DATA: {
            if (!ev->topic || !ev->data || ev->topic_len == 0) break;
            char topic[128] = {0};
            char pay[64]    = {0};
            int tl = ev->topic_len < 127 ? ev->topic_len : 127;
            int dl = ev->data_len  < 63  ? ev->data_len  : 63;
            memcpy(topic, ev->topic, tl);
            memcpy(pay,   ev->data,  dl);
            handle_mqtt_cmd(topic, pay);
            break;
        }

        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG_MQTT, "MQTT error event");
            break;

        default:
            break;
    }
}

/* ============================================================
 * MQTT — init
 * ============================================================ */
static void mqtt_init(void)
{
    free(s_mqtt_uri);
    s_mqtt_uri = NULL;

    if (strlen(g_cfg.mqtt_user) > 0) {
        int n = snprintf(NULL, 0, "mqtt://%s:%s@%s:%d",
            g_cfg.mqtt_user, g_cfg.mqtt_pass, g_cfg.mqtt_host, g_cfg.mqtt_port);
        if (n < 0) {
            ESP_LOGE(TAG_MQTT, "Failed to build MQTT URI");
            return;
        }
        s_mqtt_uri = malloc((size_t)n + 1);
        if (s_mqtt_uri == NULL) {
            ESP_LOGE(TAG_MQTT, "OOM building MQTT URI");
            return;
        }
        snprintf(s_mqtt_uri, (size_t)n + 1, "mqtt://%s:%s@%s:%d",
            g_cfg.mqtt_user, g_cfg.mqtt_pass, g_cfg.mqtt_host, g_cfg.mqtt_port);
    } else {
        int n = snprintf(NULL, 0, "mqtt://%s:%d", g_cfg.mqtt_host, g_cfg.mqtt_port);
        if (n < 0) {
            ESP_LOGE(TAG_MQTT, "Failed to build MQTT URI");
            return;
        }
        s_mqtt_uri = malloc((size_t)n + 1);
        if (s_mqtt_uri == NULL) {
            ESP_LOGE(TAG_MQTT, "OOM building MQTT URI");
            return;
        }
        snprintf(s_mqtt_uri, (size_t)n + 1, "mqtt://%s:%d",
            g_cfg.mqtt_host, g_cfg.mqtt_port);
    }

    /* Build LWT topic from runtime prefix */
    char lwt_topic[128];
    snprintf(lwt_topic, sizeof(lwt_topic), "%s/state/mqtt",
             g_cfg.mqtt_topic_prefix);

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri       = s_mqtt_uri,
        .credentials.client_id    = g_cfg.mqtt_client_id,
        .session.last_will = {
            .topic  = lwt_topic,
            .msg    = "disconnected",
            .qos    = 1,
            .retain = 1,
        },
    };

    s_mqtt_client = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);
    ESP_LOGI(TAG_MQTT, "MQTT client started → %s", s_mqtt_uri);
}

/* ============================================================
 * WiFi — event handler
 * ============================================================ */
static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t event_id, void *event_data)
{
    if (base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            ESP_LOGI(TAG_WIFI, "Connecting to SSID: %s", g_cfg.wifi_ssid);
            esp_wifi_connect();
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            ESP_LOGW(TAG_WIFI, "WiFi lost, reconnecting...");
            xEventGroupClearBits(s_wifi_eg, WIFI_CONNECTED_BIT);
            vTaskDelay(pdMS_TO_TICKS(CONFIG_WIFI_RECONNECT_DELAY_MS));
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG_WIFI, "IP: " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

/* ============================================================
 * WiFi — init (blocks until connected)
 * ============================================================ */
static void wifi_init(void)
{
    s_wifi_eg = xEventGroupCreate();

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        wifi_event_handler, NULL, NULL);

    wifi_config_t wcfg;
    memset(&wcfg, 0, sizeof(wcfg));
    /* wcfg is zero-initialized above, so strings are always null-terminated */
    strncpy((char *)wcfg.sta.ssid,     g_cfg.wifi_ssid,
            sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, g_cfg.wifi_password,
            sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    esp_wifi_start();

    ESP_LOGI(TAG_WIFI, "Waiting for WiFi...");
    xEventGroupWaitBits(s_wifi_eg, WIFI_CONNECTED_BIT,
                        pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG_WIFI, "WiFi connected");
}

/* ============================================================
 * BLE — start scanning
 * ============================================================ */
static void ble_start_scan(void)
{
    ESP_LOGI(TAG_BLE, "Starting scan (timeout=%ds)",
             CONFIG_BLE_SCAN_TIMEOUT_SECONDS);
    esp_ble_gap_set_scan_params(&s_scan_params);
    /* scanning actually starts on ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT */
}

/* ============================================================
 * BLE — reconnect timer callback (runs in timer task — no blocking)
 * ============================================================ */
static void ble_reconnect_cb(TimerHandle_t xTimer)
{
    ESP_LOGI(TAG_BLE, "Reconnect timer fired");
    s_ble_state = BLE_STATE_IDLE;
    ble_start_scan();
}

/* ============================================================
 * BLE — GAP event handler
 * ============================================================ */
static void gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *p)
{
    switch (event) {

        case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
            esp_ble_gap_start_scanning(CONFIG_BLE_SCAN_TIMEOUT_SECONDS);
            break;

        case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
            if (p->scan_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                ESP_LOGE(TAG_BLE, "Scan start failed");
            } else {
                s_ble_state = BLE_STATE_SCANNING;
                pub_ble_state("scanning");
            }
            break;

        case ESP_GAP_BLE_SCAN_RESULT_EVT: {
            if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
                uint8_t *bda = p->scan_rst.bda;
                ESP_LOGD(TAG_BLE, "Device: %02X:%02X:%02X:%02X:%02X:%02X",
                         bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);

                if (memcmp(bda, s_headwind_mac, 6) == 0) {
                    ESP_LOGI(TAG_BLE, "Found Headwind: %02X:%02X:%02X:%02X:%02X:%02X",
                             bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
                    esp_ble_gap_stop_scanning();
                    s_ble_state      = BLE_STATE_CONNECTING;
                    s_target_addr_type = p->scan_rst.ble_addr_type;
                    memcpy(s_target_bda, bda, 6);
                    pub_ble_state("connecting");
                    esp_ble_gattc_open(s_gattc_if, s_target_bda,
                                       s_target_addr_type, true);
                }
            } else if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
                ESP_LOGW(TAG_BLE, "Scan complete — Headwind not found, retrying...");
                s_ble_state = BLE_STATE_IDLE;
                pub_ble_state("disconnected");
                xTimerStart(s_ble_reconnect_timer, 0);
            }
            break;
        }

        case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
            if (p->scan_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                ESP_LOGE(TAG_BLE, "Scan stop failed");
            }
            break;

        default:
            break;
    }
}

/* ============================================================
 * BLE — GATTC event handler
 * ============================================================ */
static void gattc_cb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                     esp_ble_gattc_cb_param_t *p)
{
    switch (event) {

        /* ---- App registered ---- */
        case ESP_GATTC_REG_EVT:
            if (p->reg.status == ESP_GATT_OK) {
                ESP_LOGI(TAG_BLE, "GATTC registered (app_id=%d)", p->reg.app_id);
                s_gattc_if = gattc_if;
                ble_start_scan();
            } else {
                ESP_LOGE(TAG_BLE, "GATTC register failed: %d", p->reg.status);
            }
            break;

        /* ---- Connection opened ---- */
        case ESP_GATTC_OPEN_EVT:
            if (p->open.status != ESP_GATT_OK) {
                ESP_LOGE(TAG_BLE, "Open failed: %d", p->open.status);
                s_ble_state = BLE_STATE_IDLE;
                pub_ble_state("disconnected");
                xTimerStart(s_ble_reconnect_timer, 0);
                break;
            }
            ESP_LOGI(TAG_BLE, "GATT connected (conn_id=%d)", p->open.conn_id);
            s_conn_id   = p->open.conn_id;
            s_svc_found = false;
            s_ble_state = BLE_STATE_CONNECTED;
            pub_ble_state("connected");
            esp_ble_gattc_search_service(gattc_if, s_conn_id, NULL);
            break;

        /* ---- Service search result ---- */
        case ESP_GATTC_SEARCH_RES_EVT: {
            esp_bt_uuid_t *uuid = &p->search_res.srvc_id.uuid;
            if (uuid->len == ESP_UUID_LEN_128 &&
                memcmp(uuid->uuid.uuid128, HEADWIND_SVC_UUID, 16) == 0) {
                ESP_LOGI(TAG_BLE, "Service found: start=0x%04X end=0x%04X",
                         p->search_res.start_handle, p->search_res.end_handle);
                s_svc_start = p->search_res.start_handle;
                s_svc_end   = p->search_res.end_handle;
                s_svc_found = true;
            }
            break;
        }

        /* ---- Service search complete ---- */
        case ESP_GATTC_SEARCH_CMPL_EVT: {
            if (p->search_cmpl.status != ESP_GATT_OK || !s_svc_found) {
                ESP_LOGE(TAG_BLE, "Service not found");
                mqtt_pub("state/last_result", "service_not_found", 1);
                esp_ble_gattc_close(gattc_if, s_conn_id);
                break;
            }

            esp_bt_uuid_t cuuid = { .len = ESP_UUID_LEN_128 };
            memcpy(cuuid.uuid.uuid128, HEADWIND_CHAR_UUID, 16);

            esp_gattc_char_elem_t cel[1];
            uint16_t cnt = 1;
            esp_gatt_status_t st = esp_ble_gattc_get_char_by_uuid(
                gattc_if, s_conn_id, s_svc_start, s_svc_end, cuuid, cel, &cnt);

            if (st != ESP_GATT_OK || cnt == 0) {
                ESP_LOGE(TAG_BLE, "Characteristic not found");
                mqtt_pub("state/last_result", "char_not_found", 1);
                esp_ble_gattc_close(gattc_if, s_conn_id);
                break;
            }

            s_char_handle = cel[0].char_handle;
            ESP_LOGI(TAG_BLE, "Characteristic found: handle=0x%04X props=0x%02X",
                     s_char_handle, cel[0].properties);

            esp_err_t err = esp_ble_gattc_register_for_notify(
                gattc_if, s_target_bda, s_char_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG_BLE, "register_for_notify failed: %s",
                         esp_err_to_name(err));
                mqtt_pub("state/last_result", "notify_register_failed", 1);
                esp_ble_gattc_close(gattc_if, s_conn_id);
            }
            break;
        }

        /* ---- Notification registered — now write CCCD ---- */
        case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
            if (p->reg_for_notify.status != ESP_GATT_OK) {
                ESP_LOGE(TAG_BLE, "reg_for_notify failed: %d",
                         p->reg_for_notify.status);
                mqtt_pub("state/last_result", "notify_register_failed", 1);
                break;
            }

            esp_bt_uuid_t cccd_uuid = {
                .len = ESP_UUID_LEN_16,
                .uuid.uuid16 = ESP_GATT_UUID_CHAR_CLIENT_CONFIG,
            };
            esp_gattc_descr_elem_t del[1];
            uint16_t dcnt = 1;
            esp_gatt_status_t st = esp_ble_gattc_get_descr_by_char_handle(
                gattc_if, s_conn_id, s_char_handle, cccd_uuid, del, &dcnt);

            if (st != ESP_GATT_OK || dcnt == 0) {
                ESP_LOGW(TAG_BLE, "CCCD descriptor not found — marking ready anyway");
                s_ble_state = BLE_STATE_READY;
                pub_ble_state("connected");
                break;
            }

            uint8_t notify_en[] = { 0x01, 0x00 };
            esp_ble_gattc_write_char_descr(
                gattc_if, s_conn_id, del[0].handle,
                sizeof(notify_en), notify_en,
                ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);

            ESP_LOGI(TAG_BLE, "CCCD write sent (handle=0x%04X)", del[0].handle);
            break;
        }

        /* ---- CCCD write complete — BLE fully ready ---- */
        case ESP_GATTC_WRITE_DESCR_EVT:
            if (p->write.status != ESP_GATT_OK) {
                ESP_LOGE(TAG_BLE, "CCCD write failed: %d", p->write.status);
                break;
            }
            ESP_LOGI(TAG_BLE, "Notifications enabled — BLE READY");
            s_ble_state = BLE_STATE_READY;
            pub_ble_state("connected");
            mqtt_pub("state/last_result", "ok", 1);
            break;

        /* ---- Notification / indication received ---- */
        case ESP_GATTC_NOTIFY_EVT: {
            uint8_t *d   = p->notify.value;
            uint16_t len = p->notify.value_len;

            /* Log raw bytes */
            char hex[32] = {0};
            int pos = 0;
            for (int i = 0; i < len && pos < 30; i++) {
                pos += snprintf(hex + pos, sizeof(hex) - pos, "%02X", d[i]);
            }
            ESP_LOGI(TAG_BLE, "Notify: %s", hex);
            mqtt_pub("state/raw", hex, 0);

            headwind_mode_t mode = parse_notify(d, len);
            if (mode != MODE_UNKNOWN) {
                s_current_mode = mode;
                pub_mode(mode, s_current_speed);
            }
            break;
        }

        /* ---- Command write result ---- */
        case ESP_GATTC_WRITE_CHAR_EVT:
            if (p->write.status != ESP_GATT_OK) {
                ESP_LOGE(TAG_BLE, "Write char failed: %d", p->write.status);
                mqtt_pub("state/last_result", "write_failed", 1);
            } else {
                ESP_LOGI(TAG_BLE, "Write char OK");
                mqtt_pub("state/last_result", "ok", 1);
            }
            break;

        /* ---- Disconnected ---- */
        case ESP_GATTC_DISCONNECT_EVT:
            ESP_LOGW(TAG_BLE, "Disconnected (reason=0x%02X)", p->disconnect.reason);
            s_ble_state    = BLE_STATE_DISCONNECTED;
            s_char_handle  = 0;
            s_conn_id      = 0xFFFF;
            s_svc_found    = false;
            pub_ble_state("disconnected");
            xTimerStart(s_ble_reconnect_timer, 0);
            break;

        default:
            break;
    }
}

/* ============================================================
 * BLE — init
 * ============================================================ */
static void ble_init(void)
{
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    ESP_ERROR_CHECK(esp_ble_gap_register_callback(gap_cb));
    ESP_ERROR_CHECK(esp_ble_gattc_register_callback(gattc_cb));
    ESP_ERROR_CHECK(esp_ble_gattc_app_register(0));

    s_ble_reconnect_timer = xTimerCreate(
        "ble_recon",
        pdMS_TO_TICKS(CONFIG_BLE_RECONNECT_DELAY_MS),
        pdFALSE,   /* one-shot */
        NULL,
        ble_reconnect_cb);

    ESP_LOGI(TAG_BLE, "BLE initialized. Target MAC: %02X:%02X:%02X:%02X:%02X:%02X",
             s_headwind_mac[0], s_headwind_mac[1], s_headwind_mac[2],
             s_headwind_mac[3], s_headwind_mac[4], s_headwind_mac[5]);
}

/* ============================================================
 * Entry point
 * ============================================================ */
void app_main(void)
{
    ESP_LOGI(TAG, "=== Wahoo Headwind Controller ===");

    /* NVS must be initialised before loading config or starting WiFi */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    /* --- Factory reset via BOOT button (GPIO 0) ---
     * Hold the button at power-on for CONFIG_FACTORY_RESET_HOLD_MS ms
     * to erase stored configuration and start the captive portal.
     */
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io_cfg);

    if (gpio_get_level(GPIO_NUM_0) == 0) {
        ESP_LOGW(TAG, "BOOT button held — waiting %d ms for factory reset...",
                 CONFIG_FACTORY_RESET_HOLD_MS);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_FACTORY_RESET_HOLD_MS));
        if (gpio_get_level(GPIO_NUM_0) == 0) {
            ESP_LOGW(TAG, "Factory reset triggered — erasing configuration");
            app_config_erase();
        }
    }

    /* --- Load stored configuration --- */
    esp_netif_init();
    esp_event_loop_create_default();

    ret = app_config_load(&g_cfg);
    if (ret != ESP_OK || !app_config_is_set(&g_cfg)) {
        ESP_LOGW(TAG, "No configuration found (err=%s) — starting captive portal",
                 esp_err_to_name(ret));
        captive_portal_start();   /* never returns — restarts device after save */
    }

    /* Copy the stored MAC address into the BLE scan target */
    memcpy(s_headwind_mac, g_cfg.headwind_mac, 6);

    ESP_LOGI(TAG, "Config loaded: WiFi=%s  MQTT=%s:%d  MAC=%02X:%02X:%02X:%02X:%02X:%02X",
             g_cfg.wifi_ssid, g_cfg.mqtt_host, g_cfg.mqtt_port,
             s_headwind_mac[0], s_headwind_mac[1], s_headwind_mac[2],
             s_headwind_mac[3], s_headwind_mac[4], s_headwind_mac[5]);

    wifi_init();   /* blocks until first connection */
    mqtt_init();
    ble_init();    /* scan starts automatically after GATTC registration */

    ESP_LOGI(TAG, "All subsystems running");
}
