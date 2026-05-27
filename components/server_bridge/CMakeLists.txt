idf_component_register(
  SRCS "server_bridge.c"
  INCLUDE_DIRS "include"
  REQUIRES esp_http_client esp_timer nvs_flash json
  PRIV_REQUIRES whitelist
)
