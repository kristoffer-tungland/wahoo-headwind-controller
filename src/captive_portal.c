/* ============================================================
 * captive_portal.c — WiFi AP + HTTP config page + DNS redirect
 * ============================================================ */

#include "captive_portal.h"
#include "app_config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_system.h"

#include "lwip/sockets.h"
#include "lwip/sys.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG_CP = "CAPTIVE";

#define AP_SSID        "Headwind-Setup"
#define AP_CHANNEL     1
#define AP_MAX_CONN    4
#define DNS_PORT       53

/* Default Headwind MAC address (string and bytes must match) */
#define DEFAULT_HEADWIND_MAC_STR   "E0:8C:A0:AA:AC:E0"
static const uint8_t DEFAULT_HEADWIND_MAC_BYTES[6] = { 0xE0, 0x8C, 0xA0, 0xAA, 0xAC, 0xE0 };

/* ============================================================
 * HTML pages
 * ============================================================ */
static const char HTML_PAGE[] =
    "<!DOCTYPE html><html><head>"
    "<meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Headwind Setup</title>"
    "<style>"
    "body{font-family:sans-serif;max-width:420px;margin:24px auto;padding:0 16px;}"
    "h1{color:#e05d00;margin-bottom:4px;}"
    "p{color:#555;margin-top:0;}"
    "h2{font-size:.95em;text-transform:uppercase;color:#888;margin:20px 0 4px;}"
    "label{display:block;margin:10px 0 3px;font-size:.9em;font-weight:bold;}"
    "input[type=text],input[type=password],input[type=number]{"
    "width:100%;padding:9px;box-sizing:border-box;"
    "border:1px solid #ccc;border-radius:6px;font-size:1em;}"
    "button{width:100%;margin-top:20px;padding:13px;"
    "background:#e05d00;color:#fff;border:none;border-radius:6px;"
    "font-size:1.05em;cursor:pointer;font-weight:bold;}"
    "button:hover{background:#c04d00;}"
    "hr{border:none;border-top:1px solid #eee;margin:20px 0;}"
    ".hint{font-size:.8em;color:#999;margin-top:2px;}"
    "</style></head><body>"
    "<h1>&#x1F4A8; Headwind Setup</h1>"
    "<p>Configure your Wahoo Headwind Controller, then tap <b>Save &amp; Connect</b>.</p>"
    "<form method='POST' action='/save'>"

    "<h2>WiFi</h2>"
    "<label>Network name (SSID)</label>"
    "<input type='text' name='ssid' required placeholder='Your WiFi network'>"
    "<label>Password</label>"
    "<input type='password' name='wifi_pass' placeholder='WiFi password'>"

    "<hr>"
    "<h2>MQTT Broker</h2>"
    "<label>Host / IP address</label>"
    "<input type='text' name='mqtt_host' required placeholder='192.168.1.100'>"
    "<label>Port</label>"
    "<input type='number' name='mqtt_port' value='1883' min='1' max='65535'>"
    "<label>Username <span class='hint'>(leave empty if not required)</span></label>"
    "<input type='text' name='mqtt_user' placeholder='optional'>"
    "<label>Password</label>"
    "<input type='password' name='mqtt_pass' placeholder='optional'>"
    "<label>Client ID</label>"
    "<input type='text' name='client_id' value='esp32-headwind'>"
    "<label>Topic prefix</label>"
    "<input type='text' name='prefix' value='headwind'>"

    "<hr>"
    "<h2>Wahoo Headwind Fan</h2>"
    "<label>Bluetooth MAC address</label>"
    "<input type='text' name='mac' value='" DEFAULT_HEADWIND_MAC_STR "'"
    " pattern='[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}'"
    " placeholder='" DEFAULT_HEADWIND_MAC_STR "'>"
    "<p class='hint'>Format: AA:BB:CC:DD:EE:FF (find it in the Wahoo app or on the fan label)</p>"

    "<button type='submit'>&#x2705; Save &amp; Connect</button>"
    "</form></body></html>";

