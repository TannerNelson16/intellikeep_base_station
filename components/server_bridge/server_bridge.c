#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_http_client.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "server_bridge.h"
#include "whitelist.h"

// Extern declaration for triggering AP mode from main.c
extern void trigger_ap_mode(void);
extern void trigger_factory_reset(void);

#define NVS_NS "ikcfg"
#define KEY_API_KEY "srv_key"

#define HARDCODED_SERVER_URL "https://intellikeep.net"
#define HEARTBEAT_INTERVAL_MS (60 * 1000)  // 60 seconds
#define HEARTBEAT_JITTER_MS 5000
#define HEARTBEAT_TASK_STACK_SIZE (8 * 1024)  // 8KB stack for HTTPS
// Observations are reported from BLE scan callbacks; do not block those paths.
// Instead, coalesce per-tag updates and upload in a background task.
#define OBSERVATION_TASK_STACK_SIZE (8 * 1024)  // 8KB stack for HTTPS
#define OBSERVATION_COALESCE_DELAY_MS 200
#define OBSERVATION_BACKOFF_MIN_MS 1000
#define OBSERVATION_BACKOFF_MAX_MS 30000

static const char *TAG = "SERVER";
static bool s_configured = false;
static bool s_connected = false;

static char s_api_key[128];
static char s_base_name_cached[32];
static esp_timer_handle_t s_heartbeat_timer = NULL;
static TaskHandle_t s_heartbeat_task = NULL;
static volatile bool s_heartbeat_pending = false;

static void sync_tags_from_server(cJSON *tags_array);
static void format_mac(const uint8_t mac[6], char *buf, size_t len);
static esp_err_t http_post_json(const char *endpoint, const char *json_payload);

static SemaphoreHandle_t s_http_mutex = NULL;

enum { OBSERVATION_TAG_NAME_LEN = sizeof(((whitelist_entry_t *)0)->name) };
enum { OBSERVATION_SLOT_COUNT = 32 };

typedef struct {
    bool in_use;
    bool pending;
    uint32_t version;
    uint8_t mac[6];
    char tag_name[OBSERVATION_TAG_NAME_LEN];
    uint8_t battery;
    bool tamper;
    uint8_t reason;
    int8_t rssi;
    bool present;
    bool battery_cached;
} observation_slot_t;

static portMUX_TYPE s_observation_lock = portMUX_INITIALIZER_UNLOCKED;
static observation_slot_t s_observation_slots[OBSERVATION_SLOT_COUNT];
static TaskHandle_t s_observation_task = NULL;
static void observation_task(void *arg);

static void load_base_name_cache_from_nvs(void) {
    s_base_name_cached[0] = '\0';

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        return;
    }

    size_t len = sizeof(s_base_name_cached);
    err = nvs_get_str(nvs, "base_name", s_base_name_cached, &len);
    nvs_close(nvs);

    if (err != ESP_OK || s_base_name_cached[0] == '\0') {
        s_base_name_cached[0] = '\0';
    }
}

static void sync_base_name_if_changed(const char *base_name) {
    if (!base_name || base_name[0] == '\0') {
        return;
    }

    if (strncmp(base_name, s_base_name_cached, sizeof(s_base_name_cached)) == 0) {
        return;
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open NVS to sync base name (%s)", esp_err_to_name(err));
        return;
    }

    err = nvs_set_str(nvs, "base_name", base_name);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to sync base name (%s)", esp_err_to_name(err));
        return;
    }

    snprintf(s_base_name_cached, sizeof(s_base_name_cached), "%.*s",
             (int)sizeof(s_base_name_cached) - 1, base_name);
    ESP_LOGI(TAG, "Base name synced: %s", s_base_name_cached);
}

static esp_err_t load_config_from_nvs(void) {
    memset(s_api_key, 0, sizeof(s_api_key));
    s_configured = false;

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open NVS (%s)", esp_err_to_name(err));
        return err;
    }

    size_t len = sizeof(s_api_key);
    err = nvs_get_str(nvs, KEY_API_KEY, s_api_key, &len);
    if (err != ESP_OK) {
        nvs_close(nvs);
        ESP_LOGI(TAG, "API key not configured (err=%s)", esp_err_to_name(err));
        return ESP_OK;
    }
    if (s_api_key[0] == '\0') {
        nvs_close(nvs);
        ESP_LOGI(TAG, "API key is empty string");
        return ESP_OK;
    }

    nvs_close(nvs);
    s_configured = true;
    ESP_LOGI(TAG, "Server bridge configured: %s (key=%.10s...)", HARDCODED_SERVER_URL, s_api_key);
    return ESP_OK;
}

