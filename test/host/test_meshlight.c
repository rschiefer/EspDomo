/* meshlight_model: Bluetooth Mesh lights: composition data, service calls, replies, entities. */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "meshlight_model.h"
#include "testing.h"

static const uint8_t UUID1[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const uint8_t UUID2[16] = {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};

/* a colour bulb: element 0 with config, health, onoff, level, lightness, CTL, HSL and a vendor
 * model; element 1 CTL temperature; element 2 HSL hue; element 3 HSL saturation */
static const uint8_t COMP[] = {
    0x34, 0x12, 0x78, 0x56, 0x01, 0x00, 0x0a, 0x00, 0x03, 0x00,
    0x00, 0x00, 7, 1, 0x00, 0x00, 0x02, 0x00, 0x00, 0x10, 0x02, 0x10, 0x00, 0x13, 0x03, 0x13, 0x07, 0x13,
    0x34, 0x12, 0x01, 0x00,
    0x00, 0x00, 1, 0, 0x06, 0x13,
    0x00, 0x00, 1, 0, 0x0a, 0x13,
    0x00, 0x00, 1, 0, 0x0b, 0x13,
};

static ml_bulb_t *colour_bulb(ml_list_t *l)
{
    ml_bulb_t *b = ml_add(l, UUID1, 0x0005, 4, "Lamp");
    ml_comp_t c;
    ml_parse_comp(COMP, sizeof(COMP), &c);
    ml_apply_comp(b, &c);
    b->configured = true;
    return b;
}

static hub_result_t call(ml_list_t *l, const char *svc, const char *json)
{
    cJSON *d = json ? cJSON_Parse(json) : NULL;
    hub_result_t r = ml_service(l, "mesh_1_light", svc, d);
    cJSON_Delete(d);
    return r;
}

TEST(meshlight_composition)
{
    ml_comp_t c;
    CHECK(ml_parse_comp(COMP, sizeof(COMP), &c));
    CHECK_EQ(c.cid, 0x1234);
    CHECK_EQ(c.pid, 0x5678);
    CHECK_EQ(c.elems, 4);
    CHECK_EQ(c.feat, ML_FEAT_ONOFF | ML_FEAT_LIGHTNESS | ML_FEAT_HSL | ML_FEAT_CTL);
    CHECK_EQ(c.nbind, 8); /* onoff level lightness ctl hsl, ctl-temp, hue, sat; not config/health/vendor */
    CHECK_EQ(c.bind[5].elem, 1);
    CHECK_EQ(c.bind[5].model, ML_MODEL_CTL_TEMP_SRV);
    CHECK_EQ(c.bind[7].elem, 3);
    CHECK(!ml_parse_comp(COMP, sizeof(COMP) - 1, &c)); /* cut short */
    CHECK(!ml_parse_comp(COMP, 9, &c));
    /* a plain on/off bulb */
    const uint8_t onoff[] = {0xe5, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0x00, 0x00, 0x00, 0x10};
    CHECK(ml_parse_comp(onoff, sizeof(onoff), &c));
    CHECK_EQ(c.feat, ML_FEAT_ONOFF);
    CHECK_EQ(c.nbind, 1);
}

TEST(meshlight_list)
{
    ml_list_t l;
    ml_list_init(&l);
    ml_bulb_t *a = ml_add(&l, UUID1, 0x0005, 4, "Lamp");
    CHECK_STR(a->id, "mesh_1");
    ml_bulb_t *b = ml_add(&l, UUID2, 0x0009, 1, "");
    CHECK_STR(b->id, "mesh_2");
    CHECK_STR(b->name, "Light");
    CHECK(ml_by_addr(&l, 0x0008) == &l.b[0]); /* fourth element of the first */
    CHECK(ml_by_addr(&l, 0x0009) == &l.b[1]);
    CHECK(ml_by_addr(&l, 0x000a) == NULL);
    CHECK(ml_rename(&l, "mesh_2", "Hall") == NULL);
    CHECK(ml_rename(&l, "mesh_2", "") != NULL);
    CHECK(ml_rename(&l, "mesh_7", "x") != NULL);
    /* the same bulb again (reset, added back): same id, new address */
    ml_bulb_t *again = ml_add(&l, UUID1, 0x0010, 4, NULL);
    CHECK_STR(again->id, "mesh_1");
    CHECK_STR(again->name, "Lamp");
    CHECK_EQ(again->addr, 0x0010);
    CHECK_EQ(l.count, 2);

    l.b[0].feat = 5, l.b[0].configured = true;
    cJSON *j = ml_list_json(&l, true);
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "state"));
    ml_list_t m;
    CHECK(ml_list_load(&m, j));
    cJSON_Delete(j);
    CHECK_EQ(m.count, 2);
    CHECK_EQ(m.b[0].addr, 0x0010);
    CHECK_EQ(m.b[0].feat, 5);
    CHECK(m.b[0].configured);
    CHECK(!memcmp(m.b[1].uuid, UUID2, 16));
    CHECK_STR(m.b[1].name, "Hall");
    CHECK(ml_delete(&m, "mesh_2"));
    ml_bulb_t *c = ml_add(&m, UUID2, 0x0020, 1, "New");
    CHECK_STR(c->id, "mesh_3"); /* never reused */
    j = cJSON_Parse("[{\"id\":\"mesh_4\",\"uuid\":\"zz\",\"addr\":5},{\"id\":\"x\",\"uuid\":\"0102030405060708090a0b0c0d0e0f10\",\"addr\":5}]");
    CHECK(ml_list_load(&m, j));
    CHECK_EQ(m.count, 0);
    cJSON_Delete(j);
}