static const char HTML_SAVED[] =
    "<!DOCTYPE html><html><head>"
    "<meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Saved!</title>"
    "<style>"
    "body{font-family:sans-serif;max-width:420px;margin:60px auto;padding:0 16px;text-align:center;}"
    "h1{color:#2e7d32;font-size:2em;}"
    "p{color:#555;}"
    "</style></head><body>"
    "<h1>&#x2705; Configuration Saved!</h1>"
    "<p>The device will now restart and connect to your network.</p>"
    "<p>You can disconnect from <b>Headwind-Setup</b> and reconnect to your regular WiFi.</p>"
    "</body></html>";

static const char HTML_ERROR[] =
    "<!DOCTYPE html><html><head>"
    "<meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Error</title>"
    "<style>"
    "body{font-family:sans-serif;max-width:420px;margin:40px auto;padding:0 16px;}"
    "h1{color:#c62828;}"
    "a{color:#e05d00;}"
    "</style></head><body>"
    "<h1>&#x26A0; Missing required fields</h1>"
    "<p>WiFi SSID and MQTT host are required.</p>"
    "<p><a href='/'>&#x2190; Go back</a></p>"
    "</body></html>";

/* ============================================================
 * URL encoding helpers
 * ============================================================ */
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

static void url_decode(char *dst, const char *src, size_t dst_size)
{
    size_t i = 0, j = 0;
    while (src[i] && j < dst_size - 1) {
        if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            dst[j++] = (char)((hex_nibble(src[i + 1]) << 4) | hex_nibble(src[i + 2]));
            i += 3;
        } else if (src[i] == '+') {
            dst[j++] = ' ';
            i++;
        } else {
            dst[j++] = src[i++];
        }
    }
    dst[j] = '\0';
}

/* Extract the value of a named field from an application/x-www-form-urlencoded body */
static void form_get_field(const char *body, const char *key,
                            char *out, size_t out_size)
{
    char search[64];
    snprintf(search, sizeof(search), "%s=", key);
    const char *p = strstr(body, search);
    if (!p) {
        out[0] = '\0';
        return;
    }
    p += strlen(search);
    const char *end = strchr(p, '&');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    char raw[256] = {0};
    if (len >= sizeof(raw)) len = sizeof(raw) - 1;
    memcpy(raw, p, len);
    raw[len] = '\0';
    url_decode(out, raw, out_size);
}

