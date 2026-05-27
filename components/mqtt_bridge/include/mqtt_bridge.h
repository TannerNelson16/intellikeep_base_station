#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool configured;
    bool connected;
} mqtt_bridge_status_t;

void mqtt_bridge_start(void);
void mqtt_bridge_stop(void);
void mqtt_publish_json(const char *topic, const char *json);
void mqtt_bridge_get_status(mqtt_bridge_status_t *status);
esp_err_t mqtt_bridge_reconfigure(const char *uri, const char *user, const char *pass);
void mqtt_publish_ha_discovery(const uint8_t mac[6], const char *name);
void mqtt_publish_all_discoveries(void);
