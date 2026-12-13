#include "lan.h"

#include <stdlib.h>
#include <string.h>

#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "lwip/priv/tcpip_priv.h"
#include "lwip/tcpip.h"

static SemaphoreHandle_t s_lock;

void lan_lock(void)
{
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    if (!s_lock) {
        taskENTER_CRITICAL(&mux);
        if (!s_lock) s_lock = xSemaphoreCreateMutex();
        taskEXIT_CRITICAL(&mux);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

void lan_unlock(void) { xSemaphoreGive(s_lock); }

void lan_be_bytes(uint32_t ip, uint8_t out[4])
{
    out[0] = ip >> 24; out[1] = ip >> 16; out[2] = ip >> 8; out[3] = ip;
}

bool lan_info(lan_info_t *i)
{
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ipi;
    if (!nif || esp_netif_get_ip_info(nif, &ipi) != ESP_OK || !ipi.ip.addr) return false;
    i->netif = esp_netif_get_netif_impl(nif);
    i->ip = lwip_ntohl(ipi.ip.addr);
    i->gw = lwip_ntohl(ipi.gw.addr);
    i->mask = lwip_ntohl(ipi.netmask.addr);
    if (i->mask < 0xFFFFFF00u) i->mask = 0xFFFFFF00u; /* a bigger network: just the hub's /24 */
    i->first = (i->ip & i->mask) + 1;
    i->count = (int)(~i->mask) - 1;
    return i->netif != NULL;
}

typedef struct {
    struct tcpip_api_call_data call;
    struct netif *nif;
    uint32_t ips[LAN_ARP_BATCH];
    int count;
} req_t;

static err_t req_fn(struct tcpip_api_call_data *c)
{
    req_t *a = (req_t *)c;
    for (int i = 0; i < a->count; i++) {
        ip4_addr_t ip;
        ip.addr = lwip_htonl(a->ips[i]);
        etharp_request(a->nif, &ip);
    }
    return ERR_OK;
}

void lan_arp_request(void *netif, const uint32_t *ips, int n)
{
    req_t rq = {.nif = netif, .count = n < LAN_ARP_BATCH ? n : LAN_ARP_BATCH};
    memcpy(rq.ips, ips, sizeof(uint32_t) * rq.count);
    tcpip_api_call(req_fn, &rq.call);
}

typedef struct {
    struct tcpip_api_call_data call;
    struct netif *nif;
    lan_entry_t e[ARP_TABLE_SIZE];
    int n;
} read_t;

static err_t read_fn(struct tcpip_api_call_data *c)
{
    read_t *a = (read_t *)c;
    a->n = 0;
    for (size_t i = 0; i < ARP_TABLE_SIZE; i++) {
        ip4_addr_t *ip;
        struct netif *n;
        struct eth_addr *eth;
        if (etharp_get_entry(i, &ip, &n, &eth) && n == a->nif) {
            a->e[a->n].ip = lwip_ntohl(ip->addr);
            memcpy(a->e[a->n].mac, eth->addr, 6);
            a->n++;
        }
    }
    return ERR_OK;
}

int lan_arp_read(void *netif, lan_entry_t *out, int max)
{
    read_t rd = {.nif = netif};
    tcpip_api_call(read_fn, &rd.call);
    int n = rd.n < max ? rd.n : max;
    memcpy(out, rd.e, sizeof(lan_entry_t) * n);
    return n;
}

typedef struct {
    struct tcpip_api_call_data call;
    struct netif *nif;
} flush_t;

static err_t flush_fn(struct tcpip_api_call_data *c)
{
    etharp_cleanup_netif(((flush_t *)c)->nif);
    return ERR_OK;
}

void lan_arp_flush(void *netif)
{
    flush_t f = {.nif = netif};
    tcpip_api_call(flush_fn, &f.call);
}

void lan_arp_sweep(void *netif, uint32_t first, int count, int passes, void (*cb)(const lan_entry_t *e, void *ctx), void *ctx)
{
    uint8_t *found = calloc(count, 1);
    if (!found) return;
    lan_entry_t e[ARP_TABLE_SIZE];
    for (int pass = 0; pass < passes; pass++) {
        int j = 0;
        while (j < count) {
            uint32_t ips[LAN_ARP_BATCH];
            int n = 0;
            for (; j < count && n < LAN_ARP_BATCH; j++) {
                if (!found[j]) ips[n++] = first + j;
            }
            if (!n) continue;
            lan_arp_request(netif, ips, n);
            vTaskDelay(pdMS_TO_TICKS(pass ? 400 : 250));
            int got = lan_arp_read(netif, e, ARP_TABLE_SIZE);
            for (int k = 0; k < got; k++) {
                if (e[k].ip < first || e[k].ip >= first + (uint32_t)count) continue;
                if (!found[e[k].ip - first]) cb(&e[k], ctx);
                found[e[k].ip - first] = 1;
            }
        }
    }
    free(found);
}
