#include "storage.h"
#include "fullbackup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_attr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "storage";
#define NS_REG "zwreg"
/* The node registry (nodes, sleeping-node values, rules) has its own partition: at 64 nodes it
 * outgrows the shared nvs partition, which would then refuse WiFi and settings writes too. */
#define PART_REG "zwreg"
static const char *s_reg_part = PART_REG;

static esp_err_t reg_open(nvs_open_mode_t mode, nvs_handle_t *h)
{
    return nvs_open_from_partition(s_reg_part, NS_REG, mode, h);
}

typedef struct {
    uint16_t version;
    uint16_t size;
    zw_node_info_t info;
} node_blob_t;

/* Firmware before the zwreg partition kept the registry in nvs: move it over once, so nodes,
 * rules and sleeping-node values survive the upgrade and nvs gets its space back. */
static void migrate_registry(void)
{
    nvs_iterator_t it = NULL;
    if (nvs_entry_find(NVS_DEFAULT_PART_NAME, NS_REG, NVS_TYPE_ANY, &it) != ESP_OK) return; /* nothing old */
    nvs_handle_t src, dst;
    if (nvs_open_from_partition(NVS_DEFAULT_PART_NAME, NS_REG, NVS_READWRITE, &src) != ESP_OK) {
        nvs_release_iterator(it);
        return;
    }
    if (reg_open(NVS_READWRITE, &dst) != ESP_OK) {
        nvs_close(src);
        nvs_release_iterator(it);
        return;
    }
    uint32_t home = 0;
    bool fresh = nvs_get_u32(dst, "home", &home) == ESP_ERR_NVS_NOT_FOUND;
    int moved = 0, failed = 0;
    for (esp_err_t e = ESP_OK; fresh && e == ESP_OK && it; e = nvs_entry_next(&it)) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        esp_err_t err = ESP_FAIL;
        if (info.type == NVS_TYPE_U32) {
            uint32_t v;
            err = nvs_get_u32(src, info.key, &v);
            if (err == ESP_OK) err = nvs_set_u32(dst, info.key, v);
        } else if (info.type == NVS_TYPE_BLOB) {
            size_t len = 0;
            err = nvs_get_blob(src, info.key, NULL, &len);
            void *buf = err == ESP_OK ? malloc(len ? len : 1) : NULL;
            if (buf) {
                err = nvs_get_blob(src, info.key, buf, &len);
                if (err == ESP_OK) err = nvs_set_blob(dst, info.key, buf, len);
                free(buf);
            } else if (err == ESP_OK) {
                err = ESP_ERR_NO_MEM;
            }
        }
        if (err == ESP_OK) moved++; else failed++;
    }
    nvs_release_iterator(it);
    if (fresh && !failed) {
        nvs_commit(dst);
        nvs_erase_all(src);
        nvs_commit(src);
        ESP_LOGI(TAG, "moved %d registry entries to the zwreg partition", moved);
    } else if (fresh) {
        ESP_LOGW(TAG, "registry move: %d failed, old copy kept", failed);
    } else {
        nvs_erase_all(src); /* zwreg already in use: the old copy is stale */
        nvs_commit(src);
    }
    nvs_close(dst);
    nvs_close(src);
}

esp_err_t storage_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition reformatted (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;
    esp_err_t e2 = nvs_flash_init_partition(PART_REG);
    if (e2 == ESP_ERR_NVS_NO_FREE_PAGES || e2 == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "registry partition reformatted (%s)", esp_err_to_name(e2));
        nvs_flash_erase_partition(PART_REG);
        e2 = nvs_flash_init_partition(PART_REG);
    }
    if (e2 != ESP_OK) {
        /* old partition table: fall back to the shared partition */
        ESP_LOGW(TAG, "no registry partition (%s): using nvs", esp_err_to_name(e2));
        s_reg_part = NVS_DEFAULT_PART_NAME;
    } else {
        migrate_registry();
    }
    return ESP_OK;
}

