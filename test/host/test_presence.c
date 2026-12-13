/* presence_model: tracked phones, home / away and hub entities. */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "presence_model.h"
#include "testing.h"

static const char *put(pres_list_t *l, const char *json, char *id)
{
    cJSON *b = cJSON_Parse(json);
    const char *r = pres_put(l, b, id, 20);
    cJSON_Delete(b);
    return r;
}

TEST(presence_put_and_load)
{
    pres_list_t l;
    pres_list_init(&l);
    char id[20];
    CHECK(put(&l, "{\"name\":\"Phone A\",\"mac\":\"02:11:22:33:44:55\"}", id) == NULL);
    CHECK_STR(id, "presence_1");
    CHECK(put(&l, "{\"name\":\"Phone B\",\"mac\":\"02-11-22-33-44-66\",\"ip\":\"192.168.1.30\",\"away_after\":300}", id) == NULL);
    CHECK_STR(id, "presence_2");
    CHECK(put(&l, "{\"name\":\"Dup\",\"mac\":\"02:11:22:33:44:55\"}", id) != NULL);
    CHECK(put(&l, "{\"name\":\"Bad\",\"mac\":\"02:11:22:33:44\"}", id) != NULL);
    CHECK(put(&l, "{\"name\":\"Multicast\",\"mac\":\"01:00:5e:00:00:01\"}", id) != NULL);
    CHECK(put(&l, "{\"mac\":\"02:11:22:33:44:77\"}", id) != NULL);                     /* no name */
    CHECK(put(&l, "{\"name\":\"X\",\"mac\":\"02:11:22:33:44:77\",\"away_after\":5}", id) != NULL);
    CHECK(put(&l, "{\"name\":\"X\",\"mac\":\"02:11:22:33:44:77\",\"ip\":\"1.2.3\"}", id) != NULL);
    CHECK(put(&l, "{\"id\":\"presence_9\",\"name\":\"X\"}", id) != NULL);
    CHECK(put(&l, "{\"id\":\"presence_1\",\"name\":\"Phone A2\"}", id) == NULL);      /* rename keeps mac */
    CHECK_STR(pres_find(&l, "presence_1")->name, "Phone A2");
    CHECK_EQ(pres_find(&l, "presence_1")->mac[5], 0x55);
    CHECK_EQ((int)pres_find(&l, "presence_2")->away_after, 300);
    CHECK(pres_find(&l, "presence_2")->have_ip);

    cJSON *a = pres_list_json(&l, true);
    CHECK(!cJSON_GetObjectItem(cJSON_GetArrayItem(a, 0), "state"));
    pres_list_t m;
    CHECK(pres_list_load(&m, a));
    cJSON_Delete(a);
    CHECK_EQ(m.count, 2);
    CHECK_STR(m.devs[1].id, "presence_2");
    CHECK_EQ(m.devs[1].ip[3], 30);
    CHECK(put(&m, "{\"name\":\"C\",\"mac\":\"02:11:22:33:44:88\"}", id) == NULL);
    CHECK_STR(id, "presence_3");
    CHECK(pres_delete(&m, "presence_1"));
    CHECK(!pres_delete(&m, "presence_1"));
    CHECK(put(&m, "{\"name\":\"D\",\"mac\":\"02:11:22:33:44:99\"}", id) == NULL);
    CHECK_STR(id, "presence_4"); /* never reused */
    CHECK(!pres_list_load(&m, NULL));
}

TEST(presence_home_and_away)
{
    pres_list_t l;
    pres_list_init(&l);
    char id[20], ids[4][20];
    put(&l, "{\"name\":\"P\",\"mac\":\"02:11:22:33:44:55\",\"away_after\":60}", id);
    put(&l, "{\"name\":\"Q\",\"mac\":\"02:11:22:33:44:66\",\"away_after\":120}", id);
    pres_t *p = &l.devs[0];
    char st[16];
    CHECK(pres_state(&l, "presence_1_tracker", st, sizeof(st), NULL));
    CHECK_STR(st, "unknown");
    CHECK_EQ(pres_tick(&l, 30, 0, ids, 4), 0);
    uint8_t mac[6] = {2, 0x11, 0x22, 0x33, 0x44, 0x55}, ip[4] = {192, 168, 1, 9};
    CHECK(pres_by_mac(&l, mac) == p);
    CHECK(pres_seen(p, ip, 40, 1700000000));
    CHECK(!pres_seen(p, ip, 50, 1700000010));
    pres_state(&l, "presence_1_tracker", st, sizeof(st), NULL);
    CHECK_STR(st, "home");
    CHECK_EQ(pres_tick(&l, 100, 0, ids, 4), 0);
    /* P last seen at 50 with 60 s: away from 110, reported once */
    CHECK_EQ(pres_tick(&l, 115, 0, ids, 4), 1);
    CHECK_STR(ids[0], "presence_1");
    /* Q never answered: away once away_after passes since the start */
    CHECK_EQ(pres_tick(&l, 120, 0, ids, 4), 1);
    CHECK_STR(ids[0], "presence_2");
    CHECK_EQ(pres_tick(&l, 130, 0, ids, 4), 0);
    pres_state(&l, "presence_1_tracker", st, sizeof(st), NULL);
    CHECK_STR(st, "not_home");
    CHECK(pres_seen(p, ip, 140, 0));
    CHECK_EQ((long)p->seen_unix, 1700000010L); /* kept when the clock is unknown */

    cJSON *at = cJSON_CreateObject();
    CHECK(pres_state(&l, "presence_1_tracker", st, sizeof(st), at));
    CHECK_STR(cJSON_GetObjectItem(at, "mac")->valuestring, "02:11:22:33:44:55");
    CHECK_STR(cJSON_GetObjectItem(at, "ip")->valuestring, "192.168.1.9");
    CHECK_STR(cJSON_GetObjectItem(at, "source_type")->valuestring, "router");
    cJSON_Delete(at);
    CHECK(!pres_state(&l, "presence_1_x", st, sizeof(st), NULL));
    CHECK(!pres_state(&l, "presence_11_tracker", st, sizeof(st), NULL));
    CHECK_EQ(pres_service(&l, "presence_1_tracker", "switch.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(pres_service(&l, "presence_7_tracker", "switch.turn_on", NULL), HUB_ERR_NOT_FOUND);

    hub_device_t d;
    hub_entity_t e[2];
    CHECK_EQ(pres_device_count(&l), 2);
    CHECK_EQ(pres_device(&l, 1, &d, e, 2), 1);
    CHECK_STR(d.id, "presence_2");
    CHECK_STR(e[0].unique_id, "presence_2_tracker");
    CHECK_STR(e[0].domain, "device_tracker");
    CHECK_EQ(pres_device(&l, 2, &d, e, 2), -1);
}
