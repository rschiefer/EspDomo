/* netplug_model: Tasmota and Shelly relays: identifying, replies, requests and hub entities. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "netplug_model.h"
#include "testing.h"

/* replies as the devices give them (trimmed) */
static const char *TASMOTA_1 =
    "{\"Status\":{\"Module\":0,\"DeviceName\":\"Tasmota\",\"FriendlyName\":[\"Desk lamp\"],\"Topic\":\"tasmota_0A1B2C\",\"Power\":\"1\"},"
    "\"StatusFWR\":{\"Version\":\"13.2.0(tasmota)\",\"Hardware\":\"ESP8266EX\"},"
    "\"StatusNET\":{\"Hostname\":\"tasmota-0A1B2C-1234\",\"IPAddress\":\"192.168.1.50\",\"Mac\":\"2C:F4:32:0A:1B:2C\"},"
    "\"StatusSNS\":{\"Time\":\"2026-12-13T12:00:00\",\"ENERGY\":{\"Total\":12.345,\"Yesterday\":0.2,\"Today\":0.1,\"Power\":42,"
    "\"Voltage\":121,\"Current\":0.35}},"
    "\"StatusSTS\":{\"Time\":\"2026-12-13T12:00:00\",\"POWER\":\"ON\",\"Wifi\":{\"RSSI\":80}}}";
static const char *TASMOTA_2 =
    "{\"Status\":{\"DeviceName\":\"Strip\",\"FriendlyName\":[\"Strip\",\"Strip2\"]},"
    "\"StatusNET\":{\"Mac\":\"60:01:94:DE:12:10\"},\"StatusSNS\":{\"Time\":\"x\"},"
    "\"StatusSTS\":{\"POWER1\":\"OFF\",\"POWER2\":\"ON\"}}";
static const char *SHELLY1_INFO =
    "{\"type\":\"SHPLG-S\",\"mac\":\"C45BBE0A1B2C\",\"auth\":false,\"fw\":\"20230913-114008/v1.14.0-gcb84623\","
    "\"num_outputs\":1,\"num_meters\":1}";
static const char *SHELLY1_STATUS =
    "{\"relays\":[{\"ison\":true,\"has_timer\":false}],\"meters\":[{\"power\":61.5,\"is_valid\":true,\"total\":120000}],"
    "\"mac\":\"C45BBE0A1B2C\"}";
static const char *SHELLY2_INFO =
    "{\"name\":null,\"id\":\"shellyplusplugus-a0b1c2d3e4f5\",\"mac\":\"A0B1C2D3E4F5\",\"model\":\"SNPL-00116US\",\"gen\":2,"
    "\"fw_id\":\"20231107-164738/1.0.8-g8c7bb8d\",\"ver\":\"1.0.8\",\"app\":\"PlusPlugUS\",\"auth_en\":false}";
static const char *SHELLY2_STATUS =
    "{\"sys\":{\"mac\":\"A0B1C2D3E4F5\"},\"switch:0\":{\"id\":0,\"source\":\"init\",\"output\":false,\"apower\":0.0,"
    "\"voltage\":120.4,\"aenergy\":{\"total\":2500.5}}}";
static const char *SHELLY2_2PM =
    "{\"sys\":{\"mac\":\"A0B1C2D3E4F6\"},\"switch:0\":{\"id\":0,\"output\":true,\"apower\":10.0,\"aenergy\":{\"total\":1000}},"
    "\"switch:1\":{\"id\":1,\"output\":false,\"apower\":0,\"aenergy\":{\"total\":0}}}";

static const char *put(np_list_t *l, const char *json, const np_info_t *info, char *id)
{
    cJSON *b = cJSON_Parse(json);
    const char *r = np_put(l, b, info, id, 16);
    cJSON_Delete(b);
    return r;
}

TEST(netplug_identify)
{
    np_info_t i;
    CHECK(np_identify(NULL, TASMOTA_1, NULL, &i));
    CHECK_EQ(i.kind, NP_TASMOTA);
    CHECK_EQ(i.n_ch, 1);
    CHECK(i.meter);
    CHECK_STR(i.label, "Desk lamp");
    CHECK_STR(i.sw, "13.2.0");
    CHECK_STR(i.mac, "2c:f4:32:0a:1b:2c");
    CHECK(np_identify("not json", TASMOTA_2, NULL, &i));
    CHECK_EQ(i.n_ch, 2);
    CHECK(!i.meter);
    CHECK(np_identify(SHELLY1_INFO, NULL, NULL, &i));
    CHECK_EQ(i.kind, NP_SHELLY1);
    CHECK_STR(i.model, "SHPLG-S");
    CHECK_STR(i.sw, "1.14.0");
    CHECK(i.meter && i.n_ch == 1 && !i.needs_pass);
    CHECK(np_identify(SHELLY2_INFO, NULL, SHELLY2_STATUS, &i));
    CHECK_EQ(i.kind, NP_SHELLY2);
    CHECK_STR(i.label, "Shelly Plus Plug US");
    CHECK_STR(i.model, "SNPL-00116US");
    CHECK_STR(i.mac, "a0:b1:c2:d3:e4:f5");
    CHECK(i.meter && i.n_ch == 1);
    /* a Gen2 sensor (no switch) isn't a relay; with a password on, it's found but needs_pass */
    CHECK(!np_identify(SHELLY2_INFO, NULL, "{\"sys\":{},\"temperature:0\":{}}", &i));
    CHECK(np_identify("{\"gen\":3,\"app\":\"S3PM\",\"auth_en\":true}", NULL, NULL, &i));
    CHECK(i.needs_pass && i.kind == NP_SHELLY2);
    /* anything else */
    CHECK(!np_identify("{\"hello\":1}", "{\"Status\":1}", NULL, &i));
    CHECK(!np_identify(NULL, NULL, NULL, &i));
    CHECK_EQ(i.kind, NP_NONE);
}

