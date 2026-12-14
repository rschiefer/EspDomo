#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_mqtt.h"
#include "testing.h"

static const hub_mqtt_ctx_t X = {.prefix = "zwave", .disc_prefix = "homeassistant", .hub_id = "espdomo_0000abcd"};

static hub_device_t dev(const char *id, const char *name)
{
    hub_device_t d;
    memset(&d, 0, sizeof(d));
    snprintf(d.id, sizeof(d.id), "%s", id);
    snprintf(d.name, sizeof(d.name), "%s", name);
    snprintf(d.manufacturer, sizeof(d.manufacturer), "TP-Link");
    snprintf(d.model, sizeof(d.model), "HS100(US)");
    return d;
}

static hub_entity_t ent(const char *uid, const char *dev_id, const char *name, const char *domain)
{
    hub_entity_t e;
    memset(&e, 0, sizeof(e));
    snprintf(e.unique_id, sizeof(e.unique_id), "%s", uid);
    snprintf(e.device_id, sizeof(e.device_id), "%s", dev_id);
    snprintf(e.name, sizeof(e.name), "%s", name);
    e.domain = domain;
    return e;
}

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(x) ? x->valuestring : "";
}

TEST(hub_mqtt_switch)
{
    hub_device_t d = dev("kasa_1", "Lamp");
    hub_entity_t e = ent("kasa_1_switch", "kasa_1", "Lamp", "switch");
    char topic[160];
    cJSON *c = hub_mqtt_discovery(&X, &d, &e, NULL, "Desk lamp", "Study", NULL, topic, sizeof(topic));
    CHECK(c != NULL);
    CHECK_STR(topic, "homeassistant/switch/espdomo_0000abcd_kasa_1/kasa_1_switch/config");
    /* named like the device (the user's name differs from the entity's own: still its main entity) */
    CHECK(cJSON_IsString(cJSON_GetObjectItem(c, "name")));
    CHECK_STR(str(c, "unique_id"), "espdomo_0000abcd_kasa_1_switch");
    CHECK_STR(str(c, "state_topic"), "zwave/hub/kasa_1_switch/state");
    CHECK_STR(str(c, "command_topic"), "zwave/hub/kasa_1_switch/set");
    CHECK_STR(str(c, "payload_on"), "ON");
    const cJSON *dv = cJSON_GetObjectItem(c, "device");
    CHECK_STR(str(dv, "name"), "Desk lamp");
    CHECK_STR(str(dv, "suggested_area"), "Study");
    CHECK_STR(str(dv, "via_device"), "espdomo_0000abcd");
    CHECK_STR(str(dv, "manufacturer"), "TP-Link");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "availability")) == 2);
    cJSON_Delete(c);
    /* the entity named like its device: no own name */
    c = hub_mqtt_discovery(&X, &d, &e, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(cJSON_IsNull(cJSON_GetObjectItem(c, "name")));
    cJSON_Delete(c);

    char *s = hub_mqtt_state_payload(&e, "on", NULL);
    cJSON *j = cJSON_Parse(s);
    CHECK_STR(str(j, "state"), "on");
    CHECK_STR(str(j, "avail"), "online");
    CHECK(cJSON_IsObject(cJSON_GetObjectItem(j, "attrs")));
    cJSON_Delete(j);
    free(s);
    s = hub_mqtt_state_payload(&e, "unavailable", NULL);
    CHECK(strstr(s, "\"avail\":\"offline\"") != NULL);
    free(s);

    char svc[48];
    cJSON *data;
    CHECK(hub_mqtt_command(&e, "ON", 2, svc, sizeof(svc), &data));
    CHECK_STR(svc, "switch.turn_on");
    cJSON_Delete(data);
    CHECK(hub_mqtt_command(&e, "OFF", 3, svc, sizeof(svc), &data));
    CHECK_STR(svc, "switch.turn_off");
    cJSON_Delete(data);
    CHECK(!hub_mqtt_command(&e, "ONX", 3, svc, sizeof(svc), &data) && !data);

    /* an input_boolean is a switch in HA, turned on as itself in the hub */
    hub_entity_t ib = ent("helper_h1", "helper_h1", "Guest mode", "input_boolean");
    CHECK_STR(hub_mqtt_component(&ib), "switch");
    CHECK(hub_mqtt_command(&ib, "ON", 2, svc, sizeof(svc), &data));
    CHECK_STR(svc, "input_boolean.turn_on");
    cJSON_Delete(data);

    char id[64];
    CHECK(hub_mqtt_command_entity("zwave", "zwave/hub/kasa_1_switch/set", id, sizeof(id)));
    CHECK_STR(id, "kasa_1_switch");
    CHECK(!hub_mqtt_command_entity("zwave", "zwave/node5/x/set", id, sizeof(id)));
    CHECK(!hub_mqtt_command_entity("zwave", "zwave/hub//set", id, sizeof(id)));
    CHECK(!hub_mqtt_command_entity("zwave", "zwave/hub/a/b/set", id, sizeof(id)));
    CHECK(!hub_mqtt_command_entity("zwave", "zwavex/hub/a/set", id, sizeof(id)));
}

