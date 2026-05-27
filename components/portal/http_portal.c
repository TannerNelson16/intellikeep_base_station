
#include <ctype.h>
#include <string.h>
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_netif_ip_addr.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "http_portal.h"
#include "whitelist.h"
#include "onboarding_token.h"

static const char *TAG = "PORTAL";
static httpd_handle_t s_server = NULL;
static esp_netif_t *s_ap_netif = NULL;
static bool s_provisioned = false;

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static void sta_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    EventGroupHandle_t grp = (EventGroupHandle_t)arg;
    if (!grp) return;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
            ESP_LOGW(TAG, "Station disconnected, reason=%d", disc ? disc->reason : -1);
            xEventGroupSetBits(grp, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        if (event) {
            ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        }
        xEventGroupSetBits(grp, WIFI_CONNECTED_BIT);
    }
}

#define NVS_NS     "ikcfg"
#define KEY_SSID   "wifi_ssid"
#define KEY_PASS   "wifi_pass"
#define KEY_USER   "app_user"
#define KEY_UPASS  "app_upass"
#define KEY_NAME   "base_name"

static esp_err_t nvs_getstr(nvs_handle_t nvs, const char *key, char *out, size_t max) {
    size_t req = max;
    esp_err_t err = nvs_get_str(nvs, key, out, &req);
    if (err == ESP_OK && req < max) {
        out[req] = '\0';
    }
    return err;
}

static int hex_to_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void url_decode(char *dst, size_t dst_len, const char *src, size_t src_len) {
    size_t di = 0;
    for (size_t si = 0; si < src_len && di + 1 < dst_len; ++si) {
        char c = src[si];
        if (c == '%' && si + 2 < src_len) {
            int hi = hex_to_val(src[si + 1]);
            int lo = hex_to_val(src[si + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[di++] = (char)((hi << 4) | lo);
                si += 2;
                continue;
            }
        }
        if (c == '+') {
            dst[di++] = ' ';
        } else {
            dst[di++] = c;
        }
    }
    dst[di] = '\0';
}

static void form_extract(const char *body, const char *key, char *out, size_t out_len) {
    if (out_len == 0) {
        return;
    }
    size_t key_len = strlen(key);
    const char *segment = body;
    out[0] = '\0';
    while (segment && *segment) {
        if (strncmp(segment, key, key_len) == 0 && segment[key_len] == '=') {
            const char *value = segment + key_len + 1;
            const char *amp = strchr(value, '&');
            size_t value_len = amp ? (size_t)(amp - value) : strlen(value);
            url_decode(out, out_len, value, value_len);
            return;
        }
        const char *next = strchr(segment, '&');
        if (!next) {
            break;
        }
        segment = next + 1;
    }
}

bool portal_is_provisioned(void) {
    bool provisioned = false;
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        char ssid[33] = {0};
        if (nvs_getstr(nvs, KEY_SSID, ssid, sizeof(ssid)) == ESP_OK && strlen(ssid) > 0) {
            provisioned = true;
        }
        nvs_close(nvs);
    }
    return provisioned;
}

static esp_err_t serve_root(httpd_req_t *req) {
    static const char *page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Intellikeep Base Setup</title></head><body>"
        "<h2>Intellikeep Base Setup</h2>"
        "<form method='POST' action='/save'>"
        "WiFi SSID:<br><input name='ssid'><br>"
        "WiFi Password:<br><input name='pass' type='password'><br>"
        "App Username:<br><input name='user'><br>"
        "App Password:<br><input name='upass' type='password'><br>"
        "Base Name (e.g., Kitchen):<br><input name='bname'><br><br>"
        "<button type='submit'>Save & Connect</button>"
        "</form>"
        "<hr><p>Get onboarding token: <code>GET /token</code></p>"
        "<p>Register tag: <code>GET /register_tag?mac=AA:BB:CC:DD:EE:FF&token=XXXX</code></p>"
        "</body></html>";
    httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN); return ESP_OK;
}

static esp_err_t save_post(httpd_req_t *req) {
    char buf[512];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return ESP_FAIL;
    }
    buf[len] = '\0';

    char ssid[33], pass[65], user[64], upass[64], bname[32];
    form_extract(buf, "ssid", ssid, sizeof(ssid));
    form_extract(buf, "pass", pass, sizeof(pass));
    form_extract(buf, "user", user, sizeof(user));
    form_extract(buf, "upass", upass, sizeof(upass));
    form_extract(buf, "bname", bname, sizeof(bname));

    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_str(nvs, KEY_SSID, ssid));
    ESP_ERROR_CHECK(nvs_set_str(nvs, KEY_PASS, pass));
    ESP_ERROR_CHECK(nvs_set_str(nvs, KEY_USER, user));
    ESP_ERROR_CHECK(nvs_set_str(nvs, KEY_UPASS, upass));
    ESP_ERROR_CHECK(nvs_set_str(nvs, KEY_NAME, bname));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);

    s_provisioned = true;
    httpd_resp_sendstr(req, "Saved. Rebooting to connect...");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