/* Parse "XX:XX:XX:XX:XX:XX" into a 6-byte array */
static bool parse_mac(const char *mac_str, uint8_t *mac_bytes)
{
    int v[6];
    if (sscanf(mac_str, "%x:%x:%x:%x:%x:%x",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (v[i] < 0 || v[i] > 255) return false;
        mac_bytes[i] = (uint8_t)v[i];
    }
    return true;
}

/* ============================================================
 * HTTP handlers
 * ============================================================ */
static esp_err_t get_root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, HTML_PAGE, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t post_save_handler(httpd_req_t *req)
{
    char body[1024] = {0};
    int received = httpd_req_recv(req, body, sizeof(body) - 1);
    if (received <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    body[received] = '\0';
    ESP_LOGI(TAG_CP, "POST /save received %d bytes", received);

    app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    form_get_field(body, "ssid",      cfg.wifi_ssid,         sizeof(cfg.wifi_ssid));
    form_get_field(body, "wifi_pass", cfg.wifi_password,     sizeof(cfg.wifi_password));
    form_get_field(body, "mqtt_host", cfg.mqtt_host,         sizeof(cfg.mqtt_host));

    char port_str[16] = "1883";
    form_get_field(body, "mqtt_port", port_str,              sizeof(port_str));
    cfg.mqtt_port = atoi(port_str);
    if (cfg.mqtt_port <= 0 || cfg.mqtt_port > 65535) cfg.mqtt_port = 1883;

    form_get_field(body, "mqtt_user", cfg.mqtt_user,         sizeof(cfg.mqtt_user));
    form_get_field(body, "mqtt_pass", cfg.mqtt_pass,         sizeof(cfg.mqtt_pass));
    form_get_field(body, "client_id", cfg.mqtt_client_id,    sizeof(cfg.mqtt_client_id));
    form_get_field(body, "prefix",    cfg.mqtt_topic_prefix, sizeof(cfg.mqtt_topic_prefix));

    if (cfg.mqtt_client_id[0] == '\0') {
        strncpy(cfg.mqtt_client_id, "esp32-headwind", sizeof(cfg.mqtt_client_id) - 1);
    }
    if (cfg.mqtt_topic_prefix[0] == '\0') {
        strncpy(cfg.mqtt_topic_prefix, "headwind", sizeof(cfg.mqtt_topic_prefix) - 1);
    }

    char mac_str[32] = DEFAULT_HEADWIND_MAC_STR;
    form_get_field(body, "mac", mac_str, sizeof(mac_str));
    if (!parse_mac(mac_str, cfg.headwind_mac)) {
        memcpy(cfg.headwind_mac, DEFAULT_HEADWIND_MAC_BYTES, 6);
        ESP_LOGW(TAG_CP, "Invalid MAC '%s', using default", mac_str);
    }

    /* Validate required fields */
    if (cfg.wifi_ssid[0] == '\0' || cfg.mqtt_host[0] == '\0') {
        httpd_resp_set_type(req, "text/html");
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_send(req, HTML_ERROR, HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    esp_err_t err = app_config_save(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG_CP, "Failed to save config: %s", esp_err_to_name(err));
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG_CP,
             "Config saved: WiFi=%s  MQTT=%s:%d  MAC=%02X:%02X:%02X:%02X:%02X:%02X",
             cfg.wifi_ssid, cfg.mqtt_host, cfg.mqtt_port,
             cfg.headwind_mac[0], cfg.headwind_mac[1], cfg.headwind_mac[2],
             cfg.headwind_mac[3], cfg.headwind_mac[4], cfg.headwind_mac[5]);

    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, HTML_SAVED, HTTPD_RESP_USE_STRLEN);

    /* Restart after the response has been sent */
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();

    return ESP_OK; /* unreachable */
}

/* Redirect all other GET requests to the config page */
static esp_err_t redirect_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

/* ============================================================
 * Minimal DNS responder — redirects every A query to 192.168.4.1
 * ============================================================ */
static void dns_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG_CP, "DNS socket create failed");
        vTaskDelete(NULL);
        return;
    }

    /* Allow multiple binds on the same port (needed on some builds) */
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG_CP, "DNS bind failed");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG_CP, "DNS responder listening on port %d", DNS_PORT);

    uint8_t buf[256];
    struct sockaddr_in client;
    socklen_t client_len = sizeof(client);

    while (1) {
        int len = recvfrom(sock, buf, sizeof(buf) - 1, 0,
                           (struct sockaddr *)&client, &client_len);
        if (len < 12) continue; /* too small for a DNS header */

        /*
         * Build a minimal DNS A-record response pointing to 192.168.4.1.
         *
         * Header layout (12 bytes):
         *   [0-1]  Transaction ID  (copied from query)
         *   [2-3]  Flags
         *   [4-5]  QDCOUNT
         *   [6-7]  ANCOUNT
         *   [8-9]  NSCOUNT
         *  [10-11] ARCOUNT
         */
        uint8_t resp[512];
        int pos = 0;

        /* Transaction ID */
        resp[pos++] = buf[0];
        resp[pos++] = buf[1];

        /* Flags: QR=1 (response), AA=1, RD copied, RA=1, RCODE=0 */
        resp[pos++] = 0x85;
        resp[pos++] = 0x80;

        /* QDCOUNT = 1 */
        resp[pos++] = 0x00;
        resp[pos++] = 0x01;

        /* ANCOUNT = 1 */
        resp[pos++] = 0x00;
        resp[pos++] = 0x01;

        /* NSCOUNT = 0 */
        resp[pos++] = 0x00;
        resp[pos++] = 0x00;

        /* ARCOUNT = 0 */
        resp[pos++] = 0x00;
        resp[pos++] = 0x00;

        /* Copy the question section verbatim */
        int q_start = 12;
        int q_end   = q_start;

        while (q_end < len && q_end < (int)(sizeof(buf) - 4)) {
            if (buf[q_end] == 0) {
                q_end++; /* null label terminator */
                break;
            }
            if ((buf[q_end] & 0xC0) == 0xC0) {
                q_end += 2; /* compression pointer */
                break;
            }
            q_end += buf[q_end] + 1; /* label length + label bytes */
        }
        q_end += 4; /* QTYPE + QCLASS */

        int q_len = q_end - q_start;
        if (q_len > 0 && (pos + q_len) < (int)sizeof(resp)) {
            memcpy(resp + pos, buf + q_start, q_len);
            pos += q_len;
        }

        /* Answer RR:
         *   Name   — pointer to question name (0xC00C)
         *   Type   — A (0x0001)
         *   Class  — IN (0x0001)
         *   TTL    — 60 seconds
         *   RDLEN  — 4
         *   RDATA  — 192.168.4.1
         */
        if (pos + 16 <= (int)sizeof(resp)) {
            resp[pos++] = 0xC0;
            resp[pos++] = 0x0C;   /* pointer to question name */
            resp[pos++] = 0x00;
            resp[pos++] = 0x01;   /* type A */
            resp[pos++] = 0x00;
            resp[pos++] = 0x01;   /* class IN */
            resp[pos++] = 0x00;
            resp[pos++] = 0x00;
            resp[pos++] = 0x00;
            resp[pos++] = 0x3C;   /* TTL = 60 */
            resp[pos++] = 0x00;
            resp[pos++] = 0x04;   /* RDLENGTH = 4 */
            resp[pos++] = 192;
            resp[pos++] = 168;
            resp[pos++] = 4;
            resp[pos++] = 1;
        }

        sendto(sock, resp, pos, 0,
               (struct sockaddr *)&client, client_len);
    }
}

