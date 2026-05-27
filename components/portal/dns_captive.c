#include <string.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "dns_captive.h"

static const char *TAG = "DNSCAP";
static int s_sock = -1;
static TaskHandle_t s_task = NULL;

static void dns_task(void *arg){
    (void)arg; struct sockaddr_in addr = {0}; addr.sin_family = AF_INET; addr.sin_port = htons(53); addr.sin_addr.s_addr = htonl(INADDR_ANY);
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (s_sock < 0) { vTaskDelete(NULL); }
    bind(s_sock, (struct sockaddr*)&addr, sizeof(addr));

    struct timeval tv = {.tv_sec = 0, .tv_usec = 200000}; // 200 ms
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // Determine AP IP to answer with
    esp_netif_ip_info_t ip; esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF"); esp_netif_get_ip_info(ap, &ip); uint32_t a = ip.ip.addr;

    uint8_t buf[512]; struct sockaddr_in from; socklen_t flen = sizeof(from);
    for(;;){
        int r = recvfrom(s_sock, buf, sizeof(buf), 0, (struct sockaddr*)&from, &flen);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            break;
        }
        if (r <= 12) {
            continue;
        }
        ESP_LOGD(TAG, "DNS query (%d bytes)", r);
        // Very naive DNS parser: set QR=1, ANCOUNT=1 and craft a single A answer with AP IP
        buf[2] |= 0x80; // QR=1 response
        buf[3] = 0x80;  // RA
        buf[7] = 1;     // ANCOUNT=1
        // append answer: name pointer to 0xC00C
        int p = r; buf[p++]=0xC0; buf[p++]=0x0C; // name ptr
        buf[p++]=0x00; buf[p++]=0x01; // TYPE=A
        buf[p++]=0x00; buf[p++]=0x01; // CLASS=IN
        buf[p++]=0x00; buf[p++]=0x00; buf[p++]=0x00; buf[p++]=0x1E; // TTL=30
        buf[p++]=0x00; buf[p++]=0x04; // RDLENGTH=4
        buf[p++]= (a) & 0xFF; buf[p++]= (a>>8) & 0xFF; buf[p++]= (a>>16) & 0xFF; buf[p++]= (a>>24) & 0xFF; // RDATA
        sendto(s_sock, buf, p, 0, (struct sockaddr*)&from, flen);
    }

    int sock = s_sock;
    s_sock = -1;
    s_task = NULL;
    if (sock >= 0) {
        close(sock);
    }
    vTaskDelete(NULL);
}

void dns_captive_start(void){ xTaskCreatePinnedToCore(dns_task, "dns_cap", 4096, NULL, 4, &s_task, 0); }
void dns_captive_stop(void){
    if (s_sock >= 0) {
        shutdown(s_sock, SHUT_RDWR);
        close(s_sock);
        s_sock = -1;
    }
    if (s_task){
        TaskHandle_t task = s_task;
        s_task = NULL;
        vTaskDelete(task);
    }
}
