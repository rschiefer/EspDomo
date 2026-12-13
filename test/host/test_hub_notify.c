/* hub_notify: the notification list and its text filling. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_notify.h"
#include "testing.h"

TEST(hub_notify_list)
{
    static hub_notify_t n;
    hub_notify_init(&n);
    const hub_note_t *a = hub_notify_add(&n, "Door", "Back door opened", 100);
    CHECK_EQ(a->id, 1);
    hub_notify_add(&n, "", "Battery low", 200);
    CHECK_EQ(n.count, 2);
    CHECK_EQ(hub_notify_unread(&n), 2);
    CHECK_STR(n.n[1].title, "EspDomo");
    uint32_t seq = n.seq;
    hub_notify_mark_read(&n);
    CHECK_EQ(hub_notify_unread(&n), 0);
    CHECK(n.seq > seq);
    /* newest first in the JSON */
    cJSON *o = hub_notify_json(&n);
    const cJSON *l = cJSON_GetObjectItem(o, "notifications");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(l, 0), "message")->valuestring, "Battery low");
    cJSON_Delete(o);
    CHECK(hub_notify_dismiss(&n, 1));
    CHECK(!hub_notify_dismiss(&n, 1));
    CHECK_EQ(n.count, 1);
    /* full: the oldest goes */
    for (int i = 0; i < HUB_NOTIFY_MAX + 5; i++) hub_notify_add(&n, "t", "m", 300 + i);
    CHECK_EQ(n.count, HUB_NOTIFY_MAX);
    CHECK_EQ(n.n[HUB_NOTIFY_MAX - 1].t, 300 + HUB_NOTIFY_MAX + 4);
    /* save and load keep ids going up */
    char *s = hub_notify_export(&n);
    static hub_notify_t m;
    CHECK(hub_notify_load(&m, s));
    free(s);
    CHECK_EQ(m.count, HUB_NOTIFY_MAX);
    CHECK_EQ(hub_notify_add(&m, "x", "y", 1)->id, n.next_id);
    CHECK(!hub_notify_load(&m, "{}"));
    hub_notify_clear(&m);
    CHECK_EQ(m.count, 0);
    /* a long message is cut, not overrun */
    char big[400];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK_EQ(strlen(hub_notify_add(&m, big, big, 1)->message), HUB_NOTIFY_MSG_LEN - 1);
}

TEST(hub_notify_fill_text)
{
    char out[64];
    hub_notify_fill(out, sizeof(out), "{{entity}} is {{ state }} at {{time}} ({{automation}}) {{other}}", "Door alarm",
                    "Back door", "Open", "21:14");
    CHECK_STR(out, "Back door is Open at 21:14 (Door alarm) {{other}}");
    hub_notify_fill(out, sizeof(out), "{{entity}}!", NULL, NULL, NULL, NULL);
    CHECK_STR(out, "!");
    hub_notify_fill(out, 8, "{{automation}} long text", "abcdefghij", "", "", "");
    CHECK_STR(out, "abcdefg");
    hub_notify_fill(out, sizeof(out), "{{", "", "", "", "");
    CHECK_STR(out, "{{");
}