/* ============================================================
 * WiFi soft-AP initialisation
 * ============================================================ */
static void ap_wifi_init(void)
{
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t ap_cfg = {
        .ap = {
            .ssid           = AP_SSID,
            .ssid_len       = (uint8_t)strlen(AP_SSID),
            .channel        = AP_CHANNEL,
            .password       = "",
            .max_connection = AP_MAX_CONN,
            .authmode       = WIFI_AUTH_OPEN,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG_CP, "Soft-AP started  SSID: %s  (open, no password)", AP_SSID);
}

/* ============================================================
 * HTTP server startup
 * ============================================================ */
static httpd_handle_t start_http_server(void)
{
    httpd_config_t config    = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers  = 8;
    config.uri_match_fn      = httpd_uri_match_wildcard;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG_CP, "Failed to start HTTP server");
        return NULL;
    }

    static const httpd_uri_t uri_root = {
        .uri     = "/",
        .method  = HTTP_GET,
        .handler = get_root_handler,
    };
    static const httpd_uri_t uri_save = {
        .uri     = "/save",
        .method  = HTTP_POST,
        .handler = post_save_handler,
    };
    static const httpd_uri_t uri_catch_all = {
        .uri     = "/*",
        .method  = HTTP_GET,
        .handler = redirect_handler,
    };

    httpd_register_uri_handler(server, &uri_root);
    httpd_register_uri_handler(server, &uri_save);
    httpd_register_uri_handler(server, &uri_catch_all);

    ESP_LOGI(TAG_CP, "HTTP server running at http://192.168.4.1/");
    return server;
}

/* ============================================================
 * Public entry point
 * ============================================================ */
void captive_portal_start(void)
{
    ESP_LOGI(TAG_CP,
             "No configuration found — starting captive portal.\n"
             "  Connect your phone to WiFi: \"%s\"\n"
             "  Then open http://192.168.4.1/ to configure the device.",
             AP_SSID);

    ap_wifi_init();

    /* DNS responder task (stack 4 kB, normal priority) */
    xTaskCreate(dns_task, "dns_task", 4096, NULL, 5, NULL);

    /* HTTP config server */
    start_http_server();

    /* Block here; the device restarts inside post_save_handler */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
