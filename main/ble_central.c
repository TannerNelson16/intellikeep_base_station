// main/ble_central.c
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <limits.h>
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "ble_scanner.h"
#include "server_bridge.h"
#include "whitelist.h"

static const char *TAG = "BLECEN";

/* One-shot state */
static volatile bool s_busy = false;
static uint8_t  s_peer_mac[6];
static uint8_t  s_peer_addr_le[6];
static char     s_peer_tag_name[32];
static uint16_t s_conn = 0;
static uint16_t s_ack_svc_start = 0, s_ack_svc_end = 0;
static uint16_t s_ack_val_handle = 0;
static bool     s_need_connect = false;
static bool     s_ack_sent = false;
static bool     s_ack_pending = false;
static uint8_t  s_retry_budget = 0;
static uint8_t  s_peer_type = BLE_ADDR_PUBLIC;
static int8_t   s_pending_rssi = INT8_MIN;

typedef struct {
    uint8_t mac[6];
    char tag_name[sizeof(s_peer_tag_name)];
} out_of_range_alert_t;

#define ACK_CHAR_UUID16 0xFFF1
#define ACK_SVC_UUID16  0xFFF0
#define CONNECT_RETRY_LIMIT 2  // additional connection attempts after the first failure
#define CONNECT_TIMEOUT_MS 5000
#define OUT_OF_RANGE_RSSI_THRESHOLD (-100)

/* Fwds */
static int on_gap(struct ble_gap_event *ev, void *arg);
static void start_ack_discovery(void);
static void start_connection(void);
static int on_ack_svc_discovered(uint16_t conn_handle,
                                 const struct ble_gatt_error *error,
                                 const struct ble_gatt_svc *svc,
                                 void *arg);
static int on_ack_chr_discovered(uint16_t conn_handle,
                                 const struct ble_gatt_error *error,
                                 const struct ble_gatt_chr *chr,
                                 void *arg);
static int on_ack_write(uint16_t conn_handle,
                        const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr,
                        void *arg);
static void maybe_send_ack(void);
static void notify_idle(void);
static void ensure_log_level(void);
static void finish_session(bool force);
static void schedule_out_of_range_alert(void);
void ble_central_init(void);
void ble_central_read_battery(const uint8_t mac[6], uint8_t addr_type, const char *tag_name, int8_t rssi);

static void ensure_log_level(void) {
    static bool s_log_level_set = false;
    if (!s_log_level_set) {
        esp_log_level_set(TAG, ESP_LOG_INFO);
        s_log_level_set = true;
    }
}

static void reset_state(void) {
    s_busy = false;
    s_conn = 0;
    s_ack_svc_start = s_ack_svc_end = 0;
    s_ack_val_handle = 0;
    s_need_connect = false;
    s_ack_sent = false;
    s_ack_pending = false;
    s_retry_budget = 0;
    memset(s_peer_mac, 0, sizeof(s_peer_mac));
    memset(s_peer_addr_le, 0, sizeof(s_peer_addr_le));
    s_pending_rssi = INT8_MIN;
    memset(s_peer_tag_name, 0, sizeof(s_peer_tag_name));
    notify_idle();
}

static void start_ack_discovery(void) {
    s_ack_svc_start = s_ack_svc_end = 0;
    s_ack_val_handle = 0;
    s_ack_sent = false;

    int rc = ble_gattc_disc_svc_by_uuid(s_conn, BLE_UUID16_DECLARE(ACK_SVC_UUID16),
                                        on_ack_svc_discovered, NULL);
    if (rc != 0) {
        if (s_busy) {
            ESP_LOGW(TAG, "ack svc disc rc=%d", rc);
        }
        finish_session(true);
    }
}

static int on_ack_svc_discovered(uint16_t conn_handle,
                                 const struct ble_gatt_error *error,
                                 const struct ble_gatt_svc *svc,
                                 void *arg)
{
    (void)arg;

    if (error->status == 0 && svc) {
        s_ack_svc_start = svc->start_handle;
        s_ack_svc_end = svc->end_handle;

        int rc = ble_gattc_disc_all_chrs(conn_handle,
                                         s_ack_svc_start,
                                         s_ack_svc_end,
                                         on_ack_chr_discovered,
                                         NULL);
        if (rc != 0) {
            ESP_LOGW(TAG, "ack chr disc rc=%d", rc);
            finish_session(true);
        }
        return 0;
    }

    // BLE_HS_EDONE (14) means discovery completed successfully - this is normal
    if (error->status == BLE_HS_EDONE) {
        return 0;
    }

    if (s_busy && error->status != BLE_HS_ENOTCONN) {
        ESP_LOGW(TAG, "ack svc disc err=%d", error->status);
    }
    finish_session(true);
    return 0;
}

