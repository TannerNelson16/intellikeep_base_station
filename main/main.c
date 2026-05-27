#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_coexist.h"
#include "driver/gpio.h"

#include "http_portal.h"
#include "mqtt_bridge.h"
#include "server_bridge.h"
#include "ble_scanner.h"
#include "whitelist.h"
#include "dns_captive.h"
#include "status_server.h"

// Reset button configuration
#define RESET_BUTTON_GPIO       GPIO_NUM_0   // GPIO0 - typically the BOOT button on dev boards
#define RESET_HOLD_TIME_MS      10000        // Hold for 10 seconds to trigger AP mode
#define RESET_CHECK_INTERVAL_MS 100          // Check button state every 100ms

static const char *TAG = "BASE";
extern void ble_central_init(void);

// WiFi monitoring state
static bool s_wifi_connected = false;
static bool s_trigger_ap_mode = false;
static bool s_trigger_factory_reset = false;
static EventGroupHandle_t s_wifi_event_group = NULL;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_DISCONNECTED_BIT BIT1

// WiFi reconnection settings
#define WIFI_RECONNECT_DELAY_MS 10000  // Wait 10 seconds before trying to reconnect

static void run_onboarding_portal(void) {
    status_server_stop();
    ESP_LOGI(TAG, "Starting onboarding portal (SoftAP + Captive DNS + HTTP)");
    portal_start_softap();
    dns_captive_start();
    portal_run_server_blocking(); // blocks until credentials stored (device will reboot)
    dns_captive_stop();
    portal_stop_softap();
}

// Persistent WiFi event handler for runtime monitoring
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_DISCONNECTED: {
                wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
                ESP_LOGW(TAG, "WiFi disconnected, reason=%d", disc ? disc->reason : -1);
                s_wifi_connected = false;
                if (s_wifi_event_group) {
                    xEventGroupSetBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
                    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
                }
                break;
            }
            case WIFI_EVENT_STA_CONNECTED:
                ESP_LOGI(TAG, "WiFi STA connected to AP");
                break;
            default:
                break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP address: " IPSTR, IP2STR(&event->ip_info.ip));
        s_wifi_connected = true;
        if (s_wifi_event_group) {
            xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
            xEventGroupClearBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
        }
    }
}

// WiFi monitoring and reconnection task
static void wifi_monitor_task(void *pvParameters) {
    int reconnect_attempts = 0;

    while (true) {
        if (s_trigger_factory_reset) {
            ESP_LOGW(TAG, "Factory reset triggered, erasing NVS and rebooting");
            s_trigger_factory_reset = false;

            status_server_stop();
            server_bridge_stop();
            mqtt_bridge_stop();
            esp_wifi_disconnect();
            esp_wifi_stop();

            ESP_ERROR_CHECK(nvs_flash_erase());
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }

        // Check if AP mode was triggered remotely
        if (s_trigger_ap_mode) {
            ESP_LOGI(TAG, "AP mode triggered remotely, entering onboarding portal");
            s_trigger_ap_mode = false;

            // Stop services before switching to AP mode
            server_bridge_stop();
            mqtt_bridge_stop();
            // Note: BLE scanner doesn't have a stop function, but reboot will clean up
            esp_wifi_disconnect();
            esp_wifi_stop();

            // Clear stored credentials to force re-provisioning
            nvs_handle_t nvs;
            if (nvs_open("ikcfg", NVS_READWRITE, &nvs) == ESP_OK) {
                nvs_erase_key(nvs, "wifi_ssid");
                nvs_commit(nvs);
                nvs_close(nvs);
            }

            // Reboot to enter AP mode cleanly
            ESP_LOGI(TAG, "Rebooting to enter AP mode...");
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }

        // Wait for disconnect event or periodic check
        if (s_wifi_event_group) {
            EventBits_t bits = xEventGroupWaitBits(
                s_wifi_event_group,
                WIFI_DISCONNECTED_BIT,
                pdFALSE,  // Don't clear on exit
                pdFALSE,
                pdMS_TO_TICKS(30000)  // Check every 30 seconds
            );

            if (bits & WIFI_DISCONNECTED_BIT) {
                reconnect_attempts++;
                ESP_LOGW(TAG, "WiFi disconnected, attempting to reconnect... (attempt %d)", reconnect_attempts);

                // Wait before reconnecting (with some backoff)
                int delay_ms = WIFI_RECONNECT_DELAY_MS;
                if (reconnect_attempts > 5) {
                    delay_ms = 30000;  // After 5 attempts, slow down to 30s intervals
                }
                vTaskDelay(pdMS_TO_TICKS(delay_ms));

                // Try to reconnect
                esp_err_t err = esp_wifi_connect();
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "esp_wifi_connect() failed: %s", esp_err_to_name(err));
                } else {
                    // Wait up to 30 seconds for connection
                    EventBits_t conn_bits = xEventGroupWaitBits(
                        s_wifi_event_group,
                        WIFI_CONNECTED_BIT,
                        pdFALSE,
                        pdFALSE,
                        pdMS_TO_TICKS(30000)
                    );

                    if (conn_bits & WIFI_CONNECTED_BIT) {
                        ESP_LOGI(TAG, "WiFi reconnected successfully after %d attempts", reconnect_attempts);
                        reconnect_attempts = 0;
                        xEventGroupClearBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
                    }
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(30000));
        }
    }
}

