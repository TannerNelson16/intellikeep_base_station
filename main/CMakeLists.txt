idf_component_register(
  SRCS
    "main.c"
    "ble_central.c"
  INCLUDE_DIRS "."
  REQUIRES portal mqtt_bridge ble_scanner whitelist onboarding_token status_server
  PRIV_REQUIRES esp_driver_gpio esp_coex
)