TEST(hub_mqtt_light)
{
    hub_device_t d = dev("mesh_1", "Color bulb");
    hub_entity_t e = ent("mesh_1_light", "mesh_1", "Color bulb", "light");
    cJSON *attrs = cJSON_Parse("{\"supported_color_modes\":[\"color_temp\",\"hs\"],\"color_mode\":\"hs\",\"brightness\":128,"
                               "\"hs_color\":[240,100],\"min_color_temp_kelvin\":2700,\"max_color_temp_kelvin\":6500}");
    char topic[160];
    cJSON *c = hub_mqtt_discovery(&X, &d, &e, NULL, NULL, NULL, attrs, topic, sizeof(topic));
    CHECK_STR(str(c, "schema"), "json");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(c, "brightness")) && cJSON_IsTrue(cJSON_GetObjectItem(c, "color_temp_kelvin")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "supported_color_modes")) == 2);
    CHECK(cJSON_GetObjectItem(c, "min_kelvin")->valueint == 2700);
    CHECK(!cJSON_GetObjectItem(c, "json_attributes_topic"));
    cJSON_Delete(c);

    char *s = hub_mqtt_state_payload(&e, "on", attrs);
    cJSON *j = cJSON_Parse(s);
    CHECK_STR(str(j, "state"), "ON");
    CHECK(cJSON_GetObjectItem(j, "brightness")->valueint == 128);
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "color"), "h")->valueint == 240);
    CHECK_STR(str(j, "color_mode"), "hs");
    cJSON_Delete(j);
    free(s);
    cJSON_Delete(attrs);

    /* a plain on/off light (a group of them) */
    c = hub_mqtt_discovery(&X, &d, &e, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(c, "brightness")));
    CHECK_STR(cJSON_GetArrayItem(cJSON_GetObjectItem(c, "supported_color_modes"), 0)->valuestring, "onoff");
    cJSON_Delete(c);

    char svc[48];
    cJSON *data;
    const char *cmd = "{\"state\":\"ON\",\"brightness\":200,\"color\":{\"h\":30.5,\"s\":80},\"transition\":2}";
    CHECK(hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
    CHECK_STR(svc, "light.turn_on");
    CHECK(cJSON_GetObjectItem(data, "brightness")->valueint == 200);
    CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(data, "hs_color"), 0)->valuedouble == 30.5);
    CHECK(cJSON_GetObjectItem(data, "transition")->valueint == 2);
    cJSON_Delete(data);
    cmd = "{\"state\":\"ON\",\"color_temp\":3000}";
    CHECK(hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
    CHECK(cJSON_GetObjectItem(data, "color_temp_kelvin")->valueint == 3000);
    cJSON_Delete(data);
    cmd = "{\"state\":\"OFF\"}";
    CHECK(hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
    CHECK_STR(svc, "light.turn_off");
    cJSON_Delete(data);
    CHECK(!hub_mqtt_command(&e, "ON", 2, svc, sizeof(svc), &data));
}

TEST(hub_mqtt_other_domains)
{
    hub_device_t d = dev("cam_2", "Garage cam");
    char topic[160], svc[48];
    cJSON *data;

    hub_entity_t m = ent("cam_2_motion", "cam_2", "Motion", "binary_sensor");
    m.device_class = "motion";
    cJSON *c = hub_mqtt_discovery(&X, &d, &m, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK_STR(str(c, "device_class"), "motion");
    CHECK_STR(str(c, "payload_on"), "on");
    CHECK(strstr(str(c, "value_template"), "None") != NULL);
    CHECK(!cJSON_GetObjectItem(c, "command_topic"));
    CHECK(!hub_mqtt_command(&m, "ON", 2, svc, sizeof(svc), &data));
    cJSON_Delete(c);

    /* cameras themselves aren't bridged (no image over MQTT) */
    hub_entity_t cam = ent("cam_2_camera", "cam_2", "Garage cam", "camera");
    CHECK(!hub_mqtt_discovery(&X, &d, &cam, NULL, NULL, NULL, NULL, topic, sizeof(topic)));

    hub_entity_t t = ent("presence_1_tracker", "presence_1", "Alex phone", "device_tracker");
    c = hub_mqtt_discovery(&X, &d, &t, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK_STR(str(c, "payload_not_home"), "not_home");
    CHECK_STR(str(c, "state_topic"), "zwave/hub/presence_1_tracker/where");
    char pt[128], pp[16];
    CHECK(hub_mqtt_plain_state("zwave", &t, "unknown", pt, sizeof(pt), pp, sizeof(pp)));
    CHECK_STR(pt, "zwave/hub/presence_1_tracker/where");
    CHECK_STR(pp, "None");
    CHECK(hub_mqtt_plain_state("zwave", &t, "home", pt, sizeof(pt), pp, sizeof(pp)));
    CHECK_STR(pp, "home");
    CHECK(!hub_mqtt_plain_state("zwave", &m, "on", pt, sizeof(pt), pp, sizeof(pp)));
    CHECK(strstr(topic, "/device_tracker/") != NULL);
    cJSON_Delete(c);

    hub_entity_t sel = ent("helper_h2", "helper_h2", "House mode", "input_select");
    CHECK(!hub_mqtt_discovery(&X, &d, &sel, NULL, NULL, NULL, NULL, topic, sizeof(topic))); /* no options: not yet */
    cJSON *attrs = cJSON_Parse("{\"options\":[\"Home\",\"Away\"]}");
    c = hub_mqtt_discovery(&X, &d, &sel, NULL, NULL, NULL, attrs, topic, sizeof(topic));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "options")) == 2);
    cJSON_Delete(c);
    cJSON_Delete(attrs);
    CHECK(hub_mqtt_command(&sel, "Away", 4, svc, sizeof(svc), &data));
    CHECK_STR(svc, "input_select.select_option");
    CHECK_STR(str(data, "option"), "Away");
    cJSON_Delete(data);

    hub_entity_t tm = ent("helper_h3", "helper_h3", "Egg timer", "timer");
    c = hub_mqtt_discovery(&X, &d, &tm, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(strstr(topic, "/sensor/") != NULL && !cJSON_GetObjectItem(c, "command_topic"));
    cJSON_Delete(c);

    hub_entity_t sc = ent("scene_s1", "scene_s1", "Movie night", "scene");
    c = hub_mqtt_discovery(&X, &d, &sc, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(!cJSON_GetObjectItem(c, "state_topic") && cJSON_GetObjectItem(c, "command_topic"));
    cJSON_Delete(c);
    CHECK(hub_mqtt_command(&sc, "ON", 2, svc, sizeof(svc), &data));
    CHECK_STR(svc, "scene.turn_on");
    cJSON_Delete(data);

    hub_entity_t cv = ent("group_g2_state", "group_g2", "Blinds", "cover");
    cv.supported_features = HUB_COVER_OPEN | HUB_COVER_CLOSE | HUB_COVER_STOP;
    c = hub_mqtt_discovery(&X, &d, &cv, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(!cJSON_GetObjectItem(c, "position_topic") && !cJSON_GetObjectItem(c, "payload_stop"));
    cJSON_Delete(c);
    CHECK(hub_mqtt_command(&cv, "STOP", 4, svc, sizeof(svc), &data));
    CHECK_STR(svc, "cover.stop_cover");
    cJSON_Delete(data);
    CHECK(hub_mqtt_command(&cv, "40", 2, svc, sizeof(svc), &data));
    CHECK_STR(svc, "cover.set_cover_position");
    CHECK(cJSON_GetObjectItem(data, "position")->valueint == 40);
    cJSON_Delete(data);
    CHECK(!hub_mqtt_command(&cv, "140", 3, svc, sizeof(svc), &data));

    hub_entity_t n = ent("x_num", "x", "Volume", "number");
    CHECK(hub_mqtt_command(&n, "2.5", 3, svc, sizeof(svc), &data));
    CHECK_STR(svc, "number.set_value");
    CHECK(cJSON_GetObjectItem(data, "value")->valuedouble == 2.5);
    cJSON_Delete(data);
    CHECK(!hub_mqtt_command(&n, "2.5x", 4, svc, sizeof(svc), &data));
    CHECK(!hub_mqtt_command(&n, "nan", 3, svc, sizeof(svc), &data));
}

TEST(hub_mqtt_alarm)
{
    hub_device_t d = dev("alarm", "Alarm");
    hub_entity_t e = ent("alarm_panel", "alarm", "Alarm", "alarm_control_panel");
    e.supported_features = 1 | 2 | 4 | 8;
    char topic[160], svc[48];
    cJSON *attrs = cJSON_Parse("{\"code_format\":\"number\",\"code_arm_required\":false}");
    cJSON *c = hub_mqtt_discovery(&X, &d, &e, NULL, NULL, NULL, attrs, topic, sizeof(topic));
    CHECK_STR(str(c, "code"), "REMOTE_CODE");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(c, "code_arm_required")) && cJSON_IsTrue(cJSON_GetObjectItem(c, "code_disarm_required")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "supported_features")) == 4);
    cJSON_Delete(c);
    cJSON_Delete(attrs);
    /* no PIN set: HA asks for none */
    c = hub_mqtt_discovery(&X, &d, &e, NULL, NULL, NULL, NULL, topic, sizeof(topic));
    CHECK(!cJSON_GetObjectItem(c, "code") && cJSON_IsFalse(cJSON_GetObjectItem(c, "code_disarm_required")));
    cJSON_Delete(c);

    cJSON *data;
    const char *cmd = "{\"action\":\"DISARM\",\"code\":\"1234\"}";
    CHECK(hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
    CHECK_STR(svc, "alarm_control_panel.alarm_disarm");
    CHECK_STR(str(data, "code"), "1234");
    cJSON_Delete(data);
    cmd = "{\"action\":\"ARM_AWAY\",\"code\":\"\"}";
    CHECK(hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
    CHECK_STR(svc, "alarm_control_panel.alarm_arm_away");
    CHECK(!cJSON_GetObjectItem(data, "code"));
    cJSON_Delete(data);
    cmd = "{\"action\":\"ARM_VACATION\"}";
    CHECK(!hub_mqtt_command(&e, cmd, strlen(cmd), svc, sizeof(svc), &data));
}
