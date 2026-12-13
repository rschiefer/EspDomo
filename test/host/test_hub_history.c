/* hub_history: state/event records, queries, save and load as lines. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_history.h"
#include "testing.h"

static char *js(cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

TEST(history_records_changes_only)
{
    hub_history_t h;
    CHECK(hub_history_init(&h, 8));
    hub_history_state(&h, "door", "off", 100);
    hub_history_state(&h, "door", "off", 110); /* same: not recorded */
    hub_history_state(&h, "door", "on", 120);
    hub_history_event(&h, "btn", "pressed", 125);
    hub_history_event(&h, "btn", "pressed", 126); /* events always are */
    hub_history_state(&h, "door", "off", 130);
    CHECK_EQ(h.count, 5);
    CHECK_EQ(hub_history_last_changed(&h, "door"), 130); /* the change, not a repeat */
    CHECK_EQ(hub_history_last_changed(&h, "btn"), 0);    /* events aren't states */
    CHECK_EQ(hub_history_last_changed(&h, "nope"), 0);
    char *s = js(hub_history_entity_json(&h, "door", 0, 10));
    CHECK_STR(s, "{\"entity_id\":\"door\",\"before\":null,\"changes\":[[100,\"off\"],[120,\"on\"],[130,\"off\"]]}");
    cJSON_free(s);
    /* since: what it was before, then the changes after */
    s = js(hub_history_entity_json(&h, "door", 121, 10));
    CHECK_STR(s, "{\"entity_id\":\"door\",\"before\":\"on\",\"changes\":[[130,\"off\"]]}");
    cJSON_free(s);
    /* limit: the newest, and the state before them */
    s = js(hub_history_entity_json(&h, "door", 0, 1));
    CHECK_STR(s, "{\"entity_id\":\"door\",\"before\":\"on\",\"changes\":[[130,\"off\"]]}");
    cJSON_free(s);
    s = js(hub_history_entity_json(&h, "btn", 0, 10));
    CHECK_STR(s, "{\"entity_id\":\"btn\",\"before\":null,\"changes\":[[125,\"pressed\",\"event\"],[126,\"pressed\",\"event\"]]}");
    cJSON_free(s);
    s = js(hub_history_entity_json(&h, "nobody", 0, 10));
    CHECK_STR(s, "{\"entity_id\":\"nobody\",\"before\":null,\"changes\":[]}");
    cJSON_free(s);
    s = js(hub_history_logbook_json(&h, 0, 2));
    CHECK_STR(s, "{\"entries\":[[130,\"door\",\"off\",\"s\"],[126,\"btn\",\"pressed\",\"e\"]]}");
    cJSON_free(s);
    s = js(hub_history_logbook_json(&h, 126, 2)); /* older than 126 */
    CHECK_STR(s, "{\"entries\":[[125,\"btn\",\"pressed\",\"e\"],[120,\"door\",\"on\",\"s\"]]}");
    cJSON_free(s);

    /* the ring keeps the newest */
    for (int i = 0; i < 10; i++) hub_history_state(&h, "temp", i % 2 ? "21" : "22", 200 + i);
    CHECK_EQ(h.count, 8);
    s = js(hub_history_logbook_json(&h, 0, 100));
    CHECK(!strstr(s, "\"door\""));
    cJSON_free(s);
    hub_history_state(&h, "new", "on", 140);
    CHECK_EQ(hub_history_last_changed(&h, "new"), 0); /* first seen isn't a change */
    /* a dropout (or restart) back to the same state keeps its time; a real change doesn't */
    hub_history_state(&h, "door", "unavailable", 150);
    CHECK_EQ(hub_history_last_changed(&h, "door"), 150);
    hub_history_state(&h, "door", "off", 160);
    CHECK_EQ(hub_history_last_changed(&h, "door"), 130);
    hub_history_state(&h, "door", "unknown", 170);
    hub_history_state(&h, "door", "on", 180);
    CHECK_EQ(hub_history_last_changed(&h, "door"), 180);
    hub_history_free(&h);
}

TEST(history_save_and_load_lines)
{
    hub_history_t h, r;
    CHECK(hub_history_init(&h, 100));
    hub_history_state(&h, "zwave_1_2_0_48_0_0", "on", 1797100000);
    hub_history_event(&h, "zwave_1_3_x_scene", "KeyPressed", 1797100001);
    hub_history_state(&h, "cam_1_motion", "a state far longer than twenty-four characters", 1797100002);
    char buf[64];
    /* whole lines only: a small buffer takes them a few at a time */
    size_t n = hub_history_take_unsaved(&h, buf, sizeof(buf));
    CHECK(n > 0 && n < sizeof(buf) && buf[n - 1] == '\n');
    CHECK_STR(buf, "1797100000\ts\tzwave_1_2_0_48_0_0\ton\n");
    char all[1024];
    strcpy(all, buf);
    while ((n = hub_history_take_unsaved(&h, buf, sizeof(buf))) > 0) strcat(all, buf);
    CHECK_EQ(h.unsaved, 0);
    CHECK(strstr(all, "1797100001\te\tzwave_1_3_x_scene\tKeyPressed\n") != NULL);
    hub_history_state(&h, "cam_1_motion", "off", 1797100003);
    CHECK_EQ(h.unsaved, 1);

    CHECK(hub_history_init(&r, 100));
    for (char *line = strtok(all, "\n"); line; line = strtok(NULL, "\n")) CHECK(hub_history_load_line(&r, line));
    CHECK(!hub_history_load_line(&r, "garbage"));
    CHECK(!hub_history_load_line(&r, "12\tx\tid\tst"));
    CHECK(!hub_history_load_line(&r, "12\ts\t\tst"));
    CHECK(!hub_history_load_line(&r, "-5\ts\tid\tst"));
    CHECK_EQ(r.count, 3);
    CHECK_EQ(r.unsaved, 0);
    /* loaded states count for change detection */
    hub_history_state(&r, "zwave_1_2_0_48_0_0", "on", 1797100100);
    CHECK_EQ(r.count, 3);
    CHECK_EQ(hub_history_last_changed(&r, "zwave_1_2_0_48_0_0"), 0); /* only seen in one state */
    CHECK(hub_history_load_line(&r, "1797100200\ts\tzwave_1_2_0_48_0_0\toff"));
    CHECK_EQ(hub_history_last_changed(&r, "zwave_1_2_0_48_0_0"), 1797100200); /* a saved change */
    char *s = js(hub_history_entity_json(&r, "cam_1_motion", 0, 5));
    CHECK(strstr(s, "\"a state far longer than\"") != NULL); /* cut to 23 characters */
    cJSON_free(s);
    hub_history_free(&h);
    hub_history_free(&r);
}

TEST(history_stamp_untimed)
{
    hub_history_t h;
    CHECK(hub_history_init(&h, 10));
    hub_history_state(&h, "a", "old", 50);
    char buf[256];
    hub_history_take_unsaved(&h, buf, sizeof(buf));
    hub_history_state(&h, "a", "on", 0);
    hub_history_state(&h, "b", "off", 0);
    hub_history_stamp(&h, 1000);
    cJSON *o = hub_history_logbook_json(&h, 0, 10);
    char *s = cJSON_PrintUnformatted(o);
    CHECK_STR(s, "{\"entries\":[[1000,\"b\",\"off\",\"s\"],[1000,\"a\",\"on\",\"s\"],[50,\"a\",\"old\",\"s\"]]}");
    cJSON_free(s);
    CHECK_EQ(hub_history_last_changed(&h, "b"), 0); /* first seen (before the clock): not a change */
    cJSON_Delete(o);
    hub_history_free(&h);
}
