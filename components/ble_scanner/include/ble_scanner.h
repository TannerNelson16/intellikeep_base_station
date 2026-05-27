#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool (*is_busy)(void);
    void (*on_scan_stopped)(void);
    void (*read_battery)(const uint8_t mac[6], uint8_t addr_type, const char *tag_name, int8_t rssi);
} ble_scanner_hooks_t;

void ble_scanner_start(void);
void ble_scanner_central_cleared(void);
void ble_scanner_set_hooks(const ble_scanner_hooks_t *hooks);
