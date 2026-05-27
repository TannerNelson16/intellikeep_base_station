#include <string.h>
#include <stdio.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_coexist.h"

#include "whitelist.h"
#include "onboarding_token.h"
#include "mqtt_bridge.h"
#include "server_bridge.h"

#define NVS_NS "ikwhite"
#define MAX_TAGS 32
#define MISSING_THRESHOLD_US ((12ULL * 60ULL + 30ULL) * 1000000ULL)
#define MISSING_CHECK_INTERVAL_MS 30000
#define COEX_BOOST_THRESHOLD_US (8ULL * 60ULL * 1000000ULL)
#define LOW_BATTERY_THRESHOLD 20

static const char *TAG __attribute__((unused)) = "WHITE";

static whitelist_entry_t s_entries[MAX_TAGS];
static size_t s_count = 0;
static uint32_t s_addr_version = 0;

static esp_err_t persist_entry(int idx, const uint8_t mac[6], const char *name, bool paired, bool battery_cached);
static void publish_tag_state(const whitelist_entry_t *entry, bool present);
static void missing_monitor_task(void *param);
static bool s_monitor_started = false;
static bool s_coex_boost_enabled = false;

static void set_coex_boost(bool enable) {
    if (enable == s_coex_boost_enabled) {
        return;
    }
    s_coex_boost_enabled = enable;

    esp_err_t err = esp_coex_preference_set(enable ? ESP_COEX_PREFER_BT : ESP_COEX_PREFER_BALANCE);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Coexistence boost %s (prefer %s)",
                 enable ? "enabled" : "disabled",
                 enable ? "Bluetooth" : "BALANCE");
    } else {
        ESP_LOGW(TAG, "Failed to set coexistence preference (%s)", esp_err_to_name(err));
    }

    err = esp_wifi_set_ps(enable ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "WiFi power save set to %s", enable ? "MAX_MODEM" : "MIN_MODEM");
    } else {
        ESP_LOGW(TAG, "Failed to set WiFi power save (%s)", esp_err_to_name(err));
    }
}

static void reverse_mac(const uint8_t src[6], uint8_t dst[6]) {
    for (size_t i = 0; i < 6; ++i) {
        dst[i] = src[5 - i];
    }
}

static int find_entry(const uint8_t mac[6]) {
    for (size_t i = 0; i < s_count; ++i) {
        whitelist_entry_t *entry = &s_entries[i];
        if (memcmp(entry->mac, mac, 6) == 0) {
            return (int)i;
        }
        uint8_t reversed[6];
        reverse_mac(mac, reversed);
        if (memcmp(entry->mac, reversed, 6) == 0) {
            memcpy(entry->mac, mac, 6);
            (void)persist_entry((int)i, entry->mac, entry->name, entry->paired, entry->battery_cached);
            return (int)i;
        }
    }
    return -1;
}

bool whitelist_parse_mac(const char *mac_str, uint8_t out[6]) {
    if (!mac_str || !out) {
        return false;
    }
    unsigned int parts[6];
    if (sscanf(mac_str, "%02x:%02x:%02x:%02x:%02x:%02x",
               &parts[0], &parts[1], &parts[2], &parts[3], &parts[4], &parts[5]) != 6) {
        return false;
    }
    for (size_t i = 0; i < 6; ++i) {
        if (parts[i] > 0xFF) {
            return false;
        }
        out[i] = (uint8_t)parts[i];
    }
    return true;
}

