#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool configured;
    bool connected;
} server_bridge_status_t;

/**
 * @brief Initialize and start the server bridge
 */
void server_bridge_start(void);

/**
 * @brief Stop the server bridge
 */
void server_bridge_stop(void);

/**
 * @brief Get current server bridge status
 */
void server_bridge_get_status(server_bridge_status_t *status);

/**
 * @brief Configure server connection
 * @param server_url Full URL to server (e.g., "https://intellikeep.example.com")
 * @param api_key API key for authentication
 */
esp_err_t server_bridge_configure(const char *server_url, const char *api_key);

/**
 * @brief Submit a tag observation to the server.
 *
 * This call is non-blocking; observations are coalesced per-tag and uploaded
 * in batches from a background task to avoid blocking BLE scan callbacks.
 * @param mac_address Tag MAC address (6 bytes)
 * @param tag_name Tag name (optional, can be NULL to use MAC address)
 * @param battery Battery percentage (0-100)
 * @param tamper Tamper flag
 * @param reason Wakeup reason (0=timer, 1=tamper, 2=nfc)
 * @param rssi RSSI value
 * @param present Presence flag
 * @param battery_cached True if battery value was cached/stale this wake
*/
esp_err_t server_bridge_submit_observation(
    const uint8_t mac[6],
    const char *tag_name,
    uint8_t battery,
    bool tamper,
    uint8_t reason,
    int8_t rssi,
    bool present,
    bool battery_cached
);

/**
 * @brief Send heartbeat to server (updates last_seen timestamp)
 */
esp_err_t server_bridge_heartbeat(void);

/**
 * @brief Add/register a tag with the cloud server so it appears in the web app
 * @param mac_address Tag MAC address (6 bytes)
 * @param tag_name Optional display name (NULL or empty string allowed)
 */
esp_err_t server_bridge_register_tag(const uint8_t mac[6], const char *tag_name);

/**
 * @brief Notify server that a tag is out of range (connection handshake failed)
 * @param mac_address Tag MAC address (6 bytes)
 * @param tag_name Tag name (optional, can be NULL)
 */
esp_err_t server_bridge_notify_out_of_range(const uint8_t mac[6], const char *tag_name);

/**
 * @brief Notify server that a tag is missing (truly gone, not just weak signal)
 * @param mac_address Tag MAC address (6 bytes)
 * @param tag_name Tag name (optional, can be NULL)
 */
esp_err_t server_bridge_notify_missing(const uint8_t mac[6], const char *tag_name);

/**
 * @brief Delete a tag from the server
 * @param mac_address Tag MAC address (6 bytes)
 */
esp_err_t server_bridge_delete_tag(const uint8_t mac[6]);