/* a bulb's own proxy adverts: its address is learnt when only one bulb could be it */
TEST(meshlight_adverts)
{
    static const uint8_t A1[6] = {1, 2, 3, 4, 5, 6}, A2[6] = {9, 9, 9, 9, 9, 9}, A3[6] = {7, 7, 7, 7, 7, 7};
    ml_list_t l;
    ml_list_init(&l);
    bool learnt;
    CHECK(ml_heard_adv(&l, A1, -70, 100, &learnt) == NULL); /* no bulbs */
    ml_add(&l, UUID1, 0x0005, 1, "Lamp");
    ml_add(&l, UUID2, 0x0009, 1, "Hall");
    CHECK(ml_heard_adv(&l, A1, -70, 100, &learnt) == NULL); /* two could be it */
    l.b[1].ble_known = true;
    memcpy(l.b[1].ble, A2, 6);
    ml_bulb_t *b = ml_heard_adv(&l, A1, -70, 100, &learnt);
    CHECK(b == &l.b[0] && learnt && b->adv_rssi == -70);
    b = ml_heard_adv(&l, A1, -78, 101, &learnt);
    CHECK(b == &l.b[0] && !learnt);
    CHECK_EQ(b->adv_rssi, -72); /* smoothed */
    CHECK(ml_heard_adv(&l, A2, -60, 102, &learnt) == &l.b[1]);
    CHECK(ml_heard_adv(&l, A3, -60, 102, &learnt) == NULL); /* nobody left to learn it */
    CHECK(ml_heard_adv(&l, A1, -80, 2000, &learnt)->adv_rssi == -80); /* old reading replaced */

    cJSON *j = ml_list_json(&l, false);
    CHECK_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "adv_rssi")->valueint, -80);
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(j, 0), "ble")); /* the address stays inside */
    cJSON_Delete(j);
    j = ml_list_json(&l, true);
    ml_list_t m;
    CHECK(ml_list_load(&m, j));
    cJSON_Delete(j);
    CHECK(m.b[0].ble_known && !memcmp(m.b[0].ble, A1, 6));
    CHECK(!m.b[0].adv_rssi);
}