// Heartbeat task runs in its own task with larger stack for HTTPS
static void heartbeat_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "Heartbeat task started");

    bool first = true;
    while (true) {
        // Wait for signal to run heartbeat
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        if (!s_configured) {
            ESP_LOGW(TAG, "Heartbeat skipped - bridge not configured");
            continue;
        }

        if (!first) {
            uint32_t jitter_ms = esp_random() % HEARTBEAT_JITTER_MS;
            if (jitter_ms) {
                vTaskDelay(pdMS_TO_TICKS(jitter_ms));
            }
        }
        first = false;

        ESP_LOGI(TAG, "Running heartbeat...");
        esp_err_t err = server_bridge_heartbeat();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Heartbeat failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Heartbeat completed successfully");
        }
    }
}

static void heartbeat_timer_callback(void *arg) {
    (void)arg;
    ESP_LOGD(TAG, "Heartbeat timer fired, signaling task...");
    if (s_heartbeat_task != NULL) {
        xTaskNotifyGive(s_heartbeat_task);
    }
}

static void http_lock(void) {
    if (s_http_mutex) {
        xSemaphoreTake(s_http_mutex, portMAX_DELAY);
    }
}

static void http_unlock(void) {
    if (s_http_mutex) {
        xSemaphoreGive(s_http_mutex);
    }
}

typedef struct {
    uint8_t mac[6];
    char tag_name[OBSERVATION_TAG_NAME_LEN];
    uint8_t battery;
    bool tamper;
    uint8_t reason;
    int8_t rssi;
    bool present;
    bool battery_cached;
} observation_snapshot_t;

static size_t snapshot_pending_observations(
    observation_snapshot_t *items,
    uint8_t *slot_indexes,
    uint32_t *versions,
    size_t max_items
) {
    size_t count = 0;
    portENTER_CRITICAL(&s_observation_lock);
    for (int i = 0; i < OBSERVATION_SLOT_COUNT && count < max_items; ++i) {
        observation_slot_t *slot = &s_observation_slots[i];
        if (!slot->in_use || !slot->pending) {
            continue;
        }
        memcpy(items[count].mac, slot->mac, sizeof(items[count].mac));
        memcpy(items[count].tag_name, slot->tag_name, sizeof(items[count].tag_name));
        items[count].battery = slot->battery;
        items[count].tamper = slot->tamper;
        items[count].reason = slot->reason;
        items[count].rssi = slot->rssi;
        items[count].present = slot->present;
        items[count].battery_cached = slot->battery_cached;
        slot_indexes[count] = (uint8_t)i;
        versions[count] = slot->version;
        ++count;
    }
    portEXIT_CRITICAL(&s_observation_lock);
    return count;
}

static esp_err_t post_observation_batch(const observation_snapshot_t *items, size_t count) {
    if (!items || count == 0) {
        return ESP_OK;
    }

    cJSON *array = cJSON_CreateArray();
    if (!array) {
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < count; ++i) {
        const observation_snapshot_t *item = &items[i];
        cJSON *obj = cJSON_CreateObject();
        if (!obj) {
            cJSON_Delete(array);
            return ESP_ERR_NO_MEM;
        }

        char mac_str[18];
        format_mac(item->mac, mac_str, sizeof(mac_str));
        cJSON_AddStringToObject(obj, "mac_address", mac_str);
        if (item->tag_name[0] != '\0') {
            cJSON_AddStringToObject(obj, "tag_name", item->tag_name);
        }

        cJSON_AddNumberToObject(obj, "battery", item->battery);
        cJSON_AddBoolToObject(obj, "tamper", item->tamper);
        cJSON_AddNumberToObject(obj, "reason", item->reason);
        cJSON_AddNumberToObject(obj, "rssi", item->rssi);
        cJSON_AddBoolToObject(obj, "present", item->present);
        cJSON_AddBoolToObject(obj, "battery_cached", item->battery_cached);

        cJSON_AddItemToArray(array, obj);
    }

    char *json_str = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = http_post_json("/api/v1/observations", json_str);
    free(json_str);
    return err;
}