void whitelist_init(void) {
    memset(s_entries, 0, sizeof(s_entries));
    s_count = 0;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }

    for (int i = 0; i < MAX_TAGS; ++i) {
        char key_mac[8];
        snprintf(key_mac, sizeof(key_mac), "m%02d", i);
        uint8_t mac[6];
        size_t len = sizeof(mac);
        if (nvs_get_blob(nvs, key_mac, mac, &len) == ESP_OK && len == sizeof(mac)) {
            whitelist_entry_t *entry = &s_entries[s_count];
            memcpy(entry->mac, mac, sizeof(entry->mac));

            char key_name[8];
            snprintf(key_name, sizeof(key_name), "n%02d", i);
            size_t name_len = sizeof(entry->name);
            if (nvs_get_str(nvs, key_name, entry->name, &name_len) != ESP_OK) {
                entry->name[0] = '\0';
            }
            char key_batt_cached[8];
            snprintf(key_batt_cached, sizeof(key_batt_cached), "b%02d", i);
            uint8_t battery_cached = 0;
            if (nvs_get_u8(nvs, key_batt_cached, &battery_cached) == ESP_OK) {
                entry->battery_cached = battery_cached != 0;
            } else {
                entry->battery_cached = false;
            }
            char key_paired[8];
            snprintf(key_paired, sizeof(key_paired), "p%02d", i);
            uint8_t paired_val = 0;
            if (nvs_get_u8(nvs, key_paired, &paired_val) == ESP_OK) {
                entry->paired = (paired_val != 0);
            } else {
                entry->paired = false;
            }

            entry->seen = false;
            entry->missing = false;
            entry->last_seen_us = 0;
            entry->last_battery = 0;
            entry->last_reason = 0;
            entry->last_rssi = 0;
            entry->last_tamper = false;
            ++s_count;
            if (s_count >= MAX_TAGS) {
                break;
            }
        }
    }
    nvs_close(nvs);
}

bool whitelist_contains(const uint8_t mac[6]) {
    return find_entry(mac) >= 0;
}

const char *whitelist_get_name(const uint8_t mac[6]) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return NULL;
    }
    return s_entries[idx].name;
}

size_t whitelist_count(void) {
    return s_count;
}

const whitelist_entry_t *whitelist_entries(size_t *count) {
    if (count) {
        *count = s_count;
    }
    return s_entries;
}

uint32_t whitelist_addr_version(void) {
    return s_addr_version;
}

static esp_err_t persist_entry(int idx, const uint8_t mac[6], const char *name, bool paired, bool battery_cached) {
    if (idx < 0 || idx >= MAX_TAGS || !mac || !name) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    char key_mac[8];
    char key_name[8];
    char key_paired[8];
    char key_batt_cached[8];
    snprintf(key_mac, sizeof(key_mac), "m%02d", idx);
    snprintf(key_name, sizeof(key_name), "n%02d", idx);
    snprintf(key_paired, sizeof(key_paired), "p%02d", idx);
    snprintf(key_batt_cached, sizeof(key_batt_cached), "b%02d", idx);

    err = nvs_set_blob(nvs, key_mac, mac, 6);
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, key_name, name);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, key_paired, paired ? 1 : 0);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, key_batt_cached, battery_cached ? 1 : 0);
    }
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return err;
}

esp_err_t whitelist_add_named(const uint8_t mac[6], const char *name) {
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }

    char name_buf[sizeof(s_entries[0].name)];
    if (name && name[0]) {
        snprintf(name_buf, sizeof(name_buf), "%.*s", (int)sizeof(name_buf) - 1, name);
    } else {
        name_buf[0] = '\0';
    }

    int idx = find_entry(mac);
    bool is_new = (idx < 0);
    if (is_new) {
        if (s_count >= MAX_TAGS) {
            return ESP_ERR_NO_MEM;
        }
        idx = (int)s_count;
    }

    bool paired_state = true;
    if (!is_new) {
        paired_state = s_entries[idx].paired;
    }
    esp_err_t err = persist_entry(idx, mac, name_buf, paired_state, false);
    if (err != ESP_OK) {
        return err;
    }

    whitelist_entry_t *entry = &s_entries[idx];
    memcpy(entry->mac, mac, sizeof(entry->mac));
    strcpy(entry->name, name_buf);
    entry->paired = paired_state;
    if (is_new) {
        entry->seen = false;
        entry->missing = false;
        entry->last_seen_us = 0;
        entry->last_battery = 0;
        entry->last_reason = 0;
        entry->last_rssi = 0;
        entry->last_tamper = false;
        ++s_count;
        ++s_addr_version;
    }

    // Publish Home Assistant MQTT discovery
    mqtt_publish_ha_discovery(mac, name_buf[0] ? name_buf : NULL);

    return ESP_OK;
}

