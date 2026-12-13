/* kasa_model: TP-Link Kasa plugs, their wire format, replies and hub entities. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "kasa_model.h"
#include "testing.h"

static const char *put(kasa_list_t *l, const char *json, char *id)
{
    cJSON *b = cJSON_Parse(json);
    const char *r = kasa_put(l, b, id, 16);
    cJSON_Delete(b);
    return r;
}

static const char *HS100 =
    "{\"system\":{\"get_sysinfo\":{\"sw_ver\":\"1.5.6 Build 191125 Rel.135924\",\"hw_ver\":\"2.0\",\"model\":\"HS100(US)\","
    "\"type\":\"IOT.SMARTPLUGSWITCH\",\"mac\":\"02:00:00:AA:BB:01\",\"alias\":\"Lamp\",\"relay_state\":1,\"feature\":\"TIM\","
    "\"led_off\":0,\"err_code\":0}}}";

TEST(kasa_wire_format)
{
    uint8_t buf[128];
    size_t n = kasa_encode(KASA_CMD_INFO, buf, sizeof(buf));
    CHECK_EQ((int)n, (int)strlen(KASA_CMD_INFO) + 4);
    CHECK_EQ(buf[3], strlen(KASA_CMD_INFO));
    /* the well-known first bytes of an encrypted {"system": ... */
    CHECK_EQ(buf[4], 0xd0);
    CHECK_EQ(buf[5], 0xf2);
    char out[128];
    CHECK(kasa_decode(buf + 4, n - 4, out, sizeof(out)));
    CHECK_STR(out, KASA_CMD_INFO);
    CHECK(kasa_encode(KASA_CMD_INFO, buf, 10) == 0);
    CHECK(!kasa_decode(buf + 4, 20, out, 20));
}

TEST(kasa_list_put_and_load)
{
    kasa_list_t l;
    kasa_list_init(&l);
    char id[16];
    CHECK(put(&l, "{\"host\":\"192.168.1.21\"}", id) == NULL);
    CHECK_STR(id, "kasa_1");
    CHECK(put(&l, "{\"host\":\"192.168.1.22\",\"name\":\"Fan\"}", id) == NULL);
    CHECK_STR(id, "kasa_2");
    CHECK(put(&l, "{\"host\":\"192.168.1.21\"}", id) != NULL);           /* already added */
    CHECK(put(&l, "{\"host\":\"1.2.3.4:80\"}", id) != NULL);             /* no port */
    CHECK(put(&l, "{\"host\":\"a/b\"}", id) != NULL);
    CHECK(put(&l, "{\"id\":\"kasa_9\",\"host\":\"1.2.3.4\"}", id) != NULL);
    CHECK(put(&l, "{\"id\":\"kasa_2\",\"name\":\"Desk fan\"}", id) == NULL); /* rename keeps host */
    CHECK_STR(kasa_find(&l, "kasa_2")->host, "192.168.1.22");
    CHECK_STR(kasa_name(kasa_find(&l, "kasa_2")), "Desk fan");
    CHECK_STR(kasa_name(kasa_find(&l, "kasa_1")), "Plug");
    cJSON *a = kasa_list_json(&l, true);
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(a, 0), "online"));
    kasa_list_t m;
    CHECK(kasa_list_load(&m, a));
    cJSON_Delete(a);
    CHECK_EQ(m.count, 2);
    CHECK_EQ(m.next_n, 3);
    CHECK_STR(m.plugs[1].name, "Desk fan");
    CHECK_EQ(m.plugs[0].want, -1);
    CHECK(kasa_delete(&m, "kasa_1") && !kasa_delete(&m, "kasa_1"));
    CHECK(put(&m, "{\"host\":\"192.168.1.30\"}", id) == NULL);
    CHECK_STR(id, "kasa_3"); /* never reused */
    cJSON *bad = cJSON_Parse("[{\"id\":\"cam_1\",\"host\":\"1.2.3.4\"},{\"id\":\"kasa_4\",\"host\":\"x y\"},{\"id\":\"kasa_5\"}]");
    CHECK(kasa_list_load(&m, bad) && m.count == 0);
    cJSON_Delete(bad);
    CHECK(!kasa_list_load(&m, NULL));
}

