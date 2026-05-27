// (moved to components/ble_scanner/ble_scanner.c)
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/ble.h"
#include "nimble/hci_common.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/util/util.h"
#include "whitelist.h"
#include "mqtt_bridge.h"
#include "ble_scanner.h"

static const char *TAG = "BLE";
static const uint16_t COMPANY_ID = 0x1337; // must match tag firmware
#define LOW_BATTERY_THRESHOLD 20
static bool s_scanning = false;
static bool s_warn_no_central = false;
static TaskHandle_t s_scan_supervisor_task = NULL;
static bool s_ble_synced = false;
static uint32_t s_whitelist_version_seen = 0;
static volatile uint32_t s_disc_total = 0;
static volatile uint32_t s_disc_company = 0;
static volatile uint32_t s_disc_whitelisted_any = 0;
static volatile uint32_t s_disc_whitelisted = 0;

static void start_scan(void);
static int scan_cb(struct ble_gap_event *event, void *arg);
static void host_task(void *param);
static void scan_supervisor_task(void *param);

static const uint8_t *find_mfg_data(const uint8_t *adv, uint8_t adv_len, uint8_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    if (!adv || adv_len == 0) {
        return NULL;
    }

    uint8_t idx = 0;
    while (idx < adv_len) {
        uint8_t field_len = adv[idx];
        if (field_len == 0) {
            break;
        }

        uint16_t next = (uint16_t)idx + (uint16_t)field_len + 1u;
        if (next > adv_len) {
            break;
        }

        if (field_len >= 2) {
            uint8_t type = adv[idx + 1];
            if (type == 0xFF) {
                uint8_t data_len = (uint8_t)(field_len - 1u);
                if (out_len) {
                    *out_len = data_len;
                }
                return &adv[idx + 2];
            }
        }

        idx = (uint8_t)next;
    }

    return NULL;
}

static bool stub_is_busy(void) {
    if (!s_warn_no_central) {
        ESP_LOGW(TAG, "central hooks missing; BLE handshake disabled");
        s_warn_no_central = true;
    }
    return false;
}

static void stub_on_scan_stopped(void) {
    if (!s_warn_no_central) {
        ESP_LOGW(TAG, "central hooks missing; resuming scan automatically");
        s_warn_no_central = true;
    }
    start_scan();
}

static void stub_read_battery(const uint8_t mac[6], uint8_t addr_type, const char *tag_name, int8_t rssi) {
    (void)mac;
    (void)addr_type;
    (void)tag_name;
    (void)rssi;
    if (!s_warn_no_central) {
        ESP_LOGW(TAG, "central hooks missing; skipping GATT follow-up");
        s_warn_no_central = true;
    }
}

static ble_scanner_hooks_t s_hooks = {
    .is_busy = stub_is_busy,
    .on_scan_stopped = stub_on_scan_stopped,
    .read_battery = stub_read_battery,
};

static void host_task(void *param) { nimble_port_run(); }

static bool configure_controller_whitelist(void) {
    size_t count = 0;
    const whitelist_entry_t *entries = whitelist_entries(&count);
    if (entries == NULL || count == 0) {
        return false;
    }

    if (count > 32) {
        count = 32;
    }

    ble_addr_t addrs[32] = {0};
    for (size_t i = 0; i < count; ++i) {
        addrs[i].type = BLE_ADDR_PUBLIC;
        for (size_t j = 0; j < 6; ++j) {
            addrs[i].val[j] = entries[i].mac[5 - j];
        }
    }

    int rc = ble_gap_wl_set(addrs, (uint8_t)count);
    if (rc != 0) {
        ESP_LOGW(TAG, "controller whitelist set rc=%d; scanning without WL filter", rc);
        return false;
    }

    ESP_LOGI(TAG, "controller whitelist set (%u entries)", (unsigned)count);
    return true;
}