esp_err_t whitelist_add(const uint8_t mac[6]) {
    return whitelist_add_named(mac, "");
}

esp_err_t whitelist_str_add(const char *mac_str) {
    uint8_t mac[6];
    if (!whitelist_parse_mac(mac_str, mac)) {
        return ESP_ERR_INVALID_ARG;
    }
    return whitelist_add(mac);
}

esp_err_t whitelist_remove(const uint8_t mac[6]) {
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }

    int idx = find_entry(mac);
    if (idx < 0 || idx >= MAX_TAGS) {
        return ESP_ERR_NOT_FOUND;
    }

    // Remove from NVS
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    char key_mac[12];  // Increased size for safety
    char key_name[12]; // Increased size for safety
    char key_paired[12];
    char key_batt_cached[12];
    snprintf(key_mac, sizeof(key_mac), "m%02d", idx);
    snprintf(key_name, sizeof(key_name), "n%02d", idx);

    nvs_erase_key(nvs, key_mac);
    nvs_erase_key(nvs, key_name);
    snprintf(key_batt_cached, sizeof(key_batt_cached), "b%02d", idx);
    nvs_erase_key(nvs, key_batt_cached);
    nvs_commit(nvs);
    nvs_close(nvs);

    // Shift remaining entries down
    for (size_t i = idx; i < s_count - 1; i++) {
        s_entries[i] = s_entries[i + 1];
        // Re-persist at new index
        persist_entry((int)i, s_entries[i].mac, s_entries[i].name, s_entries[i].paired, s_entries[i].battery_cached);
    }

    // Clear the last entry in NVS
    err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        snprintf(key_mac, sizeof(key_mac), "m%02d", (int)(s_count - 1));
        snprintf(key_name, sizeof(key_name), "n%02d", (int)(s_count - 1));
        snprintf(key_paired, sizeof(key_paired), "p%02d", (int)(s_count - 1));
        snprintf(key_batt_cached, sizeof(key_batt_cached), "b%02d", (int)(s_count - 1));
        nvs_erase_key(nvs, key_mac);
        nvs_erase_key(nvs, key_name);
        nvs_erase_key(nvs, key_paired);
        nvs_erase_key(nvs, key_batt_cached);
        nvs_commit(nvs);
        nvs_close(nvs);
    }

    s_count--;
    ++s_addr_version;
    return ESP_OK;
}

esp_err_t whitelist_rename(const uint8_t mac[6], const char *new_name) {
    if (!mac || !new_name) {
        return ESP_ERR_INVALID_ARG;
    }

    int idx = find_entry(mac);
    if (idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }

    whitelist_entry_t *entry = &s_entries[idx];

    // Update name in memory
    snprintf(entry->name, sizeof(entry->name), "%.*s", (int)sizeof(entry->name) - 1, new_name);

    // Persist to NVS
    esp_err_t err = persist_entry(idx, mac, entry->name, entry->paired, entry->battery_cached);
    if (err != ESP_OK) {
        return err;
    }

    // Republish MQTT discovery with new name
    mqtt_publish_ha_discovery(mac, entry->name[0] ? entry->name : NULL);

    return ESP_OK;
}

