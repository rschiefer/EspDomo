/* cam_model: the camera list and how cameras show up as hub devices. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cam_model.h"
#include "testing.h"

static const char *put(cam_list_t *l, const char *json, char *id)
{
    cJSON *b = cJSON_Parse(json);
    const char *r = cam_put(l, b, id, 16);
    cJSON_Delete(b);
    return r;
}

/* the camera's own Wi-Fi signal: only the number and channel kept, never the name or PIN */
TEST(cam_signal_parsed_and_listed)
{
    cam_list_t l;
    cam_list_init(&l);
    cJSON *b = cJSON_Parse("{\"name\":\"Porch\",\"host\":\"10.0.0.5\",\"pass\":\"pw\"}");
    char id[16];
    CHECK(cam_put(&l, b, id, sizeof(id)) == NULL);
    cJSON_Delete(b);
    cam_t *c = cam_find(&l, id);
    CHECK(c != NULL);
    if (!c) return;
    CHECK(cam_set_signal(c, "signal_strength=62\nsignal_strength-A=0\nessid=Home\nchannel=4\nwps_pin_code=12345670\n", 1000));
    CHECK_EQ(c->signal, 62);
    CHECK_EQ(c->channel, 4);
    CHECK(!cam_set_signal(c, "signal_strength=64\n", 1001)); /* moved under 5: no event */
    CHECK_EQ(c->signal, 64);
    CHECK(!cam_set_signal(c, "signal_strength=0\n", 1002));
    CHECK(!cam_set_signal(c, "signal_strength=101\n", 1002));
    CHECK(!cam_set_signal(c, "signal_strength=abc\n", 1002));
    CHECK(!cam_set_signal(c, "<html>404</html>", 1002));
    CHECK_EQ(c->signal, 64);
    cJSON *j = cam_list_json(&l, false);
    char *txt = cJSON_PrintUnformatted(j);
    CHECK(strstr(txt, "\"signal\":64") && strstr(txt, "\"channel\":4"));
    CHECK(!strstr(txt, "Home") && !strstr(txt, "12345670"));
    free(txt);
    cJSON_Delete(j);
}

TEST(cam_put_validates_and_keeps_password)
{
    cam_list_t l;
    cam_list_init(&l);
    char id[16];
    CHECK(put(&l, "{\"name\":\"Den\",\"host\":\"192.168.1.10\",\"user\":\"user1\",\"pass\":\"pass1\"}", id) == NULL);
    CHECK_STR(id, "cam_1");
    CHECK(put(&l, "{\"host\":\"192.168.1.9:8080\"}", id) == NULL);
    CHECK_STR(id, "cam_2");
    CHECK_STR(l.cams[1].name, "Camera");
    /* bad hosts: they end up in a URL */
    CHECK(put(&l, "{\"host\":\"1.2.3.4/x\"}", id) != NULL);
    CHECK(put(&l, "{\"host\":\"a b\"}", id) != NULL);
    CHECK(put(&l, "{\"host\":\"h:0\"}", id) != NULL);
    CHECK(put(&l, "{\"host\":\"h:\"}", id) != NULL);
    CHECK(put(&l, "{\"host\":\"\"}", id) != NULL);
    CHECK(put(&l, "{\"host\":\"192.168.1.10\"}", id) != NULL); /* already added */
    CHECK(put(&l, "{\"id\":\"cam_9\",\"host\":\"1.1.1.1\"}", id) != NULL);

    /* changing the name keeps the password */
    CHECK(put(&l, "{\"id\":\"cam_1\",\"name\":\"Living room\",\"host\":\"192.168.1.10\"}", id) == NULL);
    CHECK_STR(l.cams[0].pass, "pass1");
    CHECK_STR(l.cams[0].name, "Living room");

    /* the list never shows passwords unless asked */
    cJSON *pub = cam_list_json(&l, false);
    char *s = cJSON_PrintUnformatted(pub);
    cJSON_Delete(pub);
    CHECK(!strstr(s, "\"pass\""));
    CHECK(strstr(s, "\"has_pass\":true") != NULL);
    cJSON_free(s);

    /* ids are not reused while the list has a higher one */
    CHECK(cam_delete(&l, "cam_1"));
    CHECK(!cam_delete(&l, "cam_1"));
    CHECK(put(&l, "{\"host\":\"10.0.0.5\"}", id) == NULL);
    CHECK_STR(id, "cam_3");
    for (int i = 0; i < CAM_MAX; i++) {
        char b[64];
        snprintf(b, sizeof(b), "{\"host\":\"10.1.0.%d\"}", i);
        put(&l, b, id);
    }
    CHECK_EQ(l.count, CAM_MAX);
    CHECK(put(&l, "{\"host\":\"10.9.9.9\"}", id) != NULL);
}