static int on_ack_chr_discovered(uint16_t conn_handle,
                                 const struct ble_gatt_error *error,
                                 const struct ble_gatt_chr *chr,
                                 void *arg)
{
    (void)arg;
    (void)conn_handle;

    if (error->status == 0 && chr) {
        if (chr->uuid.u.type == BLE_UUID_TYPE_16 &&
            ble_uuid_u16(&chr->uuid.u) == ACK_CHAR_UUID16) {
            s_ack_val_handle = chr->val_handle;
            ESP_LOGI(TAG, "ACK characteristic handle=0x%04X", s_ack_val_handle);
            maybe_send_ack();
        }
        return 0;
    }

    // BLE_HS_EDONE (14) means discovery completed successfully - this is normal
    if (error->status == BLE_HS_EDONE) {
        // Discovery complete, proceed with ACK if we found the characteristic
        // Only handle if we're still in an active session (not already disconnecting)
        if (s_ack_val_handle != 0) {
            maybe_send_ack();
        } else if (s_busy && s_conn != 0) {
            // Only report error if session is still active
            ESP_LOGW(TAG, "ACK characteristic not found");
            finish_session(true);
        }
        return 0;
    }

    if (s_busy && error->status != BLE_HS_ETIMEOUT && error->status != BLE_HS_ENOTCONN) {
        ESP_LOGW(TAG, "ack chr disc err=%d", error->status);
    }
    finish_session(true);
    return 0;
}

static void maybe_send_ack(void) {
    if (!s_conn || !s_ack_val_handle) {
        return;
    }

    if (s_ack_sent || s_ack_pending) {
        return;
    }

    uint8_t ack = 0x01;
    s_ack_pending = true;
    int rc = ble_gattc_write_flat(s_conn, s_ack_val_handle, &ack, sizeof(ack),
                                  on_ack_write, NULL);
    if (rc != 0) {
        s_ack_pending = false;
        ESP_LOGE(TAG, "ack write rc=%d", rc);
        finish_session(true);
    }
}

static int on_ack_write(uint16_t conn_handle,
                        const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr,
                        void *arg)
{
    (void)conn_handle;
    (void)attr;
    (void)arg;

    if (error->status == 0) {
        s_ack_sent = true;
        s_ack_pending = false;
        ESP_LOGI(TAG, "Sent ACK to tag, waiting 100ms before disconnect");
        esp_err_t err = whitelist_mark_paired(s_peer_mac, true);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "failed to mark tag paired (%d)", err);
        }
        // Give the tag time to process the ACK before disconnecting
        vTaskDelay(pdMS_TO_TICKS(100));
        finish_session(false);
    } else {
        s_ack_pending = false;
        ESP_LOGW(TAG, "ACK write err=%d", error->status);
        finish_session(true);
    }
    return 0;
}

static void notify_idle(void) {
    if (!s_busy) {
        ble_scanner_central_cleared();
    }
}

static void out_of_range_alert_task(void *param) {
    out_of_range_alert_t *ctx = (out_of_range_alert_t *)param;
    const char *name_ptr = (ctx->tag_name[0] != '\0') ? ctx->tag_name : NULL;
    esp_err_t err = server_bridge_notify_out_of_range(ctx->mac, name_ptr);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "server alert err=%d", err);
    }
    free(ctx);
    vTaskDelete(NULL);
}

static bool should_report_out_of_range(void) {
    return s_pending_rssi >= OUT_OF_RANGE_RSSI_THRESHOLD;
}

static void schedule_out_of_range_alert(void) {
    if (!should_report_out_of_range()) {
        ESP_LOGI(TAG, "suppressed out-of-range alert (RSSI=%d below threshold)", s_pending_rssi);
        return;
    }
    out_of_range_alert_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        ESP_LOGW(TAG, "no mem for out_of_range alert");
        return;
    }
    memcpy(ctx->mac, s_peer_mac, sizeof(ctx->mac));
    memcpy(ctx->tag_name, s_peer_tag_name, sizeof(ctx->tag_name));

    BaseType_t rc = xTaskCreate(out_of_range_alert_task, "or_alert", 4096, ctx, 4, NULL);
    if (rc != pdPASS) {
        ESP_LOGW(TAG, "or_alert task create failed (%d)", rc);
        free(ctx);
    }
}

static void finish_session(bool force) {
    if (!s_busy) {
        ESP_LOGD(TAG, "finish_session called but not busy");
        return;
    }

    if (!force && s_ack_pending) {
        ESP_LOGD(TAG, "finish_session deferred; ack pending");
        return;
    }

    uint16_t conn_to_close = s_conn;
    bool disconnect_requested = conn_to_close != 0;

    ESP_LOGI(TAG, "finish_session: disconnect_requested=%d s_conn=%u", disconnect_requested, s_conn);

    if (disconnect_requested) {
        // Clear state but keep s_busy and s_conn set for disconnect event handler
        // This prevents scanner from restarting prematurely
        s_ack_svc_start = s_ack_svc_end = 0;
        s_ack_val_handle = 0;
        s_need_connect = false;
        s_ack_sent = false;
        s_ack_pending = false;
        s_retry_budget = 0;
        memset(s_peer_mac, 0, sizeof(s_peer_mac));
        memset(s_peer_addr_le, 0, sizeof(s_peer_addr_le));

        // Initiate disconnect; notify_idle() will be called from disconnect event
        ESP_LOGI(TAG, "calling ble_gap_terminate");
        int rc = ble_gap_terminate(conn_to_close, BLE_ERR_REM_USER_CONN_TERM);
        ESP_LOGI(TAG, "ble_gap_terminate returned rc=%d", rc);
        if (rc != 0) {
            // If terminate failed, we're already disconnected, so clean up now
            if (rc == BLE_HS_ENOTCONN) {
                ESP_LOGI(TAG, "already disconnected, cleaning up now");
                s_busy = false;
                s_conn = 0;
                notify_idle();
            }
        }
    } else {
        // No active connection, just reset and notify
        ESP_LOGI(TAG, "no connection, calling reset_state");
        reset_state();
        int rc = ble_gap_conn_cancel();
        if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
            ESP_LOGD(TAG, "conn cancel rc=%d", rc);
        }
    }
}

