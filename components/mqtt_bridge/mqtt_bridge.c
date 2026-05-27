#include <stdio.h>
#include <string.h>
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"

#include "mqtt_bridge.h"
#include "whitelist.h"

#define NVS_NS "ikcfg"
#define KEY_URI "mqtt_uri"
#define KEY_USER "mqtt_user"
#define KEY_PASS "mqtt_pass"
#define KEY_NAME "base_name"
#define MQTT_AVAIL_TOPIC "intellikeep/base/status"
#define MQTT_AVAIL_ONLINE "online"
#define MQTT_AVAIL_OFFLINE "offline"

static const char *TAG = "MQTT";
static esp_mqtt_client_handle_t s_client;
static bool s_configured = false;
static bool s_connected = false;

static char s_uri[128];
static char s_username[64];
static char s_password[64];
static char s_client_id[32];

static void mqtt_publish_availability(bool online) {
    if (!s_client) {
        return;
    }
    const char *payload = online ? MQTT_AVAIL_ONLINE : MQTT_AVAIL_OFFLINE;
    esp_mqtt_client_publish(s_client, MQTT_AVAIL_TOPIC, payload, 0, 1, 1);
}

static void mqtt_bridge_stop_internal(void) {
    if (s_client) {
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    s_connected = false;
}

static esp_err_t load_config_from_nvs(void) {
    memset(s_uri, 0, sizeof(s_uri));
    memset(s_username, 0, sizeof(s_username));
    memset(s_password, 0, sizeof(s_password));
    strcpy(s_client_id, "base");
    s_configured = false;

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open NVS (%s)", esp_err_to_name(err));
        return err;
    }

    size_t len = sizeof(s_uri);
    err = nvs_get_str(nvs, KEY_URI, s_uri, &len);
    if (err != ESP_OK || s_uri[0] == '\0') {
        nvs_close(nvs);
        ESP_LOGI(TAG, "MQTT URI not provisioned");
        return ESP_OK;
    }

    len = sizeof(s_client_id);
    if (nvs_get_str(nvs, KEY_NAME, s_client_id, &len) != ESP_OK || s_client_id[0] == '\0') {
        strcpy(s_client_id, "base");
    }

    len = sizeof(s_username);
    if (nvs_get_str(nvs, KEY_USER, s_username, &len) != ESP_OK) {
        s_username[0] = '\0';
    }

    len = sizeof(s_password);
    if (nvs_get_str(nvs, KEY_PASS, s_password, &len) != ESP_OK) {
        s_password[0] = '\0';
    }

    nvs_close(nvs);
    s_configured = true;
    return ESP_OK;
}

static void mqtt_event(void *handler_args, esp_event_base_t base, int32_t eid, void *event_data) {
    (void)handler_args;
    (void)base;
    (void)event_data;
    switch (eid) {
        case MQTT_EVENT_CONNECTED:
            s_connected = true;
            ESP_LOGI(TAG, "MQTT connected");
            mqtt_publish_availability(true);
            // Publish discovery for all existing tags
            mqtt_publish_all_discoveries();
            break;
        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "MQTT disconnected");
            break;
        default:
            break;
    }
}

static void start_client(void) {
    if (!s_configured) {
        ESP_LOGI(TAG, "MQTT bridge not configured");
        return;
    }

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = s_uri,
        .credentials.client_id = s_client_id,
    };
    if (s_username[0] != '\0') {
        cfg.credentials.username = s_username;
    }
    if (s_password[0] != '\0') {
        cfg.credentials.authentication.password = s_password;
    }
    cfg.session.last_will.topic = MQTT_AVAIL_TOPIC;
    cfg.session.last_will.msg = MQTT_AVAIL_OFFLINE;
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = true;

    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) {
        ESP_LOGE(TAG, "Failed to initialise MQTT client");
        return;
    }

    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event, NULL);
    esp_err_t err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start MQTT client (%s)", esp_err_to_name(err));
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
}

void mqtt_bridge_start(void) {
    load_config_from_nvs();
    start_client();
}

void mqtt_bridge_stop(void) {
    mqtt_bridge_stop_internal();
}

void mqtt_publish_json(const char *topic, const char *json) {
    if (!s_client) {
        return;
    }
    esp_mqtt_client_publish(s_client, topic, json, 0, 1, 1);
}

void mqtt_bridge_get_status(mqtt_bridge_status_t *status) {
    if (!status) {
        return;
    }
    status->configured = s_configured;
    status->connected = s_connected;
}

esp_err_t mqtt_bridge_reconfigure(const char *uri, const char *user, const char *pass) {
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    if (!uri || uri[0] == '\0') {
        nvs_erase_key(nvs, KEY_URI);
        nvs_erase_key(nvs, KEY_USER);
        nvs_erase_key(nvs, KEY_PASS);
        err = nvs_commit(nvs);
        nvs_close(nvs);
        mqtt_bridge_stop_internal();
        s_configured = false;
        ESP_LOGI(TAG, "MQTT configuration cleared");
        return err;
    }

    err = nvs_set_str(nvs, KEY_URI, uri);
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, KEY_USER, user ? user : "");
    }
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, KEY_PASS, pass ? pass : "");
    }
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store MQTT config (%s)", esp_err_to_name(err));
        return err;
    }

    mqtt_bridge_stop_internal();
    load_config_from_nvs();
    start_client();
    return ESP_OK;
}

