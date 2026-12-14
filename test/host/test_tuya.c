/* tuya_proto: AES, frames, discovery broadcasts, 3.3 messages. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "testing.h"
#include "tuya_proto.h"

static void hex(const char *s, uint8_t *out)
{
    for (size_t i = 0; s[2 * i]; i++) sscanf(s + 2 * i, "%2hhx", &out[i]);
}

TEST(tuya_aes_and_crc)
{
    /* FIPS-197 appendix C.1 */
    uint8_t key[16], pt[16], ct[16], want[16], back[16];
    hex("000102030405060708090a0b0c0d0e0f", key);
    hex("00112233445566778899aabbccddeeff", pt);
    hex("69c4e0d86a7b0430d8cdb78070b4c55a", want);
    tuya_aes_ecb(key, pt, ct, 16, true);
    CHECK(!memcmp(ct, want, 16));
    tuya_aes_ecb(key, ct, back, 16, false);
    CHECK(!memcmp(back, pt, 16));
    /* PKCS#7: a whole block of padding when the length is a multiple of 16 */
    uint8_t buf[64];
    CHECK_EQ((int)tuya_encrypt(key, pt, 16, buf), 32);
    CHECK_EQ(tuya_decrypt(key, buf, 32), 16);
    CHECK(!memcmp(buf, pt, 16));
    CHECK_EQ((int)tuya_encrypt(key, (const uint8_t *)"hello", 5, buf), 16);
    CHECK_EQ(tuya_decrypt(key, buf, 16), 5);
    buf[3] ^= 1; /* wrong data: bad padding */
    tuya_encrypt(key, (const uint8_t *)"hello", 5, buf);
    buf[15] ^= 0x55;
    CHECK_EQ(tuya_decrypt(key, buf, 16), -1);
    CHECK_EQ(tuya_decrypt(key, buf, 15), -1);
    CHECK_EQ((long long)tuya_crc32((const uint8_t *)"123456789", 9), 0xCBF43926LL);
}

TEST(tuya_frames)
{
    uint8_t f[64], p[] = {1, 2, 3};
    size_t n = tuya_frame_build(7, TUYA_CMD_HEARTBEAT, p, 3, f, sizeof(f));
    CHECK_EQ((int)n, 27);
    tuya_frame_t fr;
    CHECK_EQ(tuya_frame_parse(f, n, &fr), 27);
    CHECK_EQ((int)fr.seq, 7);
    CHECK_EQ((int)fr.cmd, TUYA_CMD_HEARTBEAT);
    CHECK_EQ((int)fr.plen, 3);
    CHECK(!memcmp(fr.payload, p, 3));
    CHECK_EQ(tuya_frame_parse(f, 20, &fr), 0); /* more to come */
    f[17] ^= 1;
    CHECK_EQ(tuya_frame_parse(f, n, &fr), -1); /* checksum */
    CHECK_EQ(tuya_frame_parse((const uint8_t *)"HTTP/1.1", 8, &fr), -1);
    CHECK_EQ((int)tuya_frame_build(1, 1, p, 3, f, 20), 0);
}

static size_t udp_packet(const char *json, bool retcode, uint8_t *out)
{
    uint8_t pl[512];
    size_t off = retcode ? 4 : 0;
    memset(pl, 0, 4);
    size_t el = tuya_encrypt(TUYA_UDP_KEY, (const uint8_t *)json, strlen(json), pl + off);
    return tuya_frame_build(0, TUYA_CMD_UDP, pl, off + el, out, 600);
}

