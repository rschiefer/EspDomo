#pragma once
/* The home network as seen from the hub: its address, and the ARP table (who answers at
 * which hardware address). Shared by the scan and presence detection; lan_lock() keeps
 * their ARP rounds from mixing. */
#include <stdbool.h>
#include <stdint.h>

#define LAN_ARP_BATCH 6 /* requests at a time: lwIP's ARP table holds only 10 */

typedef struct {
    uint32_t ip, gw, mask; /* host order */
    uint32_t first;        /* first address of the hub's /24 (or smaller) network */
    int count;             /* addresses in it */
    void *netif;           /* lwIP netif */
} lan_info_t;

typedef struct {
    uint32_t ip; /* host order */
    uint8_t mac[6];
} lan_entry_t;

/* false while the hub has no address */
bool lan_info(lan_info_t *i);
void lan_lock(void);
void lan_unlock(void);
/* Ask who has these addresses (up to LAN_ARP_BATCH) */
void lan_arp_request(void *netif, const uint32_t *ips, int n);
/* Entries the table holds now */
int lan_arp_read(void *netif, lan_entry_t *out, int max);
/* Forget all entries: what answers after this answered just now */
void lan_arp_flush(void *netif);
/* Ask every address in first..first+count-1 (passes > 1: again for those that didn't answer),
 * calling cb for each entry seen. Call with lan_lock held. */
void lan_arp_sweep(void *netif, uint32_t first, int count, int passes, void (*cb)(const lan_entry_t *e, void *ctx), void *ctx);
void lan_be_bytes(uint32_t ip, uint8_t out[4]);
