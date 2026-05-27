#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_http_server.h"

typedef struct {
    uint8_t mac[6];
    char name[32];
    bool seen;
    bool missing;
    bool battery_cached;
    bool paired;
    uint8_t last_battery;
    bool last_tamper;
    uint8_t last_reason;
    int8_t last_rssi;
    uint64_t last_seen_us;
} whitelist_entry_t;

void whitelist_init(void);
bool whitelist_contains(const uint8_t mac[6]);
const char *whitelist_get_name(const uint8_t mac[6]);
size_t whitelist_count(void);
const whitelist_entry_t *whitelist_entries(size_t *count);

esp_err_t whitelist_add_named(const uint8_t mac[6], const char *name);
esp_err_t whitelist_add(const uint8_t mac[6]);
esp_err_t whitelist_str_add(const char *mac_str);
esp_err_t whitelist_remove(const uint8_t mac[6]);
esp_err_t whitelist_rename(const uint8_t mac[6], const char *new_name);

void whitelist_update_observation(const uint8_t mac[6], uint8_t battery, bool tamper, uint8_t reason, int8_t rssi, bool battery_cached);
// Update last-seen timestamp and RSSI for an already-known tag without changing
// cached telemetry (battery/tamper/reason). This is used when we hear a tag's
// MAC address but don't receive the IntelliKeep manufacturer payload.
void whitelist_touch_seen(const uint8_t mac[6], int8_t rssi);

bool whitelist_parse_mac(const char *mac_str, uint8_t out[6]);

esp_err_t whitelist_http_register(httpd_handle_t server);

void whitelist_start_monitoring(void);

bool whitelist_needs_handshake(const uint8_t mac[6]);
esp_err_t whitelist_mark_paired(const uint8_t mac[6], bool paired);

// Monotonic counter incremented when the whitelist MAC set changes (add/remove).
// Used by the BLE scanner to refresh controller whitelist filtering.
uint32_t whitelist_addr_version(void);