TEST(tuya_discovery)
{
    const char *json = "{\"ip\":\"192.168.1.98\",\"gwId\":\"eb0123456789abcdefgh\",\"active\":2,\"ability\":0,\"mode\":0,"
                       "\"encrypt\":true,\"productKey\":\"ebb820c3cd7beefe10lhkg\",\"version\":\"3.3\"}";
    uint8_t pkt[600];
    tuya_found_t t;
    for (int rc = 0; rc < 2; rc++) {
        size_t n = udp_packet(json, rc, pkt);
        CHECK(tuya_discovery_decode(pkt, n, &t));
        CHECK_STR(t.ip, "192.168.1.98");
        CHECK_STR(t.id, "eb0123456789abcdefgh");
        CHECK_STR(t.product, "ebb820c3cd7beefe10lhkg");
        CHECK_STR(t.version, "3.3");
    }
    CHECK_STR(tuya_product_name(t.product), "Sunbeam heated mattress pad");
    CHECK(tuya_product_name("keyunknown000000") == NULL);
    /* protocol 3.1 on port 6666: plain JSON in the frame */
    const char *plain = "{\"ip\":\"192.168.1.5\",\"gwId\":\"0120abc\",\"productKey\":\"x\",\"version\":\"3.1\"}";
    size_t n = tuya_frame_build(0, TUYA_CMD_UDP, (const uint8_t *)plain, strlen(plain), pkt, sizeof(pkt));
    CHECK(tuya_discovery_decode(pkt, n, &t));
    CHECK_STR(t.version, "3.1");
    /* a bare encrypted payload, and junk */
    n = tuya_encrypt(TUYA_UDP_KEY, (const uint8_t *)json, strlen(json), pkt);
    CHECK(tuya_discovery_decode(pkt, n, &t));
    CHECK(!tuya_discovery_decode((const uint8_t *)"garbage-garbage!", 16, &t));
    CHECK(!tuya_discovery_json("{\"ip\":\"1.2.3.4\"}", &t)); /* no id */
}

TEST(tuya_messages33)
{
    uint8_t key[16];
    memcpy(key, "0123456789abcdef", 16);
    cJSON *dps = cJSON_Parse("{\"14\":true,\"20\":\"level_3\"}");
    uint8_t out[512];
    size_t n = tuya_message33(key, 5, TUYA_CMD_CONTROL, "devid1", 1700000000, dps, out, sizeof(out));
    cJSON_Delete(dps);
    CHECK(n > 0);
    tuya_frame_t f;
    CHECK_EQ(tuya_frame_parse(out, n, &f), (int)n);
    CHECK_EQ((int)f.cmd, TUYA_CMD_CONTROL);
    CHECK(!memcmp(f.payload, "3.3\0\0\0\0\0\0\0\0\0\0\0\0", 15)); /* the version header, in the clear */
    char *j = tuya_payload33(key, &f);
    CHECK_STR(j, "{\"devId\":\"devid1\",\"uid\":\"devid1\",\"t\":\"1700000000\",\"dps\":{\"14\":true,\"20\":\"level_3\"}}");
    free(j);
    /* a query: no header, gwId too */
    n = tuya_message33(key, 6, TUYA_CMD_DP_QUERY, "devid1", 1, NULL, out, sizeof(out));
    CHECK_EQ(tuya_frame_parse(out, n, &f), (int)n);
    CHECK(f.plen % 16 == 0);
    j = tuya_payload33(key, &f);
    CHECK(j && strstr(j, "\"gwId\":\"devid1\"") && strstr(j, "\"dps\":{}"));
    free(j);
    for (uint32_t t = 0; t < 600; t++) { /* some ciphertexts start with '{': still decrypted */
        n = tuya_message33(key, 6, TUYA_CMD_DP_QUERY, "devid1", t, NULL, out, sizeof(out));
        tuya_frame_parse(out, n, &f);
        j = tuya_payload33(key, &f);
        if (!j || !strstr(j, "\"dps\":{}")) {
            CHECK(!"query decoded");
            free(j);
            break;
        }
        free(j);
    }
    CHECK_EQ((int)tuya_message33(key, 1, TUYA_CMD_CONTROL, "devid1", 1, NULL, out, 40), 0);

    /* what the device sends: a return code, then the header and data (a status push), or the
     * data alone (a query's answer), or just the return code (a control's acknowledgement) */
    const char *st = "{\"devId\":\"devid1\",\"dps\":{\"14\":false},\"t\":1700000001}";
    uint8_t pl[256];
    memset(pl, 0, 4);
    memcpy(pl + 4, "3.3\0\0\0\0\0\0\0\0\0\0\0\0", 15);
    size_t el = tuya_encrypt(key, (const uint8_t *)st, strlen(st), pl + 19);
    n = tuya_frame_build(9, TUYA_CMD_STATUS, pl, 19 + el, out, sizeof(out));
    CHECK(tuya_frame_parse(out, n, &f) > 0);
    j = tuya_payload33(key, &f);
    CHECK_STR(j, st);
    free(j);
    el = tuya_encrypt(key, (const uint8_t *)st, strlen(st), pl + 4);
    n = tuya_frame_build(10, TUYA_CMD_DP_QUERY, pl, 4 + el, out, sizeof(out));
    CHECK(tuya_frame_parse(out, n, &f) > 0);
    j = tuya_payload33(key, &f);
    CHECK_STR(j, st);
    free(j);
    n = tuya_frame_build(11, TUYA_CMD_CONTROL, pl, 4, out, sizeof(out));
    CHECK(tuya_frame_parse(out, n, &f) > 0);
    CHECK(tuya_payload33(key, &f) == NULL);
    /* the wrong key: nothing */
    uint8_t wrong[16] = {0};
    el = tuya_encrypt(key, (const uint8_t *)st, strlen(st), pl + 4);
    n = tuya_frame_build(12, TUYA_CMD_DP_QUERY, pl, 4 + el, out, sizeof(out));
    CHECK(tuya_frame_parse(out, n, &f) > 0);
    CHECK(tuya_payload33(wrong, &f) == NULL);
}