void whitelist_update_observation(const uint8_t mac[6], uint8_t battery, bool tamper, uint8_t reason, int8_t rssi, bool battery_cached) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return;
    }
    whitelist_entry_t *entry = &s_entries[idx];
    entry->seen = true;
    entry->missing = false;
    entry->last_battery = battery;
    entry->last_tamper = tamper;
    entry->last_reason = reason;
    entry->last_rssi = rssi;
    entry->battery_cached = battery_cached;
    entry->last_seen_us = esp_timer_get_time();

    // Submit observation to server with tag name
    server_bridge_submit_observation(mac, entry->name, battery, tamper, reason, rssi, true, entry->battery_cached);
}

void whitelist_touch_seen(const uint8_t mac[6], int8_t rssi) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return;
    }
    whitelist_entry_t *entry = &s_entries[idx];
    if (!entry->seen) {
        return;
    }

    entry->missing = false;
    entry->last_rssi = rssi;
    entry->last_seen_us = esp_timer_get_time();

    server_bridge_submit_observation(
        mac,
        entry->name,
        entry->last_battery,
        entry->last_tamper,
        entry->last_reason,
        rssi,
        true,
        entry->battery_cached
    );
}

static void publish_tag_state(const whitelist_entry_t *entry, bool present) {
    if (!entry) {
        return;
    }

    char topic[128];
    snprintf(topic, sizeof(topic),
             "intellikeep/base/%02X%02X%02X%02X%02X%02X",
             entry->mac[0], entry->mac[1], entry->mac[2],
             entry->mac[3], entry->mac[4], entry->mac[5]);

    int low_battery = (entry->last_battery <= LOW_BATTERY_THRESHOLD) ? 1 : 0;

    char json[256];
    snprintf(json, sizeof(json),
             "{\"battery\":%u,\"tamper\":%u,\"reason\":%u,\"rssi\":%d,\"present\":%u,\"low_battery\":%d,\"battery_cached\":%u}",
             entry->last_battery,
             entry->last_tamper ? 1 : 0,
             entry->last_reason,
             entry->last_rssi,
             present ? 1 : 0,
             low_battery,
             entry->battery_cached ? 1 : 0);

    mqtt_publish_json(topic, json);
}

static void missing_monitor_task(void *param) {
    (void)param;
    while (true) {
        uint64_t now = esp_timer_get_time();
        bool want_boost = false;
        for (size_t i = 0; i < s_count; ++i) {
            whitelist_entry_t *entry = &s_entries[i];
            if (!entry->seen) {
                continue;
            }

            uint64_t age_us = now - entry->last_seen_us;
            if (!entry->missing && age_us >= COEX_BOOST_THRESHOLD_US && age_us < MISSING_THRESHOLD_US) {
                want_boost = true;
            }

            bool is_missing = (now - entry->last_seen_us) >= MISSING_THRESHOLD_US;
            if (is_missing && !entry->missing) {
                entry->missing = true;
                uint64_t age_us = now - entry->last_seen_us;
                ESP_LOGW(TAG,
                         "tag missing: %02X:%02X:%02X:%02X:%02X:%02X age=%.1fs threshold=%.1fs",
                         entry->mac[0], entry->mac[1], entry->mac[2],
                         entry->mac[3], entry->mac[4], entry->mac[5],
                         (double)age_us / 1000000.0,
                         (double)MISSING_THRESHOLD_US / 1000000.0);
                publish_tag_state(entry, false);

                const char *name_ptr = entry->name[0] ? entry->name : NULL;
                esp_err_t err = server_bridge_notify_missing(entry->mac, name_ptr);
                if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                    ESP_LOGW(TAG, "missing notify err=%d", err);
                }
            }
        }
        set_coex_boost(want_boost);
        vTaskDelay(pdMS_TO_TICKS(MISSING_CHECK_INTERVAL_MS));
    }
}

void whitelist_start_monitoring(void) {
    if (s_monitor_started) {
        return;
    }
    s_monitor_started = true;
    ESP_LOGI(TAG, "missing monitor: threshold=%.1fs interval=%dms",
             (double)MISSING_THRESHOLD_US / 1000000.0,
             MISSING_CHECK_INTERVAL_MS);
    BaseType_t rc = xTaskCreate(missing_monitor_task, "missing_mon", 4096, NULL, 4, NULL);
    if (rc != pdPASS) {
        s_monitor_started = false;
        ESP_LOGW(TAG, "missing monitor task create failed (%d)", rc);
    }
}

