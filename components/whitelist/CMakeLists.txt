idf_component_register(
  SRCS "whitelist.c"
  INCLUDE_DIRS "include"
  REQUIRES nvs_flash esp_http_server onboarding_token esp_timer mqtt_bridge server_bridge
  PRIV_REQUIRES esp_wifi esp_coex
)