static void scan_supervisor_task(void *param) {
    (void)param;
    TickType_t last_stats_tick = xTaskGetTickCount();
    uint32_t last_disc_total = 0;
    uint32_t last_disc_company = 0;
    uint32_t last_disc_whitelisted_any = 0;
    uint32_t last_disc_whitelisted = 0;
    while (true) {
        if (s_ble_synced) {
            uint32_t wl_version = whitelist_addr_version();
            if (wl_version != s_whitelist_version_seen) {
                s_whitelist_version_seen = wl_version;
                if (s_scanning) {
                    int rc = ble_gap_disc_cancel();
                    if (rc != 0 && rc != BLE_HS_EALREADY) {
                        ESP_LOGW(TAG, "scan cancel for whitelist refresh rc=%d", rc);
                    } else {
                        ESP_LOGI(TAG, "whitelist changed; restarting scan");
                    }
                }
            }

            if (!s_scanning) {
                bool busy = s_hooks.is_busy && s_hooks.is_busy();
                if (!busy) {
                    start_scan();
                }
            }

            TickType_t now = xTaskGetTickCount();
            if ((now - last_stats_tick) >= pdMS_TO_TICKS(30000)) {
                uint32_t disc_total = s_disc_total;
                uint32_t disc_company = s_disc_company;
                uint32_t disc_whitelisted_any = s_disc_whitelisted_any;
                uint32_t disc_whitelisted = s_disc_whitelisted;
                ESP_LOGI(TAG,
                         "scan stats: disc=%u(+%u) company=%u(+%u) wl_any=%u(+%u) wl_mfg=%u(+%u)",
                         (unsigned)disc_total,
                         (unsigned)(disc_total - last_disc_total),
                         (unsigned)disc_company,
                         (unsigned)(disc_company - last_disc_company),
                         (unsigned)disc_whitelisted_any,
                         (unsigned)(disc_whitelisted_any - last_disc_whitelisted_any),
                         (unsigned)disc_whitelisted,
                         (unsigned)(disc_whitelisted - last_disc_whitelisted));
                last_disc_total = disc_total;
                last_disc_company = disc_company;
                last_disc_whitelisted_any = disc_whitelisted_any;
                last_disc_whitelisted = disc_whitelisted;
                last_stats_tick = now;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void start_scan(void){
    if (!s_ble_synced) {
        return;
    }
    if (s_scanning) {
        return;
    }
    uint8_t own_addr_type = BLE_OWN_ADDR_PUBLIC;
    int infer_rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (infer_rc != 0) {
        ESP_LOGW(TAG, "ble_hs_id_infer_auto rc=%d; using public address", infer_rc);
        own_addr_type = BLE_OWN_ADDR_PUBLIC;
    }

    struct ble_gap_disc_params p = {0};
    // Passive scan: we only need the advertisement payload and want to avoid
    // sending scan requests (which burns airtime and can hurt coexistence).
    p.passive = 1;
    // Continuous scanning (window == interval) to maximize the chance of
    // catching very short advertising bursts from deep-sleep tags.
    p.itvl = 0x0010;   // 16 x 0.625ms = 10ms interval
    p.window = 0x0010; // same as interval to keep scan continuously on
    bool controller_wl_ok = configure_controller_whitelist();
    if (controller_wl_ok) {
        // Reduce scan callback/event load by only reporting whitelisted devices
        // at the controller level. This is critical when tags only advertise for
        // very short windows and the RF environment is noisy.
        p.filter_policy = 1;
    }

    uint32_t itvl_us = (uint32_t)p.itvl * 625u;
    uint32_t window_us = (uint32_t)p.window * 625u;
    ESP_LOGI(TAG,
             "scan start: passive=%u filter_policy=%u itvl=%uus window=%uus",
             p.passive,
             p.filter_policy,
             (unsigned)itvl_us,
             (unsigned)window_us);

    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &p, scan_cb, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "scan start rc=%d", rc);
    } else {
        s_scanning = true;
    }
}

static void parse_mfg(const uint8_t *data, uint8_t len, int8_t rssi, const uint8_t mac[6], uint8_t addr_type){
    if (len < 5) return;

    uint16_t cid = (uint16_t)data[1] << 8 | data[0];
    if (cid != COMPANY_ID) return;

    uint8_t battery_pct = data[2];
    uint8_t flags = data[3];
    uint8_t reason = data[4];
    int low_battery = (battery_pct <= LOW_BATTERY_THRESHOLD) ? 1 : 0;
    bool battery_cached = (flags & 0x02) != 0;

    bool known = whitelist_contains(mac);
    if (!known) {
        ESP_LOGI(TAG,
                 "adv ignored (not whitelisted): mac=%02X:%02X:%02X:%02X:%02X:%02X type=%u batt=%u tamper=%u reason=%u rssi=%d",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 addr_type,
                 battery_pct,
                 (flags & 1u) ? 1 : 0,
                 reason,
                 rssi);
        return;
    }
    s_disc_whitelisted++;

    char topic[128];
    snprintf(topic, sizeof(topic),
             "intellikeep/base/%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    char json[256];
    snprintf(json, sizeof(json),
             "{\"battery\":%u,\"tamper\":%u,\"reason\":%u,\"rssi\":%d,\"present\":1,\"low_battery\":%d}",
             battery_pct, (flags & 1u), reason, rssi, low_battery);
    mqtt_publish_json(topic, json);

    whitelist_update_observation(mac, battery_pct, (flags & 1u) != 0, reason, rssi, battery_cached);

    ESP_LOGI(TAG, "adv: mac=%02X:%02X:%02X:%02X:%02X:%02X type=%u batt=%u tamper=%u reason=%u rssi=%d",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             addr_type,
             battery_pct, (flags & 1u), reason, rssi);

    bool needs_handshake = whitelist_needs_handshake(mac);
    if (!needs_handshake) {
        ESP_LOGI(TAG, "adv matched whitelist but tag already paired; skipping central");
    } else if (s_hooks.is_busy && s_hooks.is_busy()) {
        ESP_LOGD(TAG, "adv skipped (central busy)");
    } else {
        ESP_LOGI(TAG, "adv matched whitelist, scheduling central read");
        if (s_hooks.read_battery) {
            const char *tag_name = whitelist_get_name(mac);
            s_hooks.read_battery(mac, addr_type, tag_name, rssi);
        }
    }
}


static int scan_cb(struct ble_gap_event *event, void *arg){
    if (event->type == BLE_GAP_EVENT_DISC){
        const struct ble_gap_disc_desc *d = &event->disc;
        s_disc_total++;

        uint8_t mac[6];
        for (int i = 0; i < 6; ++i) {
            mac[i] = d->addr.val[5 - i];
        }

        bool known = whitelist_contains(mac);
        if (known) {
            s_disc_whitelisted_any++;
        }

        bool processed_mfg = false;
        uint8_t mfg_len = 0;
        const uint8_t *mfg = find_mfg_data(d->data, d->length_data, &mfg_len);
        if (mfg && mfg_len >= 2) {
            uint16_t cid = (uint16_t)mfg[1] << 8 | mfg[0];
            if (cid == COMPANY_ID) {
                s_disc_company++;
                if (known) {
                    if (mfg_len >= 5) {
                        parse_mfg(mfg, mfg_len, d->rssi, mac, d->addr.type);
                        processed_mfg = true;
                    }
                }
            }
        }

        // If we heard a whitelisted tag's MAC but didn't get our manufacturer
        // payload, still refresh its last-seen to avoid false missing alerts.
        if (known && !processed_mfg) {
            whitelist_touch_seen(mac, d->rssi);
        }
    } else if (event->type == BLE_GAP_EVENT_DISC_COMPLETE){
        ESP_LOGI(TAG, "scan stopped event");
        s_scanning = false;
        if (s_hooks.on_scan_stopped) {
            s_hooks.on_scan_stopped();
        }
        bool busy = s_hooks.is_busy && s_hooks.is_busy();
        ESP_LOGI(TAG, "scan stopped; is_busy=%d", busy);
        if (!busy) {
            start_scan();
        }
    }
    return 0;
}

static void on_sync(void){
    s_ble_synced = true;
    start_scan();
}

void ble_scanner_start(void){
    nimble_port_init();
    ble_hs_cfg.reset_cb = NULL;
    ble_hs_cfg.sync_cb = on_sync;
    nimble_port_freertos_init(host_task);

    if (s_scan_supervisor_task == NULL) {
        // Supervisor does logging + scan restarts; give it ample stack to avoid
        // printf/logging-related overflows.
        BaseType_t rc = xTaskCreate(scan_supervisor_task, "ble_scan_sup", 4096, NULL, 3, &s_scan_supervisor_task);
        if (rc != pdPASS) {
            ESP_LOGW(TAG, "scan supervisor task create failed (%d)", (int)rc);
            s_scan_supervisor_task = NULL;
        }
    }
}

void ble_scanner_central_cleared(void) {
    ESP_LOGI(TAG, "central cleared; s_scanning=%d", s_scanning);
    // Force s_scanning to false and restart scan
    // The scan was cancelled when central connected, so we know it's safe to restart
    s_scanning = false;
    start_scan();
}

void ble_scanner_set_hooks(const ble_scanner_hooks_t *hooks) {
    if (hooks) {
        s_hooks = *hooks;
        s_warn_no_central = false;
    } else {
        s_hooks.is_busy = stub_is_busy;
        s_hooks.on_scan_stopped = stub_on_scan_stopped;
        s_hooks.read_battery = stub_read_battery;
        s_warn_no_central = false;
    }
}