void mqtt_publish_ha_discovery(const uint8_t mac[6], const char *name) {
    if (!s_client || !s_connected) {
        return;
    }

    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    char topic[128];
    char payload[1024];
    const char *availability_json =
        "\"availability_topic\":\"" MQTT_AVAIL_TOPIC "\","
        "\"payload_available\":\"" MQTT_AVAIL_ONLINE "\","
        "\"payload_not_available\":\"" MQTT_AVAIL_OFFLINE "\",";

    // Device info shared by all entities
    const char *device_json =
        "\"device\":{"
        "\"identifiers\":[\"intellikeep_%s\"],"
        "\"name\":\"%s\","
        "\"manufacturer\":\"IntelliKeep\","
        "\"model\":\"Tamper Tag\","
        "\"sw_version\":\"1.0\""
        "}";

    char device_info[256];
    snprintf(device_info, sizeof(device_info), device_json, mac_str, name ? name : mac_str);

    const char *base_state_topic = "intellikeep/base/%s";
    char state_topic[64];
    snprintf(state_topic, sizeof(state_topic), base_state_topic, mac_str);

    // 1. Battery sensor
    snprintf(topic, sizeof(topic), "homeassistant/sensor/intellikeep_%s_battery/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Battery\","
        "\"unique_id\":\"intellikeep_%s_battery\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{{value_json.battery}}\","
        "\"unit_of_measurement\":\"%%\","
        "\"device_class\":\"battery\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1); // QoS 1, retain

    // 2. Low battery binary sensor
    snprintf(topic, sizeof(topic), "homeassistant/binary_sensor/intellikeep_%s_low_battery/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Low Battery\","
        "\"unique_id\":\"intellikeep_%s_low_battery\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{{value_json.low_battery}}\","
        "\"payload_on\":1,"
        "\"payload_off\":0,"
        "\"device_class\":\"battery\","
        "\"entity_category\":\"diagnostic\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1);

    // 3. Tamper binary sensor
    snprintf(topic, sizeof(topic), "homeassistant/binary_sensor/intellikeep_%s_tamper/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Tamper\","
        "\"unique_id\":\"intellikeep_%s_tamper\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{{value_json.tamper}}\","
        "\"payload_on\":1,"
        "\"payload_off\":0,"
        "\"device_class\":\"tamper\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1);

    // 4. RSSI sensor
    snprintf(topic, sizeof(topic), "homeassistant/sensor/intellikeep_%s_rssi/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Signal\","
        "\"unique_id\":\"intellikeep_%s_rssi\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{{value_json.rssi}}\","
        "\"unit_of_measurement\":\"dBm\","
        "\"device_class\":\"signal_strength\","
        "\"entity_category\":\"diagnostic\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1);

    // 5. Reason/Status sensor
    snprintf(topic, sizeof(topic), "homeassistant/sensor/intellikeep_%s_reason/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Status\","
        "\"unique_id\":\"intellikeep_%s_reason\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{%% if value_json.reason == 0 %%}Timer{%% elif value_json.reason == 1 %%}Tamper{%% elif value_json.reason == 2 %%}NFC{%% else %%}Alert{%% endif %%}\","
        "\"icon\":\"mdi:alert-circle\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1);

    // 6. Presence binary sensor
    snprintf(topic, sizeof(topic), "homeassistant/binary_sensor/intellikeep_%s_presence/config", mac_str);
    snprintf(payload, sizeof(payload),
        "{"
        "\"name\":\"%s Presence\","
        "\"unique_id\":\"intellikeep_%s_presence\","
        "\"state_topic\":\"%s\","
        "\"value_template\":\"{{value_json.present}}\","
        "\"payload_on\":1,"
        "\"payload_off\":0,"
        "\"device_class\":\"presence\","
        "%s"
        "%s"
        "}",
        name ? name : mac_str, mac_str, state_topic, availability_json, device_info);
    esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 1);

    ESP_LOGI(TAG, "Published HA discovery for %s", mac_str);
}

void mqtt_publish_all_discoveries(void) {
    if (!s_client || !s_connected) {
        return;
    }

    size_t count = 0;
    const whitelist_entry_t *entries = whitelist_entries(&count);

    if (!entries || count == 0) {
        ESP_LOGI(TAG, "No tags to publish discovery for");
        return;
    }

    ESP_LOGI(TAG, "Publishing HA discovery for %u existing tags", count);
    for (size_t i = 0; i < count; i++) {
        const whitelist_entry_t *entry = &entries[i];
        mqtt_publish_ha_discovery(entry->mac, entry->name[0] ? entry->name : NULL);
    }
}
