#include "tuya_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

const uint8_t TUYA_UDP_KEY[16] = {0x6c, 0x1e, 0xc8, 0xe2, 0xbb, 0x9b, 0xb5, 0x9a,
                                  0xb5, 0x0b, 0x0d, 0xaf, 0x64, 0x9b, 0x41, 0x0a};

uint32_t tuya_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

size_t tuya_frame_build(uint32_t seq, uint32_t cmd, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    size_t total = 16 + plen + 8;
    if (total > cap) return 0;
    put32(out, 0x000055aa);
    put32(out + 4, seq);
    put32(out + 8, cmd);
    put32(out + 12, (uint32_t)(plen + 8));
    if (plen) memmove(out + 16, payload, plen);
    put32(out + 16 + plen, tuya_crc32(out, 16 + plen));
    put32(out + 20 + plen, 0x0000aa55);
    return total;
}

int tuya_frame_parse(const uint8_t *buf, size_t len, tuya_frame_t *f)
{
    if (len < 4) return 0;
    if (get32(buf) != 0x000055aa) return -1;
    if (len < 16) return 0;
    uint32_t n = get32(buf + 12);
    if (n < 8 || n > 64 * 1024) return -1;
    size_t total = 16 + (size_t)n;
    if (len < total) return 0;
    if (get32(buf + total - 4) != 0x0000aa55) return -1;
    if (tuya_crc32(buf, total - 8) != get32(buf + total - 8)) return -1;
    f->seq = get32(buf + 4);
    f->cmd = get32(buf + 8);
    f->payload = buf + 16;
    f->plen = n - 8;
    return (int)total;
}

/* in[n] decrypted into out (room for n + 1), or, when that fails and it looks like JSON, as it
 * is (protocol 3.1 sends plain JSON; a ciphertext can start with '{' too, so decrypt first).
 * Returns the length, or -1. */
static int plain_or_decrypted(const uint8_t key[16], const uint8_t *in, size_t n, uint8_t *out)
{
    memcpy(out, in, n);
    int m = n % 16 == 0 ? tuya_decrypt(key, out, n) : -1;
    if (m > 0 && out[0] == '{') return m;
    if (in[0] == '{' && in[n - 1] == '}') {
        memcpy(out, in, n);
        return (int)n;
    }
    return -1;
}

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

bool tuya_discovery_json(const char *json, tuya_found_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *o = cJSON_Parse(json);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return false;
    }
    const char *id = str_of(o, "gwId"), *ip = str_of(o, "ip");
    bool ok = id && *id && strlen(id) < TUYA_ID_LEN && ip && strlen(ip) < sizeof(out->ip);
    if (ok) {
        copy(out->id, sizeof(out->id), id);
        copy(out->ip, sizeof(out->ip), ip);
        const char *pk = str_of(o, "productKey"), *v = str_of(o, "version");
        if (pk && strlen(pk) < sizeof(out->product)) copy(out->product, sizeof(out->product), pk);
        if (v && strlen(v) < sizeof(out->version)) copy(out->version, sizeof(out->version), v);
    }
    cJSON_Delete(o);
    return ok;
}

bool tuya_discovery_decode(const uint8_t *pkt, size_t len, tuya_found_t *out)
{
    const uint8_t *p = pkt;
    size_t n = len;
    tuya_frame_t f;
    if (tuya_frame_parse(pkt, len, &f) > 0) {
        p = f.payload, n = f.plen;
        if (n % 16 == 4) p += 4, n -= 4; /* a return code before the data */
    }
    if (!n || n > 1024) return false;
    char *buf = malloc(n + 1);
    if (!buf) return false;
    int m = plain_or_decrypted(TUYA_UDP_KEY, p, n, (uint8_t *)buf);
    bool ok = false;
    if (m > 0) {
        buf[m] = 0;
        ok = tuya_discovery_json(buf, out);
    }
    free(buf);
    return ok;
}

/* productKeys seen for products Tuya users have documented */
static const struct {
    const char *key, *name;
} PRODUCTS[] = {
    {"ebb820c3cd7beefe10lhkg", "Sunbeam heated mattress pad"},
};

const char *tuya_product_name(const char *product_key)
{
    for (size_t i = 0; product_key && i < sizeof(PRODUCTS) / sizeof(PRODUCTS[0]); i++)
        if (!strcmp(product_key, PRODUCTS[i].key)) return PRODUCTS[i].name;
    return NULL;
}

size_t tuya_message33(const uint8_t key[16], uint32_t seq, uint32_t cmd, const char *dev_id, uint32_t t,
                      const cJSON *dps, uint8_t *out, size_t cap)
{
    cJSON *o = cJSON_CreateObject();
    if (cmd == TUYA_CMD_DP_QUERY) cJSON_AddStringToObject(o, "gwId", dev_id);
    cJSON_AddStringToObject(o, "devId", dev_id);
    cJSON_AddStringToObject(o, "uid", dev_id);
    char ts[12];
    snprintf(ts, sizeof(ts), "%lu", (unsigned long)t);
    cJSON_AddStringToObject(o, "t", ts);
    cJSON_AddItemToObject(o, "dps", dps ? cJSON_Duplicate(dps, 1) : cJSON_CreateObject());
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!json) return 0;
    size_t jl = strlen(json);
    /* a query goes bare; other commands get the version header before the encrypted data */
    size_t hdr = cmd == TUYA_CMD_DP_QUERY || cmd == TUYA_CMD_HEARTBEAT ? 0 : 15;
    size_t need = 16 + hdr + (jl / 16 + 1) * 16 + 8;
    if (need > cap) {
        cJSON_free(json);
        return 0;
    }
    uint8_t *pl = out + 16;
    if (hdr) {
        memcpy(pl, "3.3", 3);
        memset(pl + 3, 0, 12);
    }
    size_t el = tuya_encrypt(key, (const uint8_t *)json, jl, pl + hdr);
    cJSON_free(json);
    return tuya_frame_build(seq, cmd, pl, hdr + el, out, cap);
}

char *tuya_payload33(const uint8_t key[16], const tuya_frame_t *f)
{
    const uint8_t *p = f->payload;
    size_t n = f->plen;
    /* [4-byte return code] ["3.3" + 12 zero bytes] encrypted blocks: the length tells which */
    if (n >= 4 && (n % 16 == 4 || n % 16 == 3)) p += 4, n -= 4;
    if (n >= 15 && n % 16 == 15 && !memcmp(p, "3.", 2)) p += 15, n -= 15;
    if (!n) return NULL;
    uint8_t *buf = malloc(n + 1);
    if (!buf) return NULL;
    int m = plain_or_decrypted(key, p, n, buf);
    if (m <= 0) {
        free(buf);
        return NULL;
    }
    buf[m] = 0;
    return (char *)buf;
}