bool ble_central_is_busy(void) {
    return s_busy;
}

static void start_connection(void) {
    if (!s_busy || !s_need_connect || s_conn != 0) {
        ESP_LOGD(TAG, "start_connection skipped busy=%d need=%d conn=%u",
                 s_busy, s_need_connect, s_conn);
        return;
    }

    ensure_log_level();

    uint8_t own_addr_type;
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto rc=%d", rc);
        reset_state();
        return;
    }

    ble_addr_t peer = {0};
    memcpy(peer.val, s_peer_addr_le, 6);
    peer.type = s_peer_type;

    rc = ble_gap_connect(own_addr_type, &peer, CONNECT_TIMEOUT_MS, NULL, on_gap, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_connect rc=%d", rc);
        // Keep need_connect true so we retry when scan actually stops.
        return;
    }

    s_need_connect = false;
    ESP_LOGI(TAG, "connecting to %02X:%02X:%02X:%02X:%02X:%02X",
             s_peer_mac[0], s_peer_mac[1], s_peer_mac[2],
             s_peer_mac[3], s_peer_mac[4], s_peer_mac[5]);
}

void ble_central_on_scan_stopped(void) {
    ESP_LOGD(TAG, "scan stopped callback");
    start_connection();
}

void ble_central_init(void) {
    ble_scanner_hooks_t hooks = {
        .is_busy = ble_central_is_busy,
        .on_scan_stopped = ble_central_on_scan_stopped,
        .read_battery = ble_central_read_battery,
    };
    ble_scanner_set_hooks(&hooks);
}

/* GAP */
static int on_gap(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            ESP_LOGI(TAG, "connected (handle=%u)", s_conn);
            s_ack_svc_start = s_ack_svc_end = 0;
            s_ack_val_handle = 0;
            s_ack_sent = false;
            start_ack_discovery();
        } else {
            uint8_t remaining = s_retry_budget;
            if (remaining > 0) {
                ESP_LOGW(TAG, "connect failed rc=%d (retries left=%u)",
                         ev->connect.status, remaining);
                s_need_connect = true;
                s_retry_budget = remaining - 1;
                start_connection();
            } else {
                ESP_LOGW(TAG, "connect failed rc=%d; giving up",
                         ev->connect.status);
                // Notify server that tag is out of range
                schedule_out_of_range_alert();
                reset_state();
            }
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected reason=%d (s_conn=%u s_busy=%d)", ev->disconnect.reason, s_conn, s_busy);
        // Disconnect completed - clear busy state and notify scanner
        if (s_conn != 0 || s_busy) {
            s_busy = false;
            s_conn = 0;
            ESP_LOGI(TAG, "calling notify_idle from disconnect");
            notify_idle();
        } else {
            ESP_LOGW(TAG, "disconnect event but already cleaned up");
        }
        break;

    default:
        break;
    }
    return 0;
}

/* Read callback */
/* Public entry — called by ble_scanner when a whitelisted tag pings */
void ble_central_read_battery(const uint8_t mac[6], uint8_t addr_type, const char *tag_name, int8_t rssi) {
    if (s_busy) {
        ESP_LOGW(TAG, "busy; skip new request");
        return;
    }
    s_busy = true;
    s_pending_rssi = rssi;
    memcpy(s_peer_mac, mac, 6);
    for (int i = 0; i < 6; ++i) {
        s_peer_addr_le[i] = mac[5 - i];
    }
    // Store tag name if provided
    if (tag_name && tag_name[0] != '\0') {
        snprintf(s_peer_tag_name, sizeof(s_peer_tag_name), "%s", tag_name);
    } else {
        s_peer_tag_name[0] = '\0';
    }
    s_peer_type = addr_type;
    s_need_connect = true;
    s_ack_sent = false;
    s_retry_budget = CONNECT_RETRY_LIMIT;

    ensure_log_level();

    ESP_LOGI(TAG, "request battery/ack for %02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    int cancel_rc = ble_gap_disc_cancel();
    if (cancel_rc == BLE_HS_EALREADY) {
        ESP_LOGI(TAG, "scan already stopped");
        start_connection();
    } else if (cancel_rc == 0) {
        ESP_LOGI(TAG, "scan cancel requested");
        start_connection();
    } else if (cancel_rc != 0) {
        ESP_LOGW(TAG, "disc cancel rc=%d", cancel_rc);
        start_connection();
    }
}