static void observation_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "Observation task started");

    uint32_t backoff_ms = 0;
    while (true) {
        TickType_t wait_ticks = portMAX_DELAY;
        if (backoff_ms > 0) {
            wait_ticks = pdMS_TO_TICKS(backoff_ms);
        }
        ulTaskNotifyTake(pdTRUE, wait_ticks);

        if (!s_configured) {
            continue;
        }

        if (backoff_ms == 0) {
            vTaskDelay(pdMS_TO_TICKS(OBSERVATION_COALESCE_DELAY_MS));
        }

        while (true) {
            observation_snapshot_t items[OBSERVATION_SLOT_COUNT];
            uint8_t slot_indexes[OBSERVATION_SLOT_COUNT];
            uint32_t versions[OBSERVATION_SLOT_COUNT];
            size_t count = snapshot_pending_observations(
                items,
                slot_indexes,
                versions,
                OBSERVATION_SLOT_COUNT
            );
            if (count == 0) {
                backoff_ms = 0;
                break;
            }

            esp_err_t err = post_observation_batch(items, count);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_observation_lock);
                for (size_t i = 0; i < count; ++i) {
                    observation_slot_t *slot = &s_observation_slots[slot_indexes[i]];
                    if (slot->in_use && slot->pending && slot->version == versions[i]) {
                        slot->pending = false;
                    }
                }
                portEXIT_CRITICAL(&s_observation_lock);

                backoff_ms = 0;
                continue;
            }

            backoff_ms = backoff_ms == 0 ? OBSERVATION_BACKOFF_MIN_MS : backoff_ms * 2;
            if (backoff_ms > OBSERVATION_BACKOFF_MAX_MS) {
                backoff_ms = OBSERVATION_BACKOFF_MAX_MS;
            }
            ESP_LOGW(TAG, "Observation upload failed (%s); retrying in %ums",
                     esp_err_to_name(err), (unsigned)backoff_ms);
            break;
        }
    }
}

static esp_err_t attempt_self_registration(void) {
    ESP_LOGI(TAG, "Attempting self-registration with server...");

    // Load credentials from NVS
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS for registration");
        return err;
    }

    char username[64] = {0};
    char password[64] = {0};
    char base_name[32] = {0};
    size_t len;

    len = sizeof(username);
    err = nvs_get_str(nvs, "app_user", username, &len);
    if (err != ESP_OK) {
        nvs_close(nvs);
        ESP_LOGE(TAG, "Username not found in NVS");
        return err;
    }

    len = sizeof(password);
    err = nvs_get_str(nvs, "app_upass", password, &len);
    if (err != ESP_OK) {
        nvs_close(nvs);
        ESP_LOGE(TAG, "Password not found in NVS");
        return err;
    }

    len = sizeof(base_name);
    err = nvs_get_str(nvs, "base_name", base_name, &len);
    if (err != ESP_OK) {
        nvs_close(nvs);
        ESP_LOGE(TAG, "Base name not found in NVS");
        return err;
    }
    nvs_close(nvs);

    // Get MAC address
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // Build JSON payload
    char json[512];
    snprintf(json, sizeof(json),
             "{\"username\":\"%s\",\"password\":\"%s\",\"base_name\":\"%s\",\"mac_address\":\"%s\"}",
             username, password, base_name, mac_str);

    // Make HTTPS POST request using open/write/read pattern to capture response
    char url[256];
    snprintf(url, sizeof(url), "%s/api/v1/bases/register", HARDCODED_SERVER_URL);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 15000,
        .skip_cert_common_name_check = true,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    http_lock();

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        http_unlock();
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");

    // Use open/write/read pattern instead of perform() to read response body
    int json_len = strlen(json);
    err = esp_http_client_open(client, json_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP client open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        http_unlock();
        return err;
    }

    int wlen = esp_http_client_write(client, json, json_len);
    if (wlen < 0) {
        ESP_LOGE(TAG, "HTTP write failed");
        esp_http_client_cleanup(client);
        http_unlock();
        return ESP_FAIL;
    }

    int content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "Registration response status: %d, content_length: %d", status, content_length);

    if (status != 200 && status != 201) {
        ESP_LOGE(TAG, "Server returned status %d", status);
        esp_http_client_cleanup(client);
        http_unlock();
        return ESP_FAIL;
    }

    // Use heap allocation to avoid stack overflow
    const int response_buf_size = 512;
    char *response = malloc(response_buf_size);
    if (!response) {
        ESP_LOGE(TAG, "Failed to allocate response buffer");
        esp_http_client_cleanup(client);
        http_unlock();
        return ESP_ERR_NO_MEM;
    }

    int total_read = 0;
    int read_len;
    while ((read_len = esp_http_client_read(client, response + total_read, response_buf_size - total_read - 1)) > 0) {
        total_read += read_len;
        if (total_read >= response_buf_size - 1) break;
    }
    response[total_read] = '\0';
    ESP_LOGI(TAG, "Read %d bytes: %.100s%s", total_read, response, total_read > 100 ? "..." : "");

    if (total_read > 0) {
        // Parse JSON response for api_key
        cJSON *root = cJSON_Parse(response);
        if (root) {
            cJSON *api_key_json = cJSON_GetObjectItem(root, "api_key");
            if (api_key_json && cJSON_IsString(api_key_json)) {
                const char *api_key = api_key_json->valuestring;
                ESP_LOGI(TAG, "Registration successful, received API key: %.10s...", api_key);

                // Store API key in NVS
                nvs_handle_t nvs_write;
                if (nvs_open(NVS_NS, NVS_READWRITE, &nvs_write) == ESP_OK) {
                    esp_err_t set_err = nvs_set_str(nvs_write, KEY_API_KEY, api_key);
                    ESP_LOGI(TAG, "nvs_set_str result: %s", esp_err_to_name(set_err));
                    esp_err_t commit_err = nvs_commit(nvs_write);
                    ESP_LOGI(TAG, "nvs_commit result: %s", esp_err_to_name(commit_err));
                    nvs_close(nvs_write);

                    // Reload configuration
                    ESP_LOGI(TAG, "Reloading config after storing API key...");
                    load_config_from_nvs();
                    ESP_LOGI(TAG, "After reload: s_configured=%d", s_configured);
                    err = ESP_OK;
                } else {
                    ESP_LOGE(TAG, "Failed to open NVS for writing API key");
                    err = ESP_FAIL;
                }
            } else {
                ESP_LOGE(TAG, "No api_key field in response JSON");
                err = ESP_FAIL;
            }
            cJSON_Delete(root);
        } else {
            ESP_LOGE(TAG, "Failed to parse response JSON");
            err = ESP_FAIL;
        }
    } else {
        ESP_LOGE(TAG, "No response body received");
        err = ESP_FAIL;
    }

    free(response);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    http_unlock();
    return err;
}