TEST(cam_load_and_restore_keeps_secrets)
{
    cam_list_t l, r;
    cam_list_init(&l);
    char id[16];
    put(&l, "{\"name\":\"Den\",\"host\":\"192.168.1.10\",\"user\":\"u\",\"pass\":\"p1\"}", id);
    put(&l, "{\"name\":\"Base\",\"host\":\"192.168.1.9\",\"user\":\"u\",\"pass\":\"p2\"}", id);
    snprintf(l.cams[1].mac, sizeof(l.cams[1].mac), "AA:BB:CC:00:11:22");
    cJSON *full = cam_list_json(&l, true);
    CHECK(cam_list_load(&r, full, NULL));
    CHECK_EQ(r.count, 2);
    CHECK_STR(r.cams[1].pass, "p2");
    CHECK_STR(r.cams[1].mac, "AA:BB:CC:00:11:22"); /* kept: the camera is known at another address */
    CHECK_STR(r.cams[0].mac, "");
    CHECK_EQ(r.next_n, 3);
    cJSON_Delete(full);

    /* a backup without passwords: the stored ones are kept where id and host match */
    cJSON *pub = cJSON_Parse("[{\"id\":\"cam_1\",\"name\":\"Den\",\"host\":\"192.168.1.10\",\"user\":\"u\"},"
                             "{\"id\":\"cam_2\",\"name\":\"Base\",\"host\":\"192.168.1.77\",\"user\":\"u\"},"
                             "{\"id\":\"bad\",\"host\":\"1.1.1.1\"},{\"id\":\"cam_5\",\"host\":\"x/y\"}]");
    CHECK(cam_list_load(&r, pub, &l));
    CHECK_EQ(r.count, 2);
    CHECK_STR(r.cams[0].pass, "p1");
    CHECK_STR(r.cams[1].pass, "");
    cJSON_Delete(pub);
    CHECK(!cam_list_load(&r, NULL, NULL));
}