// Public function to trigger AP mode remotely
void trigger_ap_mode(void) {
    ESP_LOGI(TAG, "AP mode trigger requested");
    s_trigger_ap_mode = true;
}

void trigger_factory_reset(void) {
    ESP_LOGW(TAG, "Factory reset requested");
    s_trigger_factory_reset = true;
}

// Public function to get WiFi connection status
bool is_wifi_connected(void) {
    return s_wifi_connected;
}

// Initialize reset button GPIO
static void reset_button_init(void) {
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << RESET_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    ESP_LOGI(TAG, "Reset button initialized on GPIO%d (hold %d seconds to enter AP mode)",
             RESET_BUTTON_GPIO, RESET_HOLD_TIME_MS / 1000);
}

// Reset button monitoring task - triggers AP mode when held for 10 seconds
static void reset_button_task(void *pvParameters) {
    int hold_time_ms = 0;
    bool was_pressed = false;

    while (true) {
        // Button is active LOW (pressed = 0)
        bool is_pressed = (gpio_get_level(RESET_BUTTON_GPIO) == 0);

        if (is_pressed) {
            hold_time_ms += RESET_CHECK_INTERVAL_MS;

            // Log progress every 2 seconds while holding
            if (hold_time_ms % 2000 == 0 && hold_time_ms < RESET_HOLD_TIME_MS) {
                ESP_LOGW(TAG, "Reset button held for %d seconds... (hold %d more to reset)",
                         hold_time_ms / 1000, (RESET_HOLD_TIME_MS - hold_time_ms) / 1000);
            }

            if (hold_time_ms >= RESET_HOLD_TIME_MS) {
                ESP_LOGW(TAG, "Reset button held for %d seconds - entering AP mode!", RESET_HOLD_TIME_MS / 1000);

                // Clear WiFi credentials from NVS
                nvs_handle_t nvs;
                if (nvs_open("ikcfg", NVS_READWRITE, &nvs) == ESP_OK) {
                    nvs_erase_key(nvs, "wifi_ssid");
                    nvs_erase_key(nvs, "wifi_pass");
                    nvs_commit(nvs);
                    nvs_close(nvs);
                    ESP_LOGI(TAG, "WiFi credentials cleared from NVS");
                }

                // Reboot to enter AP mode
                vTaskDelay(pdMS_TO_TICKS(500));
                esp_restart();
            }

            was_pressed = true;
        } else {
            if (was_pressed && hold_time_ms > 0 && hold_time_ms < RESET_HOLD_TIME_MS) {
                ESP_LOGI(TAG, "Reset button released after %d ms (need %d ms to reset)",
                         hold_time_ms, RESET_HOLD_TIME_MS);
            }
            hold_time_ms = 0;
            was_pressed = false;
        }

        vTaskDelay(pdMS_TO_TICKS(RESET_CHECK_INTERVAL_MS));
    }
}

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Create event group for WiFi monitoring
    s_wifi_event_group = xEventGroupCreate();

    // Initialize and start reset button monitoring (works even during WiFi connection attempts)
    reset_button_init();
    xTaskCreate(reset_button_task, "reset_btn", 2048, NULL, 10, NULL);

    whitelist_init();

    // Check if provisioned, if not run onboarding portal
    if (!portal_is_provisioned()) {
        run_onboarding_portal();
        // Device will reboot after credentials are saved
    }

    // Keep trying to connect to WiFi indefinitely
    // Only a hard reset (clearing NVS) or remote AP trigger will enter onboarding mode
    int wifi_retry_count = 0;
    while (true) {
        if (portal_connect_sta() == ESP_OK) {
            ESP_LOGI(TAG, "WiFi connected successfully");
            s_wifi_connected = true;
            xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
            break;
        }

        wifi_retry_count++;
        ESP_LOGW(TAG, "WiFi connection failed, retrying indefinitely... (attempt %d)", wifi_retry_count);

        // Exponential backoff: 5s, 10s, 20s, 30s max
        int delay_ms = 5000 * (1 << (wifi_retry_count < 3 ? wifi_retry_count - 1 : 2));
        if (delay_ms > 30000) delay_ms = 30000;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }

    // Keep WiFi in modem-sleep (default) to reduce 2.4GHz airtime and improve BLE scan reliability.
    esp_err_t ps_err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (ps_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set WiFi power save (%s)", esp_err_to_name(ps_err));
    } else {
        ESP_LOGI(TAG, "WiFi power save enabled (MIN_MODEM)");
    }

    esp_err_t coex_err = esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
    if (coex_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set coexistence preference (%s)", esp_err_to_name(coex_err));
    } else {
        ESP_LOGI(TAG, "Coexistence preference set to BALANCE");
    }

    // Register persistent WiFi event handlers for runtime monitoring
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    // Start WiFi monitoring task for automatic reconnection
    xTaskCreate(wifi_monitor_task, "wifi_monitor", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "WiFi monitoring task started");

    // Start MQTT bridge
    mqtt_bridge_start();

    // Start server bridge (cloud integration)
    server_bridge_start();

    // Start tag missing monitor after MQTT/server are up
    whitelist_start_monitoring();

    ble_central_init();
    // Start BLE scanner/central (scans advertisements and can connect to read 0x180F)
    ble_scanner_start();

    status_server_start();

    // Idle — work is done in callbacks/tasks
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