typedef struct {
    uint8_t version;
    uint8_t count;
    uint16_t size;
    zw_value_t values[ZW_MAX_VALUES];
} values_blob_t;
EXT_RAM_BSS_ATTR static values_blob_t s_values; /* driver task only */

void storage_save_values(void *ctx, uint32_t home_id, uint16_t node_id, const zw_value_t *values,
                         uint8_t count)
{
    nvs_handle_t h;
    if (reg_open( NVS_READWRITE, &h) != ESP_OK) return;
    uint32_t stored_home = 0;
    nvs_get_u32(h, "home", &stored_home);
    char key[8];
    snprintf(key, sizeof(key), "v%u", node_id);
    if (stored_home == home_id) {
        if (count > ZW_MAX_VALUES) count = ZW_MAX_VALUES;
        s_values.version = ZW_VALUE_VERSION;
        s_values.count = count;
        s_values.size = sizeof(zw_value_t);
        memcpy(s_values.values, values, count * sizeof(zw_value_t));
        esp_err_t err = nvs_set_blob(h, key, &s_values, 4 + count * sizeof(zw_value_t));
        if (err == ESP_OK) err = nvs_commit(h);
        if (err != ESP_OK) ESP_LOGW(TAG, "save values of node %u: %s", node_id, esp_err_to_name(err));
    }
    nvs_close(h);
}

typedef struct {
    uint8_t version;
    uint8_t count;
    uint16_t size;
    zw_rule_t rules[ZW_MAX_RULES];
} rules_blob_t;
EXT_RAM_BSS_ATTR static rules_blob_t s_rules; /* driver task only */

/* Open the registry for writing, bound to home_id: a registry of another network is wiped. */
static esp_err_t open_registry(uint32_t home_id, nvs_handle_t *h)
{
    /* Home ID 0 = the stick hasn't reported one yet: never let that wipe the real registry. */
    if (!home_id) return ESP_ERR_INVALID_STATE;
    esp_err_t err = reg_open( NVS_READWRITE, h);
    if (err != ESP_OK) return err;
    uint32_t stored_home = 0;
    nvs_get_u32(*h, "home", &stored_home);
    if (stored_home != home_id) {
        if (stored_home) nvs_erase_all(*h); /* other network: its nodes and rules don't apply */
        nvs_set_u32(*h, "home", home_id);
    }
    return ESP_OK;
}