#include "tuya_model.h"

static cJSON *obj(const char *s)
{
    return cJSON_Parse(s);
}

static int put(ty_list_t *l, const char *json, char *id, const char **err)
{
    cJSON *b = obj(json);
    *err = ty_put(l, b, id, 16);
    cJSON_Delete(b);
    return *err == NULL;
}

TEST(tuya_list)
{
    static ty_list_t l;
    ty_list_init(&l);
    char id[16];
    const char *err;
    CHECK(!put(&l, "{\"dev_id\":\"abc\"}", id, &err)); /* no key */
    CHECK(!put(&l, "{\"dev_id\":\"abc\",\"key\":\"short\"}", id, &err));
    CHECK(!put(&l, "{\"dev_id\":\"a-b\",\"key\":\"0123456789abcdef\"}", id, &err));
    CHECK(put(&l, "{\"dev_id\":\"eb12\",\"key\":\"0123456789abcdef\",\"ip\":\"10.0.0.5\"}", id, &err));
    CHECK(!strcmp(id, "tuya_1"));
    CHECK(!put(&l, "{\"dev_id\":\"eb12\",\"key\":\"0123456789abcdef\"}", id, &err)); /* twice */
    CHECK(put(&l, "{\"id\":\"tuya_1\",\"name\":\"Bed\"}", id, &err));
    CHECK(!strcmp(l.devs[0].key, "0123456789abcdef")); /* kept */
    CHECK(!put(&l, "{\"id\":\"tuya_1\",\"ip\":\"10.0.0\"}", id, &err));

    cJSON *pub = ty_list_json(&l, false);
    char *s = cJSON_PrintUnformatted(pub);
    CHECK(!strstr(s, "0123456789abcdef")); /* no key without secrets */
    free(s);
    cJSON_Delete(pub);
    cJSON *sec = ty_list_json(&l, true);
    static ty_list_t m;
    CHECK(ty_list_load(&m, sec));
    cJSON_Delete(sec);
    CHECK_EQ(m.count, 1);
    CHECK(!strcmp(m.devs[0].name, "Bed") && !strcmp(m.devs[0].key, "0123456789abcdef") && !strcmp(m.devs[0].ip, "10.0.0.5"));
    CHECK_EQ(m.next_n, 2);
    CHECK(ty_delete(&m, "tuya_1"));
    CHECK_EQ(m.count, 0);
}

static void state(ty_list_t *l, const char *uid, char *st, cJSON **attrs)
{
    *attrs = cJSON_CreateObject();
    st[0] = 0;
    ty_state(l, uid, st, 32, *attrs);
}

