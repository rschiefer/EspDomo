/* NVS persistence: node registry (bound to Home ID), WiFi credentials, web password. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "zw_ctrl.h"

esp_err_t storage_init(void);

/* zw_ctrl hooks */
void storage_load_nodes(void *ctx, zw_ctrl_t *c, uint32_t home_id);
void storage_save_node(void *ctx, uint32_t home_id, const zw_node_info_t *info);
void storage_delete_node(void *ctx, uint32_t home_id, uint16_t node_id);
void storage_save_radio(void *ctx, uint32_t home_id, uint16_t node_id, const zw_radio_snap_t *r);
void storage_save_values(void *ctx, uint32_t home_id, uint16_t node_id, const zw_value_t *values,
                         uint8_t count);
void storage_save_rules(void *ctx, uint32_t home_id, const zw_rule_t *rules, uint8_t count);
esp_err_t storage_clear_nodes(void);

/* Security 2 network keys (secret) and the SmartStart list. They belong to the hub, not to one
 * Z-Wave network, so they live apart from the registry and survive a network change. */
bool storage_load_s2_keys(uint8_t pnk[S2_KEY_COUNT][16], uint8_t *mask);
void storage_save_s2_keys(void *ctx, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask);
int storage_load_prov(zw_prov_t *list, int max);
void storage_save_prov(void *ctx, const zw_prov_t *list, uint8_t count);

esp_err_t storage_get_str(const char *ns, const char *key, char *buf, size_t len);
esp_err_t storage_set_str(const char *ns, const char *key, const char *value);
esp_err_t storage_erase_key(const char *ns, const char *key);
/* hub settings registry (hub_registry.h) as JSON: load returns malloc'd text or NULL */
char *storage_load_registry(void);
void storage_save_registry(void *ctx, const char *json);
char *storage_load_autos(void);
void storage_save_autos(void *ctx, const char *json);
char *storage_load_cams(void);
void storage_save_cams(const char *json);
char *storage_load_kasa(void);
void storage_save_kasa(const char *json);
char *storage_load_tuya(void);
void storage_save_tuya(const char *json);
/* Tasmota / Shelly relays (netplug_model.h) as JSON */
char *storage_load_plugs(void);
void storage_save_plugs(const char *json);
char *storage_load_presence(void);
void storage_save_presence(const char *json);
/* small JSON blobs in the hub namespace by key (up to 15 characters) */
char *storage_load_blob(const char *key);
void storage_save_blob(const char *key, const char *json);
char *storage_load_mesh(void);
void storage_save_mesh(const char *json);
char *storage_load_groups(void);
void storage_save_groups(void *ctx, const char *json);