TEST(meshlight_services_and_sending)
{
    ml_list_t l;
    ml_list_init(&l);
    ml_bulb_t *b = colour_bulb(&l);
    ml_action_t a;
    CHECK(!ml_next(b, &a));

    CHECK_EQ(call(&l, "light.turn_on", NULL), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_ONOFF);
    CHECK(a.on);
    CHECK(!ml_next(b, &a)); /* taken */

    CHECK_EQ(call(&l, "light.turn_on", "{\"brightness_pct\":50}"), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_LIGHTNESS);
    CHECK_EQ(a.lightness, 32896); /* 50% = brightness 128 of 255 */
    /* not acknowledged: the same again */
    CHECK(ml_retry(b, &a));
    ml_action_t again;
    CHECK(ml_next(b, &again));
    CHECK_EQ(again.what, ML_SEND_LIGHTNESS);
    CHECK_EQ(again.lightness, 32896);
    /* ... unless something newer was asked for meanwhile */
    CHECK_EQ(call(&l, "light.turn_on", "{\"brightness_pct\":100}"), HUB_OK);
    CHECK(!ml_retry(b, &a));
    CHECK(ml_next(b, &again));
    CHECK_EQ(again.lightness, 65535);
    ml_action_t off = {.what = ML_SEND_ONOFF, .on = false};
    CHECK(ml_retry(b, &off));
    CHECK(ml_next(b, &again));
    CHECK(again.what == ML_SEND_ONOFF && !again.on);

    CHECK_EQ(call(&l, "light.turn_on", "{\"hs_color\":[120,100]}"), HUB_OK);
    b->lightness = 30000;
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_HSL);
    CHECK_EQ(a.hue, 21845);
    CHECK_EQ(a.sat, 65535);
    CHECK_EQ(a.lightness, 30000); /* keeps the brightness */
    CHECK_EQ(b->mode, 'h');

    CHECK_EQ(call(&l, "light.turn_on", "{\"rgb_color\":[0,0,255],\"brightness\":255}"), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_HSL);
    CHECK_EQ(a.hue, 43691);
    CHECK_EQ(a.lightness, 65535);

    CHECK_EQ(call(&l, "light.turn_on", "{\"color_temp_kelvin\":2700}"), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_CTL);
    CHECK_EQ(a.temp, 2700);
    CHECK_EQ(b->mode, 't');

    /* off wins over what was asked before it was sent */
    CHECK_EQ(call(&l, "light.turn_on", "{\"hs_color\":[10,10]}"), HUB_OK);
    CHECK_EQ(call(&l, "homeassistant.turn_off", NULL), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_ONOFF);
    CHECK(!a.on);
    CHECK_EQ(call(&l, "light.turn_on", "{\"brightness\":0}"), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK(!a.on);

    b->on = true;
    CHECK_EQ(call(&l, "light.toggle", NULL), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK(!a.on);

    CHECK_EQ(call(&l, "light.turn_on", "{\"brightness\":300}"), HUB_ERR_INVALID);
    CHECK_EQ(call(&l, "light.turn_on", "{\"hs_color\":[400,1]}"), HUB_ERR_INVALID);
    CHECK_EQ(call(&l, "light.turn_on", "{\"color_temp_kelvin\":100}"), HUB_ERR_INVALID);
    CHECK(!ml_next(b, &a)); /* nothing was changed by the bad calls */
    CHECK_EQ(call(&l, "switch.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(call(&l, "light.blink", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(ml_service(&l, "mesh_9_light", "light.turn_on", NULL), HUB_ERR_NOT_FOUND);

    /* an on/off-only bulb: brightness just turns it on, colour is refused */
    b->feat = ML_FEAT_ONOFF;
    CHECK_EQ(call(&l, "light.turn_on", "{\"hs_color\":[1,1]}"), HUB_ERR_INVALID);
    CHECK_EQ(call(&l, "light.turn_on", "{\"brightness\":10}"), HUB_OK);
    CHECK(ml_next(b, &a));
    CHECK_EQ(a.what, ML_SEND_ONOFF);
    CHECK(a.on);
}

TEST(meshlight_replies_and_state)
{
    ml_list_t l;
    ml_list_init(&l);
    ml_bulb_t *b = colour_bulb(&l);
    char st[16];
    cJSON *at = cJSON_CreateObject();
    CHECK(ml_state(&l, "mesh_1_light", st, sizeof(st), at));
    CHECK_STR(st, "unknown");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(at, "supported_color_modes")), 2);
    cJSON_Delete(at);

    CHECK(ml_got_onoff(b, false));
    CHECK(!ml_got_onoff(b, false));
    CHECK(ml_got_hsl(b, 65535, 21845, 65535));
    CHECK(!ml_got_hsl(b, 65535, 21845, 65535));
    at = cJSON_CreateObject();
    ml_state(&l, "mesh_1_light", st, sizeof(st), at);
    CHECK_STR(st, "on");
    CHECK_STR(cJSON_GetObjectItem(at, "color_mode")->valuestring, "hs");
    CHECK_EQ(cJSON_GetObjectItem(at, "brightness")->valueint, 255);
    CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(at, "hs_color"), 0)->valuedouble == 120);
    CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(at, "hs_color"), 1)->valuedouble == 100);
    cJSON_Delete(at);

    CHECK(ml_got_lightness(b, 0)); /* off keeps the last brightness */
    CHECK(!b->on);
    CHECK_EQ(b->lightness, 65535);
    CHECK(ml_got_lightness(b, 32768));
    CHECK(!ml_got_lightness(b, 32800)); /* same brightness shown */

    b->mode = 't';
    CHECK(ml_got_ctl(b, 32768, 3000));
    at = cJSON_CreateObject();
    ml_state(&l, "mesh_1_light", st, sizeof(st), at);
    CHECK_STR(cJSON_GetObjectItem(at, "color_mode")->valuestring, "color_temp");
    CHECK_EQ(cJSON_GetObjectItem(at, "color_temp_kelvin")->valueint, 3000);
    CHECK(!cJSON_GetObjectItem(at, "hs_color"));
    cJSON_Delete(at);

    CHECK(!ml_missed(b));
    CHECK(ml_missed(b));
    ml_state(&l, "mesh_1_light", st, sizeof(st), NULL);
    CHECK_STR(st, "unavailable");
    CHECK(!ml_missed(b));
    CHECK(ml_got_onoff(b, true)); /* back */
    CHECK(!ml_state(&l, "mesh_1_x", st, sizeof(st), NULL));

    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(ml_device(&l, 0, &d, e, 2), 1);
    CHECK_STR(e[0].unique_id, "mesh_1_light");
    CHECK_STR(e[0].domain, "light");
    CHECK(strstr(d.manufacturer, "1234") != NULL); /* unknown maker: its company id */
    CHECK_STR(d.model, "Colour bulb (Bluetooth Mesh)");
    CHECK_EQ(ml_device(&l, 1, &d, e, 2), -1);
}