// Captive-portal well-known endpoints
static esp_err_t ok204(httpd_req_t *req){ httpd_resp_set_status(req, "204 No Content"); httpd_resp_send(req, NULL, 0); return ESP_OK; }
static esp_err_t apple_success(httpd_req_t *req){ httpd_resp_sendstr(req, "Success"); return ESP_OK; }
static esp_err_t redirect_root(httpd_req_t *req){ httpd_resp_set_status(req, "302 Found"); httpd_resp_set_hdr(req, "Location", "/"); httpd_resp_send(req, NULL, 0); return ESP_OK; }
static esp_err_t favicon_handler(httpd_req_t *req){ httpd_resp_set_type(req, "image/x-icon"); httpd_resp_send(req, NULL, 0); return ESP_OK; }

// Token issuance
static esp_err_t token_handler(httpd_req_t *req){ char token[17]; onboarding_token_new(token, sizeof(token), 5*60); httpd_resp_sendstr(req, token); return ESP_OK; }

extern esp_err_t whitelist_http_register(httpd_handle_t server); // in whitelist.c

void portal_start_softap(void) {
    if (s_ap_netif) {
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
    }
    s_ap_netif = esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t ap = {0};
    strcpy((char *)ap.ap.ssid, "IK-Base-Setup");
    ap.ap.ssid_len = strlen((char *)ap.ap.ssid);
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void portal_stop_softap(void) {
    esp_wifi_stop();
    esp_wifi_deinit();
    if (s_ap_netif) {
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
    }
}

esp_err_t portal_run_server_blocking(void) {
    s_provisioned = false;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 12;
    ESP_ERROR_CHECK(httpd_start(&s_server, &config));

    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/", .method=HTTP_GET, .handler=serve_root });
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/save", .method=HTTP_POST, .handler=save_post });

    // Captive probes/redirects
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/generate_204", .method=HTTP_GET, .handler=ok204 });     // Android
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/hotspot-detect.html", .method=HTTP_GET, .handler=apple_success }); // iOS/macOS
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/ncsi.txt", .method=HTTP_GET, .handler=ok204 });        // Windows
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/connecttest.txt", .method=HTTP_GET, .handler=ok204 }); // Kindle/etc.
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/cp", .method=HTTP_GET, .handler=redirect_root });
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/favicon.ico", .method=HTTP_GET, .handler=favicon_handler });

    // Token API
    httpd_register_uri_handler(s_server, &(httpd_uri_t){ .uri="/token", .method=HTTP_GET, .handler=token_handler });

    // Whitelist API (now token-gated inside implementation)
    whitelist_http_register(s_server);

    while (!s_provisioned) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    httpd_stop(s_server);
    s_server = NULL;
    return ESP_OK;
}

esp_err_t portal_connect_sta(void) {
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    if (!netif) {
        ESP_LOGE(TAG, "Failed to create default STA netif");
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed (%s)", esp_err_to_name(err));
        esp_netif_destroy_default_wifi(netif);
        return err;
    }

    nvs_handle_t nvs;
    err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS (%s)", esp_err_to_name(err));
        esp_wifi_deinit();
        esp_netif_destroy_default_wifi(netif);
        return err;
    }

    char ssid[33] = {0}, pass[65] = {0};
    size_t n1 = sizeof(ssid), n2 = sizeof(pass);
    err = nvs_get_str(nvs, KEY_SSID, ssid, &n1);
    if (err == ESP_OK) {
        err = nvs_get_str(nvs, KEY_PASS, pass, &n2);
    }
    nvs_close(nvs);
    if (err != ESP_OK || ssid[0] == '\0') {
        ESP_LOGE(TAG, "Wi-Fi credentials missing (%s)", esp_err_to_name(err));
        esp_wifi_deinit();
        esp_netif_destroy_default_wifi(netif);
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    wifi_config_t sta = {0};
    strncpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid));
    strncpy((char *)sta.sta.password, pass, sizeof(sta.sta.password));
    ESP_LOGI(TAG, "Connecting to SSID '%s' (length %u)", ssid, (unsigned)strlen(ssid));

    EventGroupHandle_t wifi_events = xEventGroupCreate();
    if (!wifi_events) {
        ESP_LOGE(TAG, "Failed to create event group");
        esp_wifi_deinit();
        esp_netif_destroy_default_wifi(netif);
        return ESP_ERR_NO_MEM;
    }

    esp_event_handler_instance_t any_id_inst = NULL;
    esp_event_handler_instance_t got_ip_inst = NULL;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &sta_event_handler, wifi_events, &any_id_inst));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &sta_event_handler, wifi_events, &got_ip_inst));

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start STA (%s)", esp_err_to_name(err));
    }

    esp_err_t result = ESP_FAIL;
    if (err == ESP_OK) {
        // Wait up to 60 seconds for connection (increased from 30)
        EventBits_t bits = xEventGroupWaitBits(wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(60000));
        if (bits & WIFI_CONNECTED_BIT) {
            result = ESP_OK;
            ESP_LOGI(TAG, "WiFi connected successfully");
        } else if (bits & WIFI_FAIL_BIT) {
            ESP_LOGW(TAG, "STA connect failed (got FAIL event)");
        } else {
            ESP_LOGW(TAG, "STA connect timeout after 60s, re-entering provisioning");
        }
    }

    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, got_ip_inst);
    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, any_id_inst);
    vEventGroupDelete(wifi_events);

    if (result != ESP_OK) {
        esp_wifi_stop();
        esp_wifi_deinit();
        esp_netif_destroy_default_wifi(netif);
        return result;
    }

    return ESP_OK;
}
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