TEST(tuya_pad)
{
    static ty_list_t l;
    ty_list_init(&l);
    char id[16], st[32];
    const char *err;
    CHECK(put(&l, "{\"dev_id\":\"pad1\",\"key\":\"0123456789abcdef\"}", id, &err));
    ty_dev_t *d = &l.devs[0];
    cJSON *r = obj("{\"dps\":{\"13\":0,\"14\":true,\"20\":\"level_7\",\"24\":false,\"26\":\"1h30m\",\"28\":3570,"
                   "\"102\":0,\"103\":\"45_Minutes_Before\"}}");
    int ch = ty_set_dps(d, r, 100);
    CHECK(ch & TY_CHANGED_DEVICE);
    CHECK_EQ(ty_set_dps(d, r, 101), 0);
    cJSON_Delete(r);
    CHECK_EQ(ty_kind(d), TY_PAD);

    static hub_device_t dev;
    static hub_entity_t e[24];
    int n = ty_device(&l, 0, &dev, e, 24);
    CHECK_EQ(n, 7); /* 14 20 24 26 28 102 103; 13 is ignored */
    CHECK(!strcmp(dev.model, "Heated mattress pad"));
    CHECK(!strcmp(e[0].unique_id, "tuya_1_dp14") && !strcmp(e[0].domain, "switch") && !strcmp(e[0].name, "Heat"));
    CHECK(!strcmp(e[1].domain, "select") && !strcmp(e[1].name, "Heat level"));
    CHECK(!strcmp(e[3].domain, "select") && !strcmp(e[3].name, "Auto off"));
    CHECK(!strcmp(e[4].domain, "sensor") && !strcmp(e[4].unit, "min"));

    cJSON *a;
    state(&l, "tuya_1_dp14", st, &a);
    CHECK(!strcmp(st, "on"));
    cJSON_Delete(a);
    state(&l, "tuya_1_dp20", st, &a);
    CHECK(!strcmp(st, "7"));
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(a, "options")), 10);
    cJSON_Delete(a);
    state(&l, "tuya_1_dp26", st, &a);
    CHECK(!strcmp(st, "1 h 30 min"));
    CHECK(!strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(a, "options"), 20)->valuestring, "Stay on"));
    cJSON_Delete(a);
    state(&l, "tuya_1_dp28", st, &a);
    CHECK(!strcmp(st, "60"));
    cJSON_Delete(a);
    state(&l, "tuya_1_dp103", st, &a);
    CHECK(!strcmp(st, "45 Minutes Before"));
    cJSON_Delete(a);
    CHECK(!ty_state(&l, "tuya_1_dp13", st, 32, NULL));

    cJSON *dps = NULL;
    char dv[16];
    CHECK_EQ(ty_service(&l, "tuya_1_dp14", "turn_off", NULL, &dps, dv, sizeof(dv)), HUB_OK);
    char *s = cJSON_PrintUnformatted(dps);
    CHECK(!strcmp(s, "{\"14\":false}") && !strcmp(dv, "tuya_1"));
    free(s);
    cJSON_Delete(dps);
    cJSON *data = obj("{\"option\":\"3\"}");
    CHECK_EQ(ty_service(&l, "tuya_1_dp20", "select_option", data, &dps, dv, sizeof(dv)), HUB_OK);
    s = cJSON_PrintUnformatted(dps);
    CHECK(!strcmp(s, "{\"20\":\"level_3\"}"));
    free(s);
    cJSON_Delete(dps);
    cJSON_Delete(data);
    data = obj("{\"option\":\"11\"}");
    CHECK_EQ(ty_service(&l, "tuya_1_dp20", "select_option", data, &dps, dv, sizeof(dv)), HUB_ERR_INVALID);
    CHECK(dps == NULL);
    cJSON_Delete(data);
    data = obj("{\"option\":\"Stay on\"}");
    CHECK_EQ(ty_service(&l, "tuya_1_dp26", "select_option", data, &dps, dv, sizeof(dv)), HUB_OK);
    s = cJSON_PrintUnformatted(dps);
    CHECK(!strcmp(s, "{\"26\":\"Stay_On\"}"));
    free(s);
    cJSON_Delete(dps);
    cJSON_Delete(data);
    CHECK_EQ(ty_service(&l, "tuya_1_dp28", "turn_on", NULL, &dps, dv, sizeof(dv)), HUB_ERR_NOT_SUPPORTED);

    CHECK(ty_set_offline(d, "no answer") & TY_CHANGED_STATE);
    state(&l, "tuya_1_dp14", st, &a);
    CHECK(!strcmp(st, "unavailable"));
    cJSON_Delete(a);
}

TEST(tuya_plug)
{
    static ty_list_t l;
    ty_list_init(&l);
    char id[16], st[32];
    const char *err;
    CHECK(put(&l, "{\"dev_id\":\"plug1\",\"key\":\"0123456789abcdef\"}", id, &err));
    cJSON *r = obj("{\"1\":true,\"9\":0,\"18\":12,\"19\":1234,\"20\":1201}");
    ty_set_dps(&l.devs[0], r, 5);
    cJSON_Delete(r);
    static hub_device_t dev;
    static hub_entity_t e[24];
    CHECK_EQ(ty_device(&l, 0, &dev, e, 24), 3);
    CHECK(!strcmp(e[0].name, "Power") && !strcmp(e[0].domain, "switch"));
    cJSON *a;
    state(&l, "tuya_1_dp19", st, &a);
    CHECK(!strcmp(st, "123.4"));
    cJSON_Delete(a);
}