TEST(meshlight_conversions)
{
    CHECK_EQ(ml_bri_to_l(255), 65535);
    CHECK_EQ(ml_bri_to_l(0), 0);
    CHECK_EQ(ml_l_to_bri(1), 1);
    for (int i = 1; i <= 255; i++) CHECK_EQ(ml_l_to_bri(ml_bri_to_l(i)), i);
    double h, s;
    ml_rgb_to_hs(255, 0, 0, &h, &s);
    CHECK(h == 0 && s == 100);
    ml_rgb_to_hs(0, 255, 255, &h, &s);
    CHECK(h == 180);
    ml_rgb_to_hs(255, 255, 255, &h, &s);
    CHECK(s == 0);
}

TEST(meshlight_maker_and_kind)
{
    CHECK_STR(ml_company_name(0x08B4), "Sengled");
    CHECK(ml_company_name(0x1234) == NULL);
    CHECK_STR(ml_kind(ML_FEAT_ONOFF | ML_FEAT_LIGHTNESS | ML_FEAT_HSL | ML_FEAT_CTL), "Colour bulb (Bluetooth Mesh)");
    CHECK_STR(ml_kind(ML_FEAT_ONOFF | ML_FEAT_LIGHTNESS | ML_FEAT_CTL), "Tunable white bulb (Bluetooth Mesh)");
    CHECK_STR(ml_kind(ML_FEAT_ONOFF), "Light (Bluetooth Mesh)");
}