TEST(kasa_replies_and_entities)
{
    kasa_list_t l;
    kasa_list_init(&l);
    char id[16];
    put(&l, "{\"host\":\"192.168.1.21\"}", id);
    kasa_t *k = kasa_find(&l, id);
    char st[32];
    CHECK(kasa_state(&l, "kasa_1_switch", st, sizeof(st), NULL));
    CHECK_STR(st, "unknown");
    int ch = kasa_set_reply(k, HS100);
    CHECK(ch & KASA_CHANGED_STATE);
    CHECK(ch & KASA_CHANGED_DEVICE);
    CHECK(k->on && k->online && !k->emeter);
    CHECK_STR(k->alias, "Lamp");
    CHECK_EQ(kasa_set_reply(k, HS100), 0); /* nothing new */
    hub_device_t d;
    hub_entity_t e[4];
    CHECK_EQ(kasa_device(&l, 0, &d, e, 4), 1);
    CHECK_STR(d.name, "Lamp");
    CHECK_STR(d.model, "HS100(US)");
    CHECK_STR(d.sw_version, "1.5.6");
    CHECK_STR(e[0].unique_id, "kasa_1_switch");
    CHECK_STR(e[0].domain, "switch");
    CHECK(kasa_state(&l, "kasa_1_switch", st, sizeof(st), NULL));
    CHECK_STR(st, "on");
    CHECK(!kasa_state(&l, "kasa_1_power", st, sizeof(st), NULL));
    /* its own name is kept across a restart */
    cJSON *saved = kasa_list_json(&l, true);
    kasa_list_t back;
    CHECK(kasa_list_load(&back, saved));
    cJSON_Delete(saved);
    CHECK_STR(kasa_name(&back.plugs[0]), "Lamp");
    /* not a plug */
    CHECK_EQ(kasa_set_reply(k, "{\"system\":{\"get_sysinfo\":{\"err_code\":-1}}}"), -1);
    CHECK_EQ(kasa_set_reply(k, "{\"system\":{\"get_sysinfo\":{\"alias\":\"Bulb\",\"light_state\":{}}}}"), -1);
    CHECK_EQ(kasa_set_reply(k, "nonsense"), -1);
    CHECK(k->online);
    char alias[48], model[24];
    CHECK(kasa_probe_reply(HS100, alias, sizeof(alias), model, sizeof(model)));
    CHECK_STR(alias, "Lamp");
    CHECK(!kasa_probe_reply("{}", alias, sizeof(alias), model, sizeof(model)));
    /* offline */
    CHECK_EQ(kasa_set_offline(k, "no answer"), KASA_CHANGED_STATE);
    CHECK_EQ(kasa_set_offline(k, "no answer"), 0);
    CHECK(kasa_state(&l, "kasa_1_switch", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "switch.turn_on", NULL), HUB_ERR_BUSY);
    /* a plug with energy monitoring, new firmware units */
    const char *hs110 =
        "{\"system\":{\"get_sysinfo\":{\"model\":\"KP115(US)\",\"alias\":\"Dryer\",\"relay_state\":0,\"feature\":\"TIM:ENE\"}},"
        "\"emeter\":{\"get_realtime\":{\"power_mw\":12500,\"total_wh\":3456,\"voltage_mv\":120000}}}";
    CHECK(kasa_set_reply(k, hs110) & KASA_CHANGED_DEVICE);
    CHECK_EQ(kasa_device(&l, 0, &d, e, 4), 3);
    CHECK_STR(e[1].unique_id, "kasa_1_power");
    CHECK_STR(e[1].unit, "W");
    CHECK_STR(e[2].state_class, "total_increasing");
    CHECK(kasa_state(&l, "kasa_1_power", st, sizeof(st), NULL));
    CHECK_STR(st, "12.5");
    CHECK(kasa_state(&l, "kasa_1_energy", st, sizeof(st), NULL));
    CHECK_STR(st, "3.456");
    /* old firmware units */
    CHECK(kasa_set_reply(k, "{\"system\":{\"get_sysinfo\":{\"relay_state\":0,\"feature\":\"TIM:ENE\"}},"
                            "\"emeter\":{\"get_realtime\":{\"power\":100.25,\"total\":7.5}}}") & KASA_CHANGED_STATE);
    CHECK(kasa_state(&l, "kasa_1_energy", st, sizeof(st), NULL));
    CHECK_STR(st, "7.500");
    /* a user name wins over the alias */
    put(&l, "{\"id\":\"kasa_1\",\"name\":\"Laundry\"}", id);
    kasa_device(&l, 0, &d, e, 4);
    CHECK_STR(d.name, "Laundry");
    CHECK_STR(e[0].name, "Laundry");
}

TEST(kasa_services)
{
    kasa_list_t l;
    kasa_list_init(&l);
    char id[16];
    put(&l, "{\"host\":\"192.168.1.21\"}", id);
    kasa_t *k = kasa_find(&l, id);
    kasa_set_reply(k, HS100); /* on */
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "switch.turn_off", NULL), HUB_OK);
    CHECK_EQ(k->want, 0);
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "switch.toggle", NULL), HUB_OK); /* from the wanted state */
    CHECK_EQ(k->want, 1);
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "homeassistant.turn_off", NULL), HUB_OK); /* from a group */
    CHECK_EQ(k->want, 0);
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "light.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "switchx.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(kasa_service(&l, "kasa_1_switch", "switch.dance", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(kasa_service(&l, "kasa_1_nothing", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
    CHECK_EQ(kasa_service(&l, "kasa_2_switch", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
    CHECK_EQ(kasa_service(&l, "kasa_10_switch", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
}