bool whitelist_needs_handshake(const uint8_t mac[6]) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return true;
    }
    return !s_entries[idx].paired;
}

esp_err_t whitelist_mark_paired(const uint8_t mac[6], bool paired) {
    int idx = find_entry(mac);
    if (idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    whitelist_entry_t *entry = &s_entries[idx];
    entry->paired = paired;
    return persist_entry(idx, entry->mac, entry->name, entry->paired, entry->battery_cached);
}

static void url_decode(char *dst, size_t dst_len, const char *src) {
    size_t di = 0;
    size_t slen = strlen(src);
    for (size_t i = 0; i < slen && di + 1 < dst_len; ++i) {
        char c = src[i];
        if (c == '%' && i + 2 < slen) {
            int hi = src[i + 1];
            int lo = src[i + 2];
            int val;
            if (hi >= '0' && hi <= '9') {
                val = (hi - '0') << 4;
            } else if (hi >= 'A' && hi <= 'F') {
                val = (hi - 'A' + 10) << 4;
            } else if (hi >= 'a' && hi <= 'f') {
                val = (hi - 'a' + 10) << 4;
            } else {
                val = -1;
            }
            if (val >= 0) {
                if (lo >= '0' && lo <= '9') {
                    val |= lo - '0';
                } else if (lo >= 'A' && lo <= 'F') {
                    val |= lo - 'A' + 10;
                } else if (lo >= 'a' && lo <= 'f') {
                    val |= lo - 'a' + 10;
                } else {
                    val = -1;
                }
            }
            if (val >= 0) {
                dst[di++] = (char)val;
                i += 2;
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

// GET /register_tag?mac=AA:BB:...&token=XXXXXXXXXXXX&name=Front%20Door
static esp_err_t register_tag_handler(httpd_req_t *req) {
    size_t len = httpd_req_get_url_query_len(req) + 1;
    if (len > 160) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "query too long");
    }

    char query[160];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing query");
    }

    char mac_str[32] = {0};
    char token[32] = {0};
    if (httpd_query_key_value(query, "mac", mac_str, sizeof(mac_str)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "mac=? missing");
    }
    if (httpd_query_key_value(query, "token", token, sizeof(token)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "token=? missing");
    }
    if (!onboarding_token_consume(token)) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "invalid/expired token");
    }

    uint8_t mac[6];
    if (!whitelist_parse_mac(mac_str, mac)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid mac");
    }

    char name_raw[80] = {0};
    char name_decoded[sizeof(s_entries[0].name)];
    const char *name_ptr = "";
    if (httpd_query_key_value(query, "name", name_raw, sizeof(name_raw)) == ESP_OK) {
        url_decode(name_decoded, sizeof(name_decoded), name_raw);
        name_ptr = name_decoded;
    }

    esp_err_t err = whitelist_add_named(mac, name_ptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add tag (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to store tag");
    }

    // Best-effort sync to cloud (if configured)
    const char *srv_name = (name_ptr && name_ptr[0]) ? name_ptr : NULL;
    esp_err_t srv_err = server_bridge_register_tag(mac, srv_name);
    if (srv_err == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(TAG, "Server bridge not configured yet; tag added locally only");
    } else if (srv_err != ESP_OK) {
        ESP_LOGW(TAG, "Server sync failed (%s); tag is stored locally", esp_err_to_name(srv_err));
    }

    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

esp_err_t whitelist_http_register(httpd_handle_t server) {
    httpd_uri_t u = {
        .uri = "/register_tag",
        .method = HTTP_GET,
        .handler = register_tag_handler,
    };
    return httpd_register_uri_handler(server, &u);
}
