idf_component_register(SRCS "status_server.c"
                      INCLUDE_DIRS "include"
                      REQUIRES esp_http_server esp_netif mqtt_bridge server_bridge whitelist json
                      PRIV_REQUIRES nvs_flash mbedtls esp_timer)