TEST(cam_hub_device_and_state)
{
    cam_list_t l;
    cam_list_init(&l);
    char id[16];
    put(&l, "{\"name\":\"Den\",\"host\":\"192.168.1.10\",\"user\":\"user1\",\"pass\":\"pass1\"}", id);
    cam_t *c = &l.cams[0];
    CHECK(cam_set_info(c, "hostname=RC8110AABB01\nmodel_number=RC8110\r\nmac=02:00:00:aa:bb:01\nwireless=on\n"));
    CHECK(!cam_set_info(c, "model_number=RC8110\n"));
    CHECK_STR(c->model, "RC8110");
    CHECK_STR(c->mac, "02:00:00:aa:bb:01");

    hub_device_t d;
    hub_entity_t e[4];
    CHECK_EQ(cam_device_count(&l), 1);
    CHECK_EQ(cam_device(&l, 0, &d, e, 4), 1);
    CHECK_EQ(cam_device(&l, 1, &d, e, 4), -1);
    CHECK_STR(d.id, "cam_1");
    CHECK_STR(d.model, "RC8110");
    CHECK_STR(e[0].unique_id, "cam_1_camera");
    CHECK_STR(e[0].domain, "camera");

    char st[32];
    cJSON *a = cJSON_CreateObject();
    CHECK(cam_state(&l, "cam_1_camera", st, sizeof(st), a));
    CHECK_STR(st, "unknown");
    CHECK_STR(cJSON_GetObjectItem(a, "entity_picture")->valuestring, "/api/cams/cam_1/snapshot");
    cJSON_Delete(a);
    CHECK(cam_set_result(c, true, NULL, 1000)); /* first result is a change */
    CHECK(!cam_set_result(c, true, NULL, 1001));
    CHECK(cam_state(&l, "cam_1_camera", st, sizeof(st), NULL));
    CHECK_STR(st, "idle");
    /* one or two misses: still online (weak Wi-Fi); the third in a row: offline */
    CHECK(!cam_set_result(c, false, "timed out", 1002));
    CHECK(!cam_set_result(c, false, "timed out", 1003));
    CHECK(cam_state(&l, "cam_1_camera", st, sizeof(st), NULL));
    CHECK_STR(st, "idle");
    CHECK(!cam_set_result(c, true, NULL, 1004)); /* an answer clears the count */
    CHECK(!cam_set_result(c, false, "timed out", 1005));
    CHECK(!cam_set_result(c, false, "timed out", 1006));
    CHECK(cam_set_result(c, false, "timed out", 1007));
    CHECK(cam_state(&l, "cam_1_camera", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");
    CHECK(!cam_set_result(c, false, "timed out", 1008));
    CHECK_STR(c->error, "timed out");
    CHECK(!cam_state(&l, "cam_1", st, sizeof(st), NULL));
    CHECK(!cam_state(&l, "cam_10_camera", st, sizeof(st), NULL));
    CHECK(cam_of(&l, "cam_10_camera") == NULL);
    CHECK_EQ(cam_service(&l, "cam_1_camera", "camera.turn_on", NULL), HUB_ERR_NOT_SUPPORTED);
    CHECK_EQ(cam_service(&l, "cam_2_camera", "camera.turn_on", NULL), HUB_ERR_NOT_FOUND);

    char auth[128];
    cam_auth_header(c, auth, sizeof(auth));
    CHECK_STR(auth, "Basic dXNlcjE6cGFzczE=");
    c->user[0] = 0;
    cam_auth_header(c, auth, sizeof(auth));
    CHECK_STR(auth, "");
}

TEST(cam_motion_sensor)
{
    cam_list_t l;
    cam_list_init(&l);
    char id[16];
    put(&l, "{\"name\":\"Den\",\"host\":\"192.168.1.10\",\"user\":\"u\",\"pass\":\"p\"}", id);
    cam_t *c = &l.cams[0];
    hub_device_t d;
    hub_entity_t e[4];
    bool changed;
    /* off: no motion entity, events refused */
    CHECK_EQ(cam_device(&l, 0, &d, e, 4), 1);
    CHECK(!cam_motion(c, "k", 10, &changed));
    CHECK(!cam_set_motion(c, true, NULL)); /* needs a key */
    CHECK(cam_set_motion(c, true, "0123456789abcdef"));
    CHECK(!cam_set_motion(c, true, "ffff"));
    CHECK_STR(c->key, "0123456789abcdef");
    CHECK_EQ(cam_device(&l, 0, &d, e, 4), 2);
    CHECK_STR(e[1].unique_id, "cam_1_motion");
    CHECK_STR(e[1].device_class, "motion");
    char path[96];
    cam_motion_path(c, path, sizeof(path));
    CHECK_STR(path, "/api/cams/cam_1/motion?key=0123456789abcdef");

    char st[16];
    CHECK(cam_state(&l, "cam_1_motion", st, sizeof(st), NULL));
    CHECK_STR(st, "off");
    CHECK(!cam_motion(c, "wrong", 100, &changed));
    CHECK(!cam_motion(c, NULL, 100, &changed));
    CHECK(cam_motion(c, "0123456789abcdef", 100, &changed) && changed);
    CHECK(cam_motion(c, "0123456789abcdef", 110, &changed) && !changed);
    CHECK(cam_state(&l, "cam_1_motion", st, sizeof(st), NULL));
    CHECK_STR(st, "on");
    char ids[4][16];
    CHECK_EQ(cam_motion_expire(&l, 110 + CAM_MOTION_HOLD_S - 1, ids, 4), 0);
    CHECK_EQ(cam_motion_expire(&l, 110 + CAM_MOTION_HOLD_S, ids, 4), 1);
    CHECK_STR(ids[0], "cam_1");
    CHECK(cam_state(&l, "cam_1_motion", st, sizeof(st), NULL));
    CHECK_STR(st, "off");
    for (int k = 0; k < CAM_OFFLINE_FAILS; k++) cam_set_result(c, false, "timed out", 200);
    CHECK(cam_state(&l, "cam_1_motion", st, sizeof(st), NULL));
    CHECK_STR(st, "unavailable");

    /* saved with the key; the public list has neither key nor password */
    cJSON *full = cam_list_json(&l, true), *pub = cam_list_json(&l, false);
    char *a = cJSON_PrintUnformatted(full), *b = cJSON_PrintUnformatted(pub);
    CHECK(strstr(a, "\"key\":\"0123456789abcdef\"") && strstr(a, "\"motion\":true"));
    CHECK(!strstr(b, "0123456789abcdef") && strstr(b, "\"motion\":true"));
    cam_list_t r;
    CHECK(cam_list_load(&r, full, NULL));
    CHECK(r.cams[0].motion_on);
    CHECK_STR(r.cams[0].key, "0123456789abcdef");
    /* without a key motion can't stay on */
    cJSON *nokey = cJSON_Parse("[{\"id\":\"cam_1\",\"host\":\"192.168.1.99\",\"motion\":true}]");
    CHECK(cam_list_load(&r, nokey, &l));
    CHECK(!r.cams[0].motion_on);
    cJSON_Delete(nokey);
    cJSON_free(a);
    cJSON_free(b);
    cJSON_Delete(full);
    cJSON_Delete(pub);

    CHECK(cam_set_motion(c, false, NULL));
    CHECK_EQ(cam_device(&l, 0, &d, e, 4), 1);
    CHECK(!cam_state(&l, "cam_1_motion", st, sizeof(st), NULL));
}

TEST(cam_picture_and_camera_settings)
{
    cam_list_t l;
    cam_list_init(&l);
    char id[16], p[64];
    cJSON *b = cJSON_Parse("{\"name\":\"Porch\",\"host\":\"192.168.1.30\"}");
    CHECK(!cam_put(&l, b, id, sizeof(id)));
    cJSON_Delete(b);
    cam_t *c = cam_find(&l, id);
    /* defaults: 1280x720 at the best quality live, low quality for the dashboard */
    CHECK_EQ(cam_size(c), 4);
    CHECK_EQ(cam_quality(c), 1);
    cam_snapshot_path(c, true, p, sizeof(p));
    CHECK_STR(p, "/img/snapshot.cgi?size=4&quality=1");
    cam_snapshot_path(c, false, p, sizeof(p));
    CHECK_STR(p, "/img/snapshot.cgi?size=4&quality=4");

    b = cJSON_Parse("{\"id\":\"cam_1\",\"host\":\"192.168.1.30\",\"size\":3,\"quality\":5}");
    CHECK(!cam_put(&l, b, id, sizeof(id)));
    cJSON_Delete(b);
    cam_snapshot_path(c, false, p, sizeof(p));
    CHECK_STR(p, "/img/snapshot.cgi?size=3&quality=5");
    const char *bad[] = {"{\"id\":\"cam_1\",\"host\":\"192.168.1.30\",\"size\":5}",
                         "{\"id\":\"cam_1\",\"host\":\"192.168.1.30\",\"quality\":0}",
                         "{\"id\":\"cam_1\",\"host\":\"192.168.1.30\",\"size\":\"big\"}"};
    for (int i = 0; i < 3; i++) {
        b = cJSON_Parse(bad[i]);
        CHECK(cam_put(&l, b, id, sizeof(id)) != NULL);
        cJSON_Delete(b);
    }
    CHECK_EQ(cam_size(c), 3);
    /* a new address keeps the picture settings; saved and loaded back */
    b = cJSON_Parse("{\"id\":\"cam_1\",\"host\":\"192.168.1.31\"}");
    CHECK(!cam_put(&l, b, id, sizeof(id)));
    cJSON_Delete(b);
    CHECK_EQ(cam_size(c), 3);
    CHECK_EQ(cam_quality(c), 5);
    cJSON *full = cam_list_json(&l, true);
    cam_list_t r;
    CHECK(cam_list_load(&r, full, NULL));
    CHECK_EQ(cam_size(&r.cams[0]), 3);
    CHECK_EQ(cam_quality(&r.cams[0]), 5);
    cJSON_Delete(full);

    /* the camera's own settings, read from its get_group text */
    cJSON *o = cJSON_CreateObject();
    cam_settings_json("VIDEO", "[VIDEO]\ntime_stamp=1\npower_line=60\ncolor=0\nexposure=4\nflip=1\nmirror=0\n"
                               "dn_sch=3\nnight_mode=0\ncontrast=9\n", o);
    cam_settings_json("SYSTEM", "[SYSTEM]\nled_mode=1\nirled_mode=1\nirled_lum=3\n", o);
    char *j = cJSON_PrintUnformatted(o);
    CHECK_STR(j, "{\"night\":3,\"light\":0,\"brightness\":4,\"flip\":1,\"mirror\":0,\"timestamp\":1,"
                 "\"power_line\":60,\"ir_level\":3,\"status_light\":1}"); /* contrast=9 is out of range: left out */
    cJSON_free(j);
    cJSON_Delete(o);

    /* and written back as set_group queries, one per group */
    char q[256];
    b = cJSON_Parse("{\"night\":0,\"flip\":true,\"brightness\":6,\"status_light\":false,\"size\":4}");
    CHECK(!cam_settings_query("VIDEO", b, q, sizeof(q)));
    CHECK_STR(q, "dn_sch=0&exposure=6&flip=1");
    CHECK(!cam_settings_query("SYSTEM", b, q, sizeof(q)));
    CHECK_STR(q, "led_mode=0");
    cJSON_Delete(b);
    b = cJSON_Parse("{\"timestamp\":1}");
    CHECK(!cam_settings_query("SYSTEM", b, q, sizeof(q)));
    CHECK_STR(q, "");
    cJSON_Delete(b);
    const char *wrong[] = {"{\"night\":1}", "{\"power_line\":55}", "{\"brightness\":8}", "{\"flip\":\"yes\"}",
                           "{\"contrast\":4.5}"};
    for (int i = 0; i < 5; i++) {
        b = cJSON_Parse(wrong[i]);
        CHECK(cam_settings_query("VIDEO", b, q, sizeof(q)) != NULL);
        cJSON_Delete(b);
    }
}