void storage_save_rules(void *ctx, uint32_t home_id, const zw_rule_t *rules, uint8_t count)
{
    nvs_handle_t h;
    if (open_registry(home_id, &h) != ESP_OK) return;
    if (count > ZW_MAX_RULES) count = ZW_MAX_RULES;
    s_rules.version = ZW_RULE_VERSION;
    s_rules.count = count;
    s_rules.size = sizeof(zw_rule_t);
    memcpy(s_rules.rules, rules, count * sizeof(zw_rule_t));
    esp_err_t err = nvs_set_blob(h, "rules", &s_rules, 4 + count * sizeof(zw_rule_t));
    if (err == ESP_OK) err = nvs_commit(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save rules: %s", esp_err_to_name(err));
    nvs_close(h);
}

static void load_rules(nvs_handle_t h, zw_ctrl_t *c)
{
    size_t len = sizeof(s_rules);
    if (nvs_get_blob(h, "rules", &s_rules, &len) != ESP_OK) return;
    /* older versions only lack fields at the end: copy each entry, zero the rest */
    if (len < 4 || s_rules.version == 0 || s_rules.version > ZW_RULE_VERSION || s_rules.size == 0 ||
        s_rules.size > sizeof(zw_rule_t) || s_rules.count > ZW_MAX_RULES ||
        len != 4 + (size_t)s_rules.count * s_rules.size) {
        ESP_LOGW(TAG, "ignoring incompatible stored rules");
        return;
    }
    if (s_rules.size != sizeof(zw_rule_t)) {
        zw_rule_t *up = calloc(ZW_MAX_RULES, sizeof(zw_rule_t));
        if (!up) return;
        const uint8_t *src = (const uint8_t *)s_rules.rules;
        for (int i = 0; i < s_rules.count; i++) memcpy(&up[i], src + (size_t)i * s_rules.size, s_rules.size);
        memcpy(s_rules.rules, up, ZW_MAX_RULES * sizeof(zw_rule_t));
        free(up);
        ESP_LOGI(TAG, "rules upgraded from version %u", s_rules.version);
    }
    zw_rules_load(c, s_rules.rules, s_rules.count);
    ESP_LOGI(TAG, "loaded %u automation rule(s)", s_rules.count);
}

/* a node's last radio readings (key r<id>), for the signal page after a restart */
void storage_save_radio(void *ctx, uint32_t home_id, uint16_t node_id, const zw_radio_snap_t *r)
{
    nvs_handle_t h;
    if (reg_open(NVS_READWRITE, &h) != ESP_OK) return;
    uint32_t stored_home = 0;
    nvs_get_u32(h, "home", &stored_home);
    if (stored_home == home_id) {
        char key[8];
        snprintf(key, sizeof(key), "r%u", node_id);
        esp_err_t err = nvs_set_blob(h, key, r, sizeof(*r));
        if (err == ESP_OK) err = nvs_commit(h);
        if (err != ESP_OK) ESP_LOGW(TAG, "save radio of node %u: %s", node_id, esp_err_to_name(err));
    }
    nvs_close(h);
}

void storage_load_nodes(void *ctx, zw_ctrl_t *c, uint32_t home_id)
{
    if (fullbackup_load_pending(c, home_id)) return; /* a full backup restore supplies them */
    nvs_handle_t h;
    if (reg_open( NVS_READONLY, &h) != ESP_OK) return;
    uint32_t stored_home = 0;
    if (nvs_get_u32(h, "home", &stored_home) != ESP_OK || stored_home != home_id) {
        if (stored_home) {
            ESP_LOGW(TAG, "registry belongs to home %08lx, controller is %08lx: ignoring",
                     (unsigned long)stored_home, (unsigned long)home_id);
        }
        nvs_close(h);
        return;
    }
    int loaded = 0;
    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find(s_reg_part, NS_REG, NVS_TYPE_BLOB, &it);
    EXT_RAM_BSS_ATTR static node_blob_t blob; /* runs in driver task only */
    EXT_RAM_BSS_ATTR static zw_node_info_t up;
    while (err == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        size_t len = sizeof(blob);
        /* an older layout is read as is and upgraded (the new fields start zeroed) */
        if (info.key[0] == 'n' && nvs_get_blob(h, info.key, &blob, &len) == ESP_OK && len >= 4 &&
            blob.size == len - 4 && zw_node_info_upgrade(&up, &blob.info, blob.size, blob.version)) {
            blob.info = up;
            zw_ctrl_restore_node(c, &blob.info);
            loaded++;
            char vkey[8];
            snprintf(vkey, sizeof(vkey), "v%u", blob.info.id);
            size_t vlen = sizeof(s_values);
            if (nvs_get_blob(h, vkey, &s_values, &vlen) == ESP_OK && vlen >= 4 &&
                s_values.version == ZW_VALUE_VERSION && s_values.size == sizeof(zw_value_t) &&
                s_values.count <= ZW_MAX_VALUES && vlen == 4 + s_values.count * sizeof(zw_value_t)) {
                zw_ctrl_restore_values(c, blob.info.id, s_values.values, s_values.count);
            }
            zw_radio_snap_t radio;
            size_t rlen = sizeof(radio);
            snprintf(vkey, sizeof(vkey), "r%u", blob.info.id);
            if (nvs_get_blob(h, vkey, &radio, &rlen) == ESP_OK && rlen == sizeof(radio))
                zw_ctrl_restore_radio(c, blob.info.id, &radio);
        } else if (info.key[0] == 'n') {
            ESP_LOGW(TAG, "skipping incompatible registry entry %s", info.key);
        }
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    load_rules(h, c);
    nvs_close(h);
    ESP_LOGI(TAG, "restored %d node(s) for home %08lx", loaded, (unsigned long)home_id);
}

void storage_save_node(void *ctx, uint32_t home_id, const zw_node_info_t *info)
{
    nvs_handle_t h;
    if (open_registry(home_id, &h) != ESP_OK) return;
    EXT_RAM_BSS_ATTR static node_blob_t blob;
    blob.version = ZW_NODE_INFO_VERSION;
    blob.size = sizeof(blob.info);
    blob.info = *info;
    char key[8];
    snprintf(key, sizeof(key), "n%u", info->id);
    esp_err_t err = nvs_set_blob(h, key, &blob, sizeof(blob));
    if (err == ESP_OK) err = nvs_commit(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save node %u: %s", info->id, esp_err_to_name(err));
    nvs_close(h);
}

void storage_delete_node(void *ctx, uint32_t home_id, uint16_t node_id)
{
    nvs_handle_t h;
    if (reg_open( NVS_READWRITE, &h) != ESP_OK) return;
    char key[8];
    snprintf(key, sizeof(key), "n%u", node_id);
    nvs_erase_key(h, key);
    snprintf(key, sizeof(key), "v%u", node_id);
    nvs_erase_key(h, key);
    snprintf(key, sizeof(key), "r%u", node_id);
    nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

esp_err_t storage_clear_nodes(void)
{
    nvs_handle_t h;
    esp_err_t err = reg_open( NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t storage_get_str(const char *ns, const char *key, char *buf, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    err = nvs_get_str(h, key, buf, &len);
    nvs_close(h);
    return err;
}

esp_err_t storage_set_str(const char *ns, const char *key, const char *value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t storage_erase_key(const char *ns, const char *key)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(h, key);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* The hub's settings registry (names, areas, hidden): JSON, not tied to one Z-Wave network. */
#define NS_HUB "hub"

char *storage_load_registry(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "registry", NULL, &len) == ESP_OK && len > 0 && len < 256 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "registry", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_registry(void *ctx, const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "registry", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "hub settings not saved: %s", esp_err_to_name(err));
}

/* entity automations (hub_auto.h) as JSON */
char *storage_load_autos(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "autos", NULL, &len) == ESP_OK && len > 0 && len < 256 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "autos", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_autos(void *ctx, const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "autos", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "automations not saved: %s", esp_err_to_name(err));
}

/* IP cameras (cam_model.h) as JSON, passwords included */
char *storage_load_cams(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "cams", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "cams", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_cams(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "cams", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "cameras not saved: %s", esp_err_to_name(err));
}

/* Kasa plugs (kasa_model.h) as JSON */
char *storage_load_kasa(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "kasa", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "kasa", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_kasa(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "kasa", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "plugs not saved: %s", esp_err_to_name(err));
}

/* Tuya devices (tuya_model.h), with their local keys, as JSON */
char *storage_load_tuya(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "tuya", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "tuya", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_tuya(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "tuya", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "Tuya devices not saved: %s", esp_err_to_name(err));
}

/* Tasmota / Shelly relays (netplug_model.h) as JSON */
char *storage_load_plugs(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "plugs", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "plugs", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_plugs(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "plugs", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "Tasmota / Shelly devices not saved: %s", esp_err_to_name(err));
}

/* Tracked phones (presence_model.h) as JSON */
char *storage_load_presence(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "presence", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "presence", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_presence(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "presence", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "tracked devices not saved: %s", esp_err_to_name(err));
}

/* Bluetooth Mesh lights (meshlight_model.h) as JSON */
char *storage_load_blob(const char *key)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, key, NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, key, buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_blob(const char *key, const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, key, json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "%s not saved: %s", key, esp_err_to_name(err));
}

char *storage_load_mesh(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "mesh", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "mesh", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_mesh(const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "mesh", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "mesh lights not saved: %s", esp_err_to_name(err));
}

/* device groups (hub_group.h) as JSON */
char *storage_load_groups(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, "groups", NULL, &len) == ESP_OK && len > 0 && len < 64 * 1024) {
        buf = malloc(len + 1);
        if (buf && nvs_get_blob(h, "groups", buf, &len) == ESP_OK) {
            buf[len] = 0;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    nvs_close(h);
    return buf;
}

void storage_save_groups(void *ctx, const char *json)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_HUB, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "groups", json, strlen(json));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "groups not saved: %s", esp_err_to_name(err));
}

/* ---- Security 2 keys and the SmartStart list ---- */
#define NS_SEC "zwsec"

typedef struct {
    uint8_t version, mask, pad[2];
    uint8_t keys[S2_KEY_COUNT][16];
} s2_keys_blob_t;

bool storage_load_s2_keys(uint8_t pnk[S2_KEY_COUNT][16], uint8_t *mask)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_SEC, NVS_READONLY, &h) != ESP_OK) return false;
    s2_keys_blob_t b;
    size_t len = sizeof(b);
    bool ok = nvs_get_blob(h, "keys", &b, &len) == ESP_OK && len == sizeof(b) && b.version == 1 && b.mask;
    nvs_close(h);
    if (ok) {
        memcpy(pnk, b.keys, sizeof(b.keys));
        *mask = b.mask;
    }
    memset(&b, 0, sizeof(b));
    return ok;
}