static void format_mac(const uint8_t mac[6], char *buf, size_t len) {
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void server_bridge_start(void) {
    if (s_http_mutex == NULL) {
        s_http_mutex = xSemaphoreCreateMutex();
        if (s_http_mutex == NULL) {
            ESP_LOGE(TAG, "Failed to create HTTP mutex");
            return;
        }
    }

    load_config_from_nvs();
    load_base_name_cache_from_nvs();

    // If not configured, attempt self-registration
    if (!s_configured) {
        ESP_LOGI(TAG, "No API key found, attempting self-registration...");
        if (attempt_self_registration() == ESP_OK) {
            ESP_LOGI(TAG, "Self-registration successful, s_configured=%d", s_configured);
        } else {
            ESP_LOGW(TAG, "Self-registration failed, will retry later");
            return;
        }
    }

    ESP_LOGI(TAG, "Creating heartbeat task/timer, s_configured=%d, s_heartbeat_task=%p",
             s_configured, (void*)s_heartbeat_task);

    if (s_observation_task == NULL && s_configured) {
        memset(s_observation_slots, 0, sizeof(s_observation_slots));
        BaseType_t ret = xTaskCreatePinnedToCore(
            observation_task,
            "server_obs",
            OBSERVATION_TASK_STACK_SIZE,
            NULL,
            4,  // Priority (keep below BLE scanning / heartbeat)
            &s_observation_task,
            1
        );
        if (ret != pdPASS) {
            ESP_LOGE(TAG, "Failed to create observation task");
            s_observation_task = NULL;
            return;
        }
        ESP_LOGI(TAG, "Observation task created (stack=%d bytes)", OBSERVATION_TASK_STACK_SIZE);
    }

    // Create heartbeat task with larger stack for HTTPS operations
    if (s_heartbeat_task == NULL && s_configured) {
        BaseType_t ret = xTaskCreatePinnedToCore(
            heartbeat_task,
            "server_hb",
            HEARTBEAT_TASK_STACK_SIZE,
            NULL,
            5,  // Priority
            &s_heartbeat_task,
            1
        );
        if (ret != pdPASS) {
            ESP_LOGE(TAG, "Failed to create heartbeat task");
            return;
        }
        ESP_LOGI(TAG, "Heartbeat task created (stack=%d bytes)", HEARTBEAT_TASK_STACK_SIZE);
    }

    // Create periodic heartbeat timer
    if (s_heartbeat_timer == NULL && s_configured) {
        const esp_timer_create_args_t timer_args = {
            .callback = heartbeat_timer_callback,
            .name = "server_hb_timer"
        };
        esp_timer_create(&timer_args, &s_heartbeat_timer);
        esp_timer_start_periodic(s_heartbeat_timer, HEARTBEAT_INTERVAL_MS * 1000);
        ESP_LOGI(TAG, "Heartbeat timer started (interval=%d ms)", HEARTBEAT_INTERVAL_MS);

        // Immediately fire first heartbeat
        ESP_LOGI(TAG, "Triggering immediate heartbeat...");
        if (s_heartbeat_task != NULL) {
            xTaskNotifyGive(s_heartbeat_task);
        }
    }
}

void server_bridge_stop(void) {
    // Ensure no task is in the middle of an HTTP transaction while we tear down.
    http_lock();
    if (s_heartbeat_timer) {
        esp_timer_stop(s_heartbeat_timer);
        esp_timer_delete(s_heartbeat_timer);
        s_heartbeat_timer = NULL;
    }
    if (s_heartbeat_task) {
        vTaskDelete(s_heartbeat_task);
        s_heartbeat_task = NULL;
    }
    if (s_observation_task) {
        vTaskDelete(s_observation_task);
        s_observation_task = NULL;
    }
    memset(s_observation_slots, 0, sizeof(s_observation_slots));
    s_configured = false;
    s_connected = false;
    http_unlock();
}

void server_bridge_get_status(server_bridge_status_t *status) {
    if (!status) {
        return;
    }
    status->configured = s_configured;
    status->connected = s_connected;
}

esp_err_t server_bridge_configure(const char *server_url, const char *api_key) {
    // Server URL is now hardcoded, only store API key
    (void)server_url;  // Unused parameter

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    if (!api_key || api_key[0] == '\0') {
        // Clear configuration
        nvs_erase_key(nvs, KEY_API_KEY);
        err = nvs_commit(nvs);
        nvs_close(nvs);
        server_bridge_stop();
        ESP_LOGI(TAG, "Server bridge configuration cleared");
        return err;
    }

    err = nvs_set_str(nvs, KEY_API_KEY, api_key);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store API key (%s)", esp_err_to_name(err));
        return err;
    }

    server_bridge_stop();
    load_config_from_nvs();
    server_bridge_start();
    return ESP_OK;
}

