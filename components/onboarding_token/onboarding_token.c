#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_random.h"     // <-- for esp_random()
#include "nvs.h"
#include "nvs_flash.h"
#include "onboarding_token.h"

#define NVS_NS "iktoken"

// 6 bytes -> 12 hex chars + NUL fits NVS key limit (15 chars)
static void hex12(const uint8_t *bytes, char *out){
    for (int i = 0; i < 6; i++) sprintf(out + 2*i, "%02X", bytes[i]);
    out[12] = '\0';
}

void onboarding_token_new(char *token_out, size_t outlen, int expiry_seconds){
    uint8_t rnd[6];
    for (int i = 0; i < 6; i++) rnd[i] = (uint8_t)(esp_random() & 0xFF);
    char tok[13];
    hex12(rnd, tok);

    if (outlen >= sizeof(tok)) memcpy(token_out, tok, sizeof(tok));

    time_t now = time(NULL);
    time_t exp = now + expiry_seconds;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK){
        nvs_set_i64(h, tok, (int64_t)exp);   // key length now 12 chars
        nvs_commit(h);
        nvs_close(h);
    }
}

bool onboarding_token_consume(const char *token){
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;

    int64_t exp = 0;
    esp_err_t err = nvs_get_i64(h, token, &exp);
    if (err != ESP_OK){ nvs_close(h); return false; }

    time_t now = time(NULL);
    if (now > (time_t)exp){
        nvs_erase_key(h, token);
        nvs_commit(h);
        nvs_close(h);
        return false;
    }
    // one-time use
    nvs_erase_key(h, token);
    nvs_commit(h);
    nvs_close(h);
    return true;
}
