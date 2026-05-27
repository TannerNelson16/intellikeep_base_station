#pragma once
#include <stdbool.h>
#include "esp_err.h"

bool portal_is_provisioned(void);
void portal_start_softap(void);
void portal_stop_softap(void);
esp_err_t portal_run_server_blocking(void); // serves /setup page until creds stored
esp_err_t portal_connect_sta(void);         // connects using stored creds