TEST(netplug_list_and_replies)
{
    np_list_t *l = calloc(1, sizeof(*l));
    np_list_init(l);
    np_info_t ti, si;
    np_identify(NULL, TASMOTA_1, NULL, &ti);
    np_identify(SHELLY1_INFO, NULL, NULL, &si);
    char id[16];
    CHECK(put(l, "{\"host\":\"192.168.1.50\"}", NULL, id) != NULL); /* needs what it is */
    CHECK(put(l, "{\"host\":\"192.168.1.50\"}", &ti, id) == NULL);
    CHECK_STR(id, "plug_1");
    CHECK(put(l, "{\"host\":\"192.168.1.50\"}", &si, id) != NULL); /* same address */
    CHECK(put(l, "{\"host\":\"bad host/\"}", &si, id) != NULL);
    CHECK(put(l, "{\"host\":\"192.168.1.60\",\"name\":\"Kettle\",\"pass\":\"pw\"}", &si, id) == NULL);
    CHECK_STR(id, "plug_2");
    np_dev_t *t = np_find(l, "plug_1"), *s = np_find(l, "plug_2");
    CHECK_STR(np_name(t), "Desk lamp");
    CHECK_STR(np_name(s), "Kettle");
    /* requests */
    char p[64];
    CHECK_STR(np_status_path(t), "/cm?cmnd=Status%200");
    CHECK(np_switch_path(t, 0, true, p, sizeof(p)));
    CHECK_STR(p, "/cm?cmnd=Power1%20On");
    CHECK(!np_switch_path(t, 1, true, p, sizeof(p)));
    CHECK(np_switch_path(s, 0, false, p, sizeof(p)));
    CHECK_STR(p, "/relay/0?turn=off");
    /* replies */
    CHECK(np_set_reply(t, TASMOTA_1) & NP_CHANGED_STATE);
    CHECK(t->online && t->ch[0].on && t->ch[0].have_power);
    CHECK(t->ch[0].power_w == 42 && t->ch[0].energy_kwh == 12.345);
    CHECK_EQ(np_set_reply(t, TASMOTA_1), 0); /* nothing new */
    CHECK_EQ(np_set_reply(t, SHELLY1_STATUS), -1); /* not Tasmota's answer */
    CHECK_EQ(np_set_reply(t, "nope"), -1);
    CHECK(np_set_reply(s, SHELLY1_STATUS) >= 0);
    CHECK(s->ch[0].on && s->ch[0].power_w == 61.5);
    CHECK(s->ch[0].energy_kwh == 2.0); /* 120000 watt-minutes */
    /* hub entities and states */
    hub_device_t dev;
    hub_entity_t e[12];
    int n = np_device(l, 0, &dev, e, 12);
    CHECK_EQ(n, 3);
    CHECK_STR(dev.manufacturer, "Tasmota");
    CHECK_STR(e[0].unique_id, "plug_1_switch");
    CHECK_STR(e[0].name, "Desk lamp");
    CHECK_STR(e[1].unique_id, "plug_1_power");
    CHECK_STR(e[2].unique_id, "plug_1_energy");
    char st[24];
    CHECK(np_state(l, "plug_1_switch", st, sizeof(st), NULL));
    CHECK_STR(st, "on");
    CHECK(np_state(l, "plug_1_power", st, sizeof(st), NULL));
    CHECK_STR(st, "42.0");
    CHECK(np_state(l, "plug_2_energy", st, sizeof(st), NULL));
    CHECK_STR(st, "2.000");
    CHECK(!np_state(l, "plug_1_switch_2", st, sizeof(st), NULL));
    CHECK(!np_state(l, "plug_1_bogus", st, sizeof(st), NULL));
    /* services record what to send */
    CHECK_EQ(np_service(l, "plug_1_switch", "switch.toggle", NULL), HUB_OK);
    CHECK_EQ(t->want[0], 0);
    CHECK_EQ(np_service(l, "plug_1_switch", "homeassistant.turn_on", NULL), HUB_OK);
    CHECK_EQ(t->want[0], 1);
    CHECK_EQ(np_service(l, "plug_1_power", "switch.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(np_service(l, "plug_1_switch", "light.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(np_service(l, "plug_9_switch", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);
    np_set_offline(t, "no answer");
    CHECK(np_state(l, "plug_1_switch", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");
    CHECK_EQ(np_service(l, "plug_1_switch", "switch.turn_off", NULL), HUB_ERR_BUSY);
    /* stored and loaded: password kept, live state not */
    cJSON *a = np_list_json(l, true);
    char *js = cJSON_PrintUnformatted(a);
    CHECK(strstr(js, "\"pass\":\"pw\"") != NULL);
    cJSON_Delete(a);
    a = np_list_json(l, false);
    char *live = cJSON_PrintUnformatted(a);
    CHECK(strstr(live, "\"pass\"") == NULL && strstr(live, "\"has_pass\":true") != NULL);
    cJSON_Delete(a);
    free(live);
    np_list_t *m = calloc(1, sizeof(*m));
    a = cJSON_Parse(js);
    CHECK(np_list_load(m, a));
    cJSON_Delete(a);
    free(js);
    CHECK_EQ(m->count, 2);
    CHECK_STR(np_find(m, "plug_2")->pass, "pw");
    CHECK_EQ(np_find(m, "plug_2")->kind, NP_SHELLY1);
    CHECK(np_find(m, "plug_1")->meter);
    CHECK(!np_find(m, "plug_1")->online);
    char id3[16];
    CHECK(put(m, "{\"host\":\"192.168.1.70\"}", &ti, id3) == NULL);
    CHECK_STR(id3, "plug_3"); /* numbers aren't reused */
    CHECK(np_delete(m, "plug_1"));
    CHECK(!np_find(m, "plug_1"));
    free(m);
    free(l);
}

TEST(netplug_multi_channel)
{
    np_list_t *l = calloc(1, sizeof(*l));
    np_list_init(l);
    np_info_t i;
    CHECK(np_identify(SHELLY2_INFO, NULL, SHELLY2_2PM, &i));
    CHECK_EQ(i.n_ch, 2);
    char id[16];
    CHECK(put(l, "{\"host\":\"192.168.1.80\"}", &i, id) == NULL);
    np_dev_t *d = np_find(l, id);
    CHECK(np_set_reply(d, SHELLY2_2PM) >= 0);
    CHECK(d->ch[0].on && !d->ch[1].on && d->ch[0].energy_kwh == 1.0);
    hub_device_t dev;
    hub_entity_t e[12];
    int n = np_device(l, 0, &dev, e, 12);
    CHECK_EQ(n, 6);
    CHECK_STR(e[0].unique_id, "plug_1_switch");
    CHECK_STR(e[0].name, "Relay 1");
    CHECK_STR(e[1].unique_id, "plug_1_switch_2");
    CHECK_STR(e[2].unique_id, "plug_1_power");
    CHECK_STR(e[4].unique_id, "plug_1_power_2");
    char st[24], p[64];
    CHECK(np_state(l, "plug_1_switch_2", st, sizeof(st), NULL));
    CHECK_STR(st, "off");
    CHECK(np_switch_path(d, 1, true, p, sizeof(p)));
    CHECK_STR(p, "/rpc/Switch.Set?id=1&on=true");
    CHECK_EQ(np_service(l, "plug_1_switch_2", "switch.turn_on", NULL), HUB_OK);
    CHECK_EQ(d->want[1], 1);
    CHECK_EQ(d->want[0], -1);
    /* Tasmota with two relays and one meter: one Power / Energy */
    np_identify(NULL, TASMOTA_2, NULL, &i);
    i.meter = true;
    CHECK(put(l, "{\"host\":\"192.168.1.81\"}", &i, id) == NULL);
    d = np_find(l, id);
    char two[600];
    snprintf(two, sizeof(two), "%s", TASMOTA_2);
    char *sns = strstr(two, "\"StatusSNS\":{\"Time\":\"x\"}");
    CHECK(sns != NULL);
    const char *with = "\"StatusSNS\":{\"ENERGY\":{\"Total\":1.5,\"Power\":20}}";
    char out[700];
    snprintf(out, sizeof(out), "%.*s%s%s", (int)(sns - two), two, with, sns + strlen("\"StatusSNS\":{\"Time\":\"x\"}"));
    CHECK(np_set_reply(d, out) >= 0);
    CHECK(!d->ch[0].on && d->ch[1].on);
    n = np_device(l, 1, &dev, e, 12);
    CHECK_EQ(n, 4); /* 2 switches + Power + Energy */
    CHECK_STR(e[2].name, "Power");
    free(l);
}
