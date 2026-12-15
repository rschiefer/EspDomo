/* One-file backup of the hub. See zw_fullbackup.h. */
#include "zw_fullbackup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "zw_internal.h"

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *zw_base64_encode(const uint8_t *data, size_t len)
{
    size_t out_len = (len + 2) / 3 * 4;
    char *o = malloc(out_len + 1), *p = o;
    if (!o) return NULL;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        *p++ = B64[v >> 18 & 63];
        *p++ = B64[v >> 12 & 63];
        *p++ = i + 1 < len ? B64[v >> 6 & 63] : '=';
        *p++ = i + 2 < len ? B64[v & 63] : '=';
    }
    *p = 0;
    return o;
}

static int b64_val(char ch)
{
    const char *f = ch ? strchr(B64, ch) : NULL;
    return f ? (int)(f - B64) : -1;
}

uint8_t *zw_base64_decode(const char *s, size_t *len)
{
    size_t n = strlen(s);
    if (n % 4) return NULL;
    size_t pad = n >= 1 && s[n - 1] == '=' ? (n >= 2 && s[n - 2] == '=' ? 2 : 1) : 0;
    size_t out_len = n / 4 * 3 - pad;
    uint8_t *o = malloc(out_len ? out_len : 1);
    if (!o) return NULL;
    size_t k = 0;
    for (size_t i = 0; i < n; i += 4) {
        bool last = i + 4 == n;
        int a = b64_val(s[i]), b = b64_val(s[i + 1]);
        int c = last && pad == 2 ? 0 : b64_val(s[i + 2]);
        int d = last && pad >= 1 ? 0 : b64_val(s[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) {
            free(o);
            return NULL;
        }
        uint32_t v = (uint32_t)a << 18 | (uint32_t)b << 12 | (uint32_t)c << 6 | (uint32_t)d;
        o[k++] = (uint8_t)(v >> 16);
        if (k < out_len) o[k++] = (uint8_t)(v >> 8);
        if (k < out_len) o[k++] = (uint8_t)v;
    }
    *len = out_len;
    return o;
}

static void add_b64(cJSON *o, const char *key, const void *data, size_t len)
{
    char *s = zw_base64_encode(data, len);
    if (s) cJSON_AddStringToObject(o, key, s);
    free(s);
}

cJSON *zw_fullbackup_export(const zw_ctrl_t *c, const uint8_t *nvm, size_t nvm_len)
{
    if (!c->info.home_id || !nvm || !nvm_len) return NULL;
    cJSON *o = cJSON_CreateObject();
    char hex[12];
    snprintf(hex, sizeof(hex), "%08lx", (unsigned long)c->info.home_id);
    cJSON_AddStringToObject(o, "format", ZW_FULLBACKUP_FORMAT);
    cJSON_AddNumberToObject(o, "version", ZW_FULLBACKUP_VERSION);
    cJSON_AddStringToObject(o, "home_id", hex);
    cJSON *stick = cJSON_AddObjectToObject(o, "stick");
    cJSON_AddStringToObject(stick, "version", c->info.version);
    cJSON_AddNumberToObject(stick, "size", (double)nvm_len);
    add_b64(stick, "nvm", nvm, nvm_len);
    cJSON *ni = cJSON_AddObjectToObject(o, "node_info");
    cJSON_AddNumberToObject(ni, "version", ZW_NODE_INFO_VERSION);
    cJSON_AddNumberToObject(ni, "size", sizeof(zw_node_info_t));
    cJSON *nodes = cJSON_AddArrayToObject(o, "nodes");
    for (int i = 0; i < c->node_count; i++) {
        const zw_node_info_t *in = &c->nodes[i]->info;
        cJSON *n = cJSON_CreateObject();
        cJSON_AddNumberToObject(n, "id", in->id);
        add_b64(n, "info", in, sizeof(*in));
        cJSON_AddItemToArray(nodes, n);
    }
    /* Security 2: the network keys (secret, like the rest of this file) and SmartStart list */
    if (c->s2_key_mask) {
        cJSON *keys = cJSON_AddArrayToObject(o, "s2_keys");
        for (int i = 0; i < S2_KEY_COUNT; i++) {
            if (!(c->s2_key_mask & (1u << i))) {
                cJSON_AddItemToArray(keys, cJSON_CreateNull());
                continue;
            }
            char h[33];
            for (int j = 0; j < 16; j++) snprintf(h + 2 * j, 3, "%02x", c->s2_pnk[i][j]);
            cJSON_AddItemToArray(keys, cJSON_CreateString(h));
            zw_wipe(h, sizeof(h));
        }
    }
    if (c->prov_count) {
        cJSON *pl = cJSON_AddArrayToObject(o, "smartstart");
        for (int i = 0; i < c->prov_count; i++) {
            const zw_prov_t *e = &c->prov[i];
            cJSON *x = cJSON_CreateObject();
            char dsk[48];
            zw_dsk_to_str(e->dsk, dsk);
            cJSON_AddStringToObject(x, "dsk", dsk);
            cJSON_AddNumberToObject(x, "classes", e->classes);
            cJSON_AddNumberToObject(x, "protocol", e->protocol);
            cJSON_AddBoolToObject(x, "active", e->active);
            cJSON_AddNumberToObject(x, "node", e->node_id);
            cJSON_AddNumberToObject(x, "manufacturer_id", e->manufacturer_id);
            cJSON_AddNumberToObject(x, "product_type", e->product_type);
            cJSON_AddNumberToObject(x, "product_id", e->product_id);
            cJSON_AddStringToObject(x, "name", e->name);
            cJSON_AddItemToArray(pl, x);
        }
    }
    cJSON_AddItemToObject(o, "settings", zw_api_export_json(c));
    return o;
}

static int hexval(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool hex16(const char *s, uint8_t out[16])
{
    if (!s || strlen(s) != 32) return false;
    for (int i = 0; i < 16; i++) {
        int a = hexval(s[2 * i]), b = hexval(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

static double num_of(const cJSON *o, const char *key, double def);
static const char *str_of(const cJSON *o, const char *key);

/* the S2 keys and SmartStart list from a backup file (if it has them) */
static void load_security(zw_ctrl_t *c, const cJSON *doc)
{
    const cJSON *keys = cJSON_GetObjectItemCaseSensitive(doc, "s2_keys");
    if (cJSON_IsArray(keys)) {
        uint8_t pnk[S2_KEY_COUNT][16];
        uint8_t mask = 0;
        for (int i = 0; i < S2_KEY_COUNT; i++) {
            const cJSON *k = cJSON_GetArrayItem(keys, i);
            if (cJSON_IsString(k) && hex16(k->valuestring, pnk[i])) mask |= (uint8_t)(1u << i);
        }
        if (mask) {
            zw_ctrl_s2_set_keys(c, (const uint8_t(*)[16])pnk, mask);
            if (c->hooks.save_s2_keys) c->hooks.save_s2_keys(c->hooks.ctx, (const uint8_t(*)[16])pnk, mask);
        }
        zw_wipe(pnk, sizeof(pnk));
    }
    const cJSON *pl = cJSON_GetObjectItemCaseSensitive(doc, "smartstart");
    if (!cJSON_IsArray(pl)) return;
    zw_prov_t *list = calloc(ZW_MAX_PROV, sizeof(zw_prov_t));
    if (!list) return;
    uint8_t n = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, pl)
    {
        if (n >= ZW_MAX_PROV) break;
        zw_prov_t *e = &list[n];
        if (!zw_dsk_parse(str_of(x, "dsk") ? str_of(x, "dsk") : "", e->dsk)) continue;
        e->classes = (uint8_t)num_of(x, "classes", 0);
        e->protocol = num_of(x, "protocol", 0) == 1 ? 1 : 0;
        e->active = cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(x, "active")) ? 0 : 1;
        double node = num_of(x, "node", 0);
        e->node_id = node >= 1 && node <= 4000 ? (uint16_t)node : 0;
        e->manufacturer_id = (uint16_t)num_of(x, "manufacturer_id", 0);
        e->product_type = (uint16_t)num_of(x, "product_type", 0);
        e->product_id = (uint16_t)num_of(x, "product_id", 0);
        const char *nm = str_of(x, "name");
        if (nm) zw_utf8_copy(e->name, sizeof(e->name), nm);
        n++;
    }
    zw_ctrl_prov_restore(c, list, n);
    if (c->hooks.save_prov) c->hooks.save_prov(c->hooks.ctx, c->prov, c->prov_count);
    free(list);
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static double num_of(const cJSON *o, const char *key, double def)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(x) ? x->valuedouble : def;
}

static bool parse_home(const cJSON *doc, uint32_t *home)
{
    const char *h = str_of(doc, "home_id");
    char *end;
    if (!h || strlen(h) != 8) return false;
    unsigned long v = strtoul(h, &end, 16);
    if (*end || !v) return false;
    *home = (uint32_t)v;
    return true;
}

bool zw_fullbackup_home(const cJSON *doc, uint32_t *home_id, bool *has_stick)
{
    const cJSON *stick = cJSON_GetObjectItemCaseSensitive(doc, "stick");
    *has_stick = str_of(stick, "nvm") != NULL;
    *home_id = 0;
    return parse_home(doc, home_id);
}

const char *zw_fullbackup_check(const zw_ctrl_t *c, const cJSON *doc, uint8_t **nvm, size_t *nvm_len,
                                uint32_t *home_id)
{
    *nvm = NULL;
    if (!cJSON_IsObject(doc)) return "not a backup file";
    const char *fmt = str_of(doc, "format");
    /* "espzwave-backup": files from before the project was renamed */
    if (!fmt || (strcmp(fmt, ZW_FULLBACKUP_FORMAT) && strcmp(fmt, "espzwave-backup"))) return "not an EspDomo backup file";
    if (num_of(doc, "version", 0) != ZW_FULLBACKUP_VERSION) return "backup file version not supported";
    if (!parse_home(doc, home_id)) return "backup file has no valid home_id";
    const cJSON *stick = cJSON_GetObjectItemCaseSensitive(doc, "stick");
    const char *ver = str_of(stick, "version"), *b64 = str_of(stick, "nvm");
    if (!ver || !b64) return "backup file has no controller (stick) backup";
    if (strcmp(ver, c->info.version)) {
        static char why[96];
        snprintf(why, sizeof(why), "backup is from %s, this stick runs %s: restore needs the same version", ver,
                 c->info.version[0] ? c->info.version : "an unknown version");
        return why;
    }
    *nvm = zw_base64_decode(b64, nvm_len);
    if (!*nvm) return "controller backup in the file is damaged (base64)";
    if ((double)*nvm_len != num_of(stick, "size", -1)) {
        free(*nvm);
        *nvm = NULL;
        return "controller backup in the file is damaged (size)";
    }
    const cJSON *nodes = cJSON_GetObjectItemCaseSensitive(doc, "nodes");
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(doc, "settings");
    if ((nodes && !cJSON_IsArray(nodes)) || (settings && !cJSON_IsObject(settings))) {
        free(*nvm);
        *nvm = NULL;
        return "backup file is damaged (nodes / settings)";
    }
    return NULL;
}

int zw_fullbackup_load(zw_ctrl_t *c, const cJSON *doc, uint32_t home_id)
{
    uint32_t home;
    if (!parse_home(doc, &home) || home != home_id) return -1;
    const cJSON *ni = cJSON_GetObjectItemCaseSensitive(doc, "node_info");
    double ni_ver = num_of(ni, "version", -1), ni_size = num_of(ni, "size", -1);
    /* this layout, or the one before S2 (upgraded) */
    bool same_layout = (ni_ver == ZW_NODE_INFO_VERSION && ni_size == (double)sizeof(zw_node_info_t)) ||
                       (ni_ver == 4 && ni_size == (double)ZW_NODE_INFO_V4_SIZE);
    load_security(c, doc);
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(doc, "settings");
    const cJSON *names = cJSON_GetObjectItemCaseSensitive(settings, "nodes");
    int restored = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(doc, "nodes"))
    {
        double id = num_of(it, "id", 0);
        if (id < 1 || id > 4000) continue;
        zw_node_info_t info;
        memset(&info, 0, sizeof(info));
        size_t len = 0;
        const char *b64 = str_of(it, "info");
        uint8_t *raw = same_layout && b64 ? zw_base64_decode(b64, &len) : NULL;
        if (!(raw && len == (size_t)ni_size && zw_node_info_upgrade(&info, raw, len, (unsigned)ni_ver))) {
            memset(&info, 0, sizeof(info));
            /* another firmware's layout: keep the device's name and room, interview it again */
            info.state = ZW_NODE_NEW;
            const cJSON *nm;
            cJSON_ArrayForEach(nm, names)
            {
                if (num_of(nm, "id", 0) != id) continue;
                const char *s = str_of(nm, "name"), *l = str_of(nm, "location");
                if (s) zw_utf8_copy(info.name, sizeof(info.name), s);
                if (l) zw_utf8_copy(info.location, sizeof(info.location), l);
            }
        }
        free(raw);
        if (info.id != (uint16_t)id) info.id = (uint16_t)id; /* the record's id is the array's */
        zw_ctrl_restore_node(c, &info);
        zw_node_t *n = zw_ctrl_node(c, info.id);
        if (n) {
            ctrl_save_node(c, n);
            restored++;
        }
    }
    /* automations: parsed like an import; a rule the firmware can't read is left out */
    zw_rule_t *rules = calloc(ZW_MAX_RULES, sizeof(zw_rule_t));
    int n_rules = 0, bad = 0;
    if (rules) {
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(settings, "rules"))
        {
            if (n_rules >= ZW_MAX_RULES) break;
            if (zw_api_rule_from_json((cJSON *)it, &rules[n_rules])) bad++;
            else n_rules++;
        }
        zw_rules_replace(c, rules, n_rules); /* also saved through the hooks */
        free(rules);
    }
    ctrl_log(c, 0, "restored from backup file: %d device record(s)%s, %d automation(s)%s", restored,
             same_layout ? "" : " (names only: devices will be interviewed again)", n_rules,
             bad ? " (some could not be read)" : "");
    return restored;
}