static esp_err_t http_post_json(const char *endpoint, const char *json_payload) {
    if (!s_configured) {
        ESP_LOGW(TAG, "Server bridge not configured");
        return ESP_ERR_INVALID_STATE;
    }

    http_lock();

    char url[384];
    snprintf(url, sizeof(url), "%s%s", HARDCODED_SERVER_URL, endpoint);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .disable_auto_redirect = true,
        .skip_cert_common_name_check = true,
        .is_async = false,
        .use_global_ca_store = false,
        .crt_bundle_attach = NULL,
        .cert_pem = NULL,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Failed to init HTTP client");
        http_unlock();
        return ESP_FAIL;
    }

    // Set headers
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-API-Key", s_api_key);

    // Set POST data
    esp_http_client_set_post_field(client, json_payload, strlen(json_payload));

    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);

    if (err == ESP_OK) {
        if (status_code >= 200 && status_code < 300) {
            s_connected = true;
            ESP_LOGI(TAG, "POST %s -> %d", endpoint, status_code);
        } else {
            s_connected = false;
            ESP_LOGW(TAG, "POST %s -> %d (error)", endpoint, status_code);
            err = ESP_FAIL;
        }
    } else {
        s_connected = false;
        ESP_LOGE(TAG, "HTTP POST failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    http_unlock();
    return err;
}

esp_err_t server_bridge_register_tag(const uint8_t mac[6], const char *tag_name) {
    if (!s_configured) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }

    // Build JSON payload
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "mac_address", mac_str);
    if (tag_name && tag_name[0] != '\0') {
        cJSON_AddStringToObject(root, "tag_name", tag_name);
    }

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    char url[384];
    snprintf(url, sizeof(url), "%s/api/v1/base/tags", HARDCODED_SERVER_URL);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .disable_auto_redirect = true,
        .skip_cert_common_name_check = true,
        .is_async = false,
        .use_global_ca_store = false,
        .crt_bundle_attach = NULL,
        .cert_pem = NULL,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    http_lock();

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(json_str);
        http_unlock();
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-API-Key", s_api_key);
    esp_http_client_set_post_field(client, json_str, strlen(json_str));

    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);

    if (err == ESP_OK) {
        if (status_code >= 200 && status_code < 300) {
            s_connected = true;
            ESP_LOGI(TAG, "Registered tag %s (name='%s')", mac_str,
                     (tag_name && tag_name[0]) ? tag_name : "");
        } else if (status_code == 409) {
            // Already present on server; treat as success
            s_connected = true;
            ESP_LOGI(TAG, "Tag %s already exists on server", mac_str);
            err = ESP_OK;
        } else {
            s_connected = false;
            ESP_LOGW(TAG, "Register tag failed (status=%d)", status_code);
            err = ESP_FAIL;
        }
    } else {
        s_connected = false;
        ESP_LOGE(TAG, "Tag register POST failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    free(json_str);
    http_unlock();
    return err;
}

esp_err_t server_bridge_submit_observation(
    const uint8_t mac[6],
    const char *tag_name,
    uint8_t battery,
    bool tamper,
    uint8_t reason,
    int8_t rssi,
    bool present,
    bool battery_cached
) {
    if (!s_configured) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }

    // Coalesce by tag MAC to avoid blocking BLE scan callbacks on HTTPS.
    int slot_idx = -1;
    int free_idx = -1;
    portENTER_CRITICAL(&s_observation_lock);
    for (int i = 0; i < OBSERVATION_SLOT_COUNT; ++i) {
        observation_slot_t *slot = &s_observation_slots[i];
        if (slot->in_use) {
            if (memcmp(slot->mac, mac, sizeof(slot->mac)) == 0) {
                slot_idx = i;
                break;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }

    if (slot_idx < 0 && free_idx >= 0) {
        slot_idx = free_idx;
        observation_slot_t *slot = &s_observation_slots[slot_idx];
        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        memcpy(slot->mac, mac, sizeof(slot->mac));
    }

    if (slot_idx >= 0) {
        observation_slot_t *slot = &s_observation_slots[slot_idx];
        if (tag_name && tag_name[0] != '\0') {
            snprintf(slot->tag_name, sizeof(slot->tag_name), "%.*s",
                     (int)sizeof(slot->tag_name) - 1, tag_name);
        } else {
            slot->tag_name[0] = '\0';
        }

        slot->battery = battery;
        slot->tamper = tamper;
        slot->reason = reason;
        slot->rssi = rssi;
        slot->present = present;
        slot->battery_cached = battery_cached;
        slot->pending = true;
        slot->version++;
    }
    portEXIT_CRITICAL(&s_observation_lock);

    if (slot_idx < 0) {
        return ESP_ERR_NO_MEM;
    }

    if (s_observation_task != NULL) {
        xTaskNotifyGive(s_observation_task);
    }
    return ESP_OK;
}

esp_err_t server_bridge_heartbeat(void) {
    if (!s_configured) {
        ESP_LOGW(TAG, "Heartbeat skipped - not configured");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGD(TAG, "Sending heartbeat to %s", HARDCODED_SERVER_URL);

    // Use the base info endpoint as heartbeat (updates last_seen and syncs names)
    char url[384];
    snprintf(url, sizeof(url), "%s/api/v1/base/info", HARDCODED_SERVER_URL);

    char response[2048];
    memset(response, 0, sizeof(response));

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 10000,
        .skip_cert_common_name_check = true,
        .is_async = false,
        .use_global_ca_store = false,
        .crt_bundle_attach = NULL,
        .cert_pem = NULL,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    http_lock();

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Failed to init HTTP client for heartbeat");
        http_unlock();
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, "Heartbeat: API key = %.10s...", s_api_key);
    esp_http_client_set_header(client, "X-API-Key", s_api_key);

    ESP_LOGD(TAG, "Heartbeat: Opening connection...");
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Heartbeat: Failed to open connection: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        s_connected = false;
        http_unlock();
        return err;
    }

    ESP_LOGD(TAG, "Heartbeat: Fetching headers...");
    esp_http_client_fetch_headers(client);
    int status_code = esp_http_client_get_status_code(client);
    ESP_LOGD(TAG, "Heartbeat: HTTP status = %d", status_code);
    int data_read = esp_http_client_read_response(client, response, sizeof(response) - 1);

    if (status_code >= 200 && status_code < 300 && data_read >= 0) {
        if (data_read >= (int)sizeof(response) - 1) {
            ESP_LOGW(TAG, "Heartbeat response truncated (buffer too small)");
        }
        int terminator_index = (data_read >= 0) ? data_read : 0;
        response[terminator_index] = '\0';

        if (data_read > 0) {
            // Parse JSON response and sync names
            cJSON *root = cJSON_Parse(response);
            if (root) {
                // Update base name
                cJSON *base_name_json = cJSON_GetObjectItem(root, "base_name");
                if (base_name_json && cJSON_IsString(base_name_json)) {
                    const char *base_name = base_name_json->valuestring;
                    if (base_name && base_name[0] != '\0') {
                        sync_base_name_if_changed(base_name);
                    }
                }

                // Sync tags (add/remove/rename) as reported by server
                cJSON *tags_array = cJSON_GetObjectItem(root, "tags");
                sync_tags_from_server(tags_array);

                // Check if server wants us to enter AP mode for reconfiguration
                bool trigger_factory_reset_flag = false;
                cJSON *factory_reset_json = cJSON_GetObjectItem(root, "trigger_factory_reset");
                if (factory_reset_json && cJSON_IsBool(factory_reset_json)) {
                    trigger_factory_reset_flag = cJSON_IsTrue(factory_reset_json);
                }

                bool trigger_reconfigure_flag = false;
                cJSON *reconfigure_json = cJSON_GetObjectItem(root, "trigger_reconfigure");
                if (reconfigure_json && cJSON_IsBool(reconfigure_json)) {
                    trigger_reconfigure_flag = cJSON_IsTrue(reconfigure_json);
                }

                if (trigger_reconfigure_flag || trigger_factory_reset_flag) {
                    ESP_LOGW(TAG, "Heartbeat flags: reconfigure=%s factory_reset=%s",
                             trigger_reconfigure_flag ? "true" : "false",
                             trigger_factory_reset_flag ? "true" : "false");
                }

                if (trigger_factory_reset_flag) {
                    ESP_LOGW(TAG, "Server requested factory reset!");
                    trigger_factory_reset();
                } else if (trigger_reconfigure_flag) {
                    ESP_LOGW(TAG, "Server requested reconfiguration - entering AP mode!");
                    trigger_ap_mode();
                }

                cJSON_Delete(root);
            } else {
                ESP_LOGW(TAG, "Failed to parse heartbeat JSON");
            }

            s_connected = true;
            ESP_LOGD(TAG, "Heartbeat OK");
        } else {
            s_connected = false;
            ESP_LOGW(TAG, "Heartbeat response empty");
            err = ESP_FAIL;
        }
    } else {
        s_connected = false;
        ESP_LOGD(TAG, "Heartbeat failed (status=%d, read=%d)", status_code, data_read);
        err = ESP_FAIL;
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    http_unlock();
    return err;
}

esp_err_t server_bridge_notify_out_of_range(const uint8_t mac[6], const char *tag_name) {
    if (!s_configured) {
        return ESP_ERR_INVALID_STATE;
    }

    // Build JSON payload
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cJSON_AddStringToObject(root, "mac_address", mac_str);

    // Add tag_name if provided (optional)
    if (tag_name && tag_name[0] != '\0') {
        cJSON_AddStringToObject(root, "tag_name", tag_name);
    }

    cJSON_AddStringToObject(root, "status", "out_of_range");
    cJSON_AddStringToObject(root, "message", "Tag handshake failed - weak signal or out of range");

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = http_post_json("/api/v1/alerts", json_str);
    free(json_str);

    return err;
}

esp_err_t server_bridge_notify_missing(const uint8_t mac[6], const char *tag_name) {
    if (!s_configured) {
        return ESP_ERR_INVALID_STATE;
    }

    // Build JSON payload
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cJSON_AddStringToObject(root, "mac_address", mac_str);

    // Add tag_name if provided (optional)
    if (tag_name && tag_name[0] != '\0') {
        cJSON_AddStringToObject(root, "tag_name", tag_name);
    }

    cJSON_AddStringToObject(root, "status", "missing");
    cJSON_AddStringToObject(root, "message", "Tag is missing - no response for extended period");

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = http_post_json("/api/v1/alerts", json_str);
    free(json_str);

    return err;
}

esp_err_t server_bridge_delete_tag(const uint8_t mac[6]) {
    if (!s_configured) {
        return ESP_ERR_INVALID_STATE;
    }

    // Build JSON payload with MAC address
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cJSON_AddStringToObject(root, "mac_address", mac_str);

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    // Send DELETE request
    char url[384];
    snprintf(url, sizeof(url), "%s/api/v1/base/tags", HARDCODED_SERVER_URL);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_DELETE,
        .timeout_ms = 10000,
        .disable_auto_redirect = true,
        .skip_cert_common_name_check = true,
        .is_async = false,
        .use_global_ca_store = false,
        .crt_bundle_attach = NULL,
        .cert_pem = NULL,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    http_lock();

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(json_str);
        http_unlock();
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-API-Key", s_api_key);
    esp_http_client_set_post_field(client, json_str, strlen(json_str));

    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);

    if (err == ESP_OK) {
        if (status_code >= 200 && status_code < 300) {
            s_connected = true;
            ESP_LOGI(TAG, "Deleted tag %s from server", mac_str);
        } else if (status_code == 404) {
            // Tag not found on server, but that's okay
            ESP_LOGI(TAG, "Tag %s not found on server (already deleted)", mac_str);
            err = ESP_OK;
        } else {
            s_connected = false;
            ESP_LOGW(TAG, "Delete tag %s failed (status=%d)", mac_str, status_code);
            err = ESP_FAIL;
        }
    } else {
        s_connected = false;
        ESP_LOGE(TAG, "Delete tag HTTP failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    free(json_str);
    http_unlock();
    return err;
}

static bool parse_bool_with_default(const cJSON *obj, bool default_value) {
    if (!obj) {
        return default_value;
    }
    if (cJSON_IsBool(obj)) {
        return cJSON_IsTrue(obj);
    }
    if (cJSON_IsNumber(obj)) {
        return obj->valuedouble != 0.0;
    }
    return default_value;
}

static void sync_tags_from_server(cJSON *tags_array) {
    if (!tags_array || !cJSON_IsArray(tags_array)) {
        return;
    }

    size_t local_count = 0;
    const whitelist_entry_t *local_entries = whitelist_entries(&local_count);
    uint8_t (*local_snapshot)[6] = NULL;
    if (local_count > 0) {
        local_snapshot = calloc(local_count, sizeof(*local_snapshot));
        if (local_snapshot) {
            for (size_t i = 0; i < local_count; ++i) {
                memcpy(local_snapshot[i], local_entries[i].mac, sizeof(local_snapshot[i]));
            }
        } else {
            ESP_LOGW(TAG, "Failed to allocate local tag snapshot");
            local_count = 0;
        }
    }

    int server_len = cJSON_GetArraySize(tags_array);
    uint8_t (*server_active)[6] = NULL;
    size_t server_active_count = 0;
    if (server_len > 0) {
        server_active = calloc(server_len, sizeof(*server_active));
        if (!server_active) {
            ESP_LOGW(TAG, "Failed to allocate server tag buffer");
            server_len = 0;
        }
    }

    for (int i = 0; i < server_len; ++i) {
        cJSON *tag_obj = cJSON_GetArrayItem(tags_array, i);
        if (!cJSON_IsObject(tag_obj)) {
            continue;
        }

        cJSON *mac_json = cJSON_GetObjectItem(tag_obj, "mac_address");
        if (!cJSON_IsString(mac_json) || !mac_json->valuestring) {
            continue;
        }

        uint8_t mac[6];
        if (!whitelist_parse_mac(mac_json->valuestring, mac)) {
            ESP_LOGW(TAG, "Invalid MAC from server: %s", mac_json->valuestring);
            continue;
        }

        bool active = true;
        bool deleted = parse_bool_with_default(cJSON_GetObjectItem(tag_obj, "deleted"), false);
        if (deleted) {
            active = false;
        } else {
            active = parse_bool_with_default(cJSON_GetObjectItem(tag_obj, "active"), true);
        }

        const char *tag_name = NULL;
        cJSON *name_json = cJSON_GetObjectItem(tag_obj, "tag_name");
        if (cJSON_IsString(name_json) && name_json->valuestring) {
            tag_name = name_json->valuestring;
        }

        if (!active) {
            ESP_LOGI(TAG, "Server removed tag %s", mac_json->valuestring);
            whitelist_remove(mac);
            continue;
        }

        if (whitelist_contains(mac)) {
            if (tag_name && tag_name[0]) {
                const char *current = whitelist_get_name(mac);
                if (!current || strcmp(current, tag_name) != 0) {
                    if (whitelist_rename(mac, tag_name) == ESP_OK) {
                        ESP_LOGI(TAG, "Renamed %s -> %s", mac_json->valuestring, tag_name);
                    }
                }
            }
        } else {
            esp_err_t err = whitelist_add_named(mac, tag_name);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Added new tag from server: %s", mac_json->valuestring);
            } else {
                ESP_LOGW(TAG, "Failed to add server tag %s (%s)",
                         mac_json->valuestring, esp_err_to_name(err));
            }
        }

        if (server_active && server_active_count < (size_t)server_len) {
            memcpy(server_active[server_active_count++], mac, sizeof(mac));
        }
    }

    if (local_snapshot) {
        for (size_t i = 0; i < local_count; ++i) {
            bool keep = false;
            for (size_t j = 0; j < server_active_count; ++j) {
                if (memcmp(local_snapshot[i], server_active[j], sizeof(local_snapshot[i])) == 0) {
                    keep = true;
                    break;
                }
            }
            if (!keep) {
                char mac_str[18];
                format_mac(local_snapshot[i], mac_str, sizeof(mac_str));
                ESP_LOGI(TAG, "Deleting local tag not present on server: %s", mac_str);
                whitelist_remove(local_snapshot[i]);
            }
        }
    }

    free(server_active);
    free(local_snapshot);
}