void storage_save_s2_keys(void *ctx, const uint8_t pnk[S2_KEY_COUNT][16], uint8_t mask)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_SEC, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save S2 keys: %s", esp_err_to_name(err));
        return;
    }
    s2_keys_blob_t b = {.version = 1, .mask = mask};
    memcpy(b.keys, pnk, sizeof(b.keys));
    err = nvs_set_blob(h, "keys", &b, sizeof(b));
    if (err == ESP_OK) err = nvs_commit(h);
    memset(&b, 0, sizeof(b));
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save S2 keys: %s", esp_err_to_name(err));
}

typedef struct {
    uint16_t version, size;
    uint8_t count, pad[3];
    zw_prov_t list[ZW_MAX_PROV];
} prov_blob_t;

int storage_load_prov(zw_prov_t *list, int max)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(s_reg_part, NS_SEC, NVS_READONLY, &h) != ESP_OK) return 0;
    prov_blob_t *b = calloc(1, sizeof(*b));
    int n = 0;
    size_t len = sizeof(*b);
    if (b && nvs_get_blob(h, "prov", b, &len) == ESP_OK && b->version == ZW_PROV_VERSION &&
        b->size == sizeof(zw_prov_t) && b->count <= ZW_MAX_PROV && len == 8 + b->count * sizeof(zw_prov_t)) {
        n = b->count < max ? b->count : max;
        memcpy(list, b->list, (size_t)n * sizeof(zw_prov_t));
    }
    free(b);
    nvs_close(h);
    return n;
}

void storage_save_prov(void *ctx, const zw_prov_t *list, uint8_t count)
{
    nvs_handle_t h;
    if (count > ZW_MAX_PROV) count = ZW_MAX_PROV;
    esp_err_t err = nvs_open_from_partition(s_reg_part, NS_SEC, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save SmartStart list: %s", esp_err_to_name(err));
        return;
    }
    prov_blob_t *b = calloc(1, sizeof(*b));
    if (b) {
        b->version = ZW_PROV_VERSION;
        b->size = sizeof(zw_prov_t);
        b->count = count;
        memcpy(b->list, list, count * sizeof(zw_prov_t));
        err = nvs_set_blob(h, "prov", b, 8 + count * sizeof(zw_prov_t));
        if (err == ESP_OK) err = nvs_commit(h);
        free(b);
    }
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save SmartStart list: %s", esp_err_to_name(err));
}
