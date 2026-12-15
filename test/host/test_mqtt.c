#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "harness.h"
#include "testing.h"
#include "zw_defs.h"
#include "zw_api.h"
#include "zw_mqtt.h"

static harness_t H;

static cJSON *disc(harness_t *h, uint16_t node, uint8_t ep, uint8_t cc, uint8_t prop, uint8_t prop2, char *topic)
{
    zw_node_t *n = zw_ctrl_node(&h->ctrl, node);
    const zw_value_t *v = n ? zw_node_value(n, ep, cc, prop, prop2) : NULL;
    if (!v) return NULL;
    return zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n, v, topic, 128);
}

static const char *str(cJSON *o, const char *k)
{
    cJSON *x = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(x) ? x->valuestring : "";
}

TEST(mqtt_discovery_and_state)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    sim_add_dimmer(&h->sim, 4);
    sim_add_thermostat(&h->sim, 7);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", "Den");
    char topic[128];

    cJSON *o = disc(h, 2, 0, CC_SWITCH_BINARY, 0, 0, topic);
    CHECK(o != NULL);
    CHECK_STR(topic, "homeassistant/switch/espdomo_1a2b3c4d_2/0_37_0_0/config");
    CHECK_STR(str(o, "state_topic"), "zwave/node2/0_37_0_0");
    CHECK_STR(str(o, "command_topic"), "zwave/node2/0_37_0_0/set");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "device"), "manufacturer")->valuestring, "Zooz");
    cJSON *av = cJSON_GetObjectItem(o, "availability");
    CHECK_EQ(cJSON_GetArraySize(av), 2);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(av, 0), "topic")->valuestring, "zwave/status");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(av, 1), "topic")->valuestring, "zwave/node2/status");
    CHECK_STR(str(o, "availability_mode"), "all");
    zw_node_t *n2 = zw_ctrl_node(&h->ctrl, 2);
    CHECK_STR(zw_mqtt_node_status_payload(n2), "online");
    zw_node_status_t was = n2->status;
    n2->status = ZW_STATUS_DEAD;
    CHECK_STR(zw_mqtt_node_status_payload(n2), "offline");
    n2->status = was;
    CHECK_STR(str(cJSON_GetObjectItem(o, "device"), "name"), "Lamp");
    CHECK_STR(str(cJSON_GetObjectItem(o, "device"), "suggested_area"), "Den");
    cJSON_Delete(o);

    o = disc(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, topic);
    CHECK(o && strstr(topic, "/light/"));
    CHECK_EQ(cJSON_GetObjectItem(o, "brightness_scale")->valueint, 99);
    cJSON_Delete(o);

    o = disc(h, 3, 0, CC_SENSOR_MULTILEVEL, 1, 0, topic);
    CHECK(o && strstr(topic, "/sensor/"));
    CHECK_STR(str(o, "device_class"), "temperature");
    CHECK_STR(str(o, "unit_of_measurement"), "°C");
    cJSON_Delete(o);
    o = disc(h, 3, 0, CC_BATTERY, 0, 0, topic);
    CHECK(o);
    if (o) CHECK_STR(str(o, "device_class"), "battery");
    cJSON_Delete(o);

    o = disc(h, 7, 0, CC_THERMOSTAT_SETPOINT, 1, 0, topic);
    CHECK(o && strstr(topic, "/number/"));
    if (o) CHECK_EQ(cJSON_GetObjectItem(o, "min")->valueint, 40); /* Fahrenheit */
    cJSON_Delete(o);
    /* Thermostat: one climate entity on the mode value, wired to the other values' topics */
    o = disc(h, 7, 0, CC_THERMOSTAT_MODE, 0, 0, topic);
    CHECK(o && strstr(topic, "/climate/"));
    if (o) {
        CHECK_STR(str(o, "name"), "Thermostat");
        CHECK_STR(str(o, "mode_state_topic"), "zwave/node7/0_64_0_0");
        CHECK_STR(str(o, "mode_command_topic"), "zwave/node7/0_64_0_0/set");
        CHECK(strstr(str(o, "mode_state_template"), "1:'heat'") != NULL);
        CHECK(strstr(str(o, "mode_command_template"), "'cool':2") != NULL);
        /* every mode the templates produce is offered */
        cJSON *modes = cJSON_GetObjectItem(o, "modes"), *it;
        CHECK_EQ(cJSON_GetArraySize(modes), 4); /* the ones it supports: off, heat, cool, heat_cool */
        cJSON_ArrayForEach(it, modes)
        {
            char q[32];
            snprintf(q, sizeof(q), "'%s'", it->valuestring);
            CHECK(strstr(str(o, "mode_state_template"), q) != NULL);
            CHECK(strstr(str(o, "mode_command_template"), q) != NULL);
        }
        /* setpoints through the hub's own topics, which follow the mode (one target or a range) */
        CHECK_STR(str(o, "temperature_command_topic"), "zwave/node7/climate0/target/set");
        CHECK_STR(str(o, "temperature_state_topic"), "zwave/node7/climate0/target");
        CHECK_STR(str(o, "temperature_unit"), "F");
        CHECK(cJSON_GetObjectItem(o, "state_topic") == NULL);
        CHECK(strstr(str(o, "current_temperature_topic"), "zwave/node7/0_49_1_0") != NULL);
        CHECK_STR(str(o, "action_topic"), "zwave/node7/0_66_0_0");
        CHECK(strstr(str(o, "action_template"), "'heating'") != NULL);
    }
    cJSON_Delete(o);
    {
        zw_node_t *n7 = zw_ctrl_node(&h->ctrl, 7);
        zw_value_t *mode = (zw_value_t *)zw_node_value(n7, 0, CC_THERMOSTAT_MODE, 0, 0);
        const zw_value_t *hsp = zw_node_value(n7, 0, CC_THERMOSTAT_SETPOINT, 1, 0);
        const zw_value_t *csp = zw_node_value(n7, 0, CC_THERMOSTAT_SETPOINT, 2, 0);
        char t[24], lo[24], hi[24], hs[24], cs[24];
        if (mode && hsp) {
            zw_value_format(hsp, hs, sizeof(hs));
            if (csp) zw_value_format(csp, cs, sizeof(cs));
            int32_t was = mode->value;
            mode->value = 1; /* heat: one target, the heating setpoint */
            zw_mqtt_climate_payloads(n7, 0, t, lo, hi, sizeof(t));
            CHECK_STR(t, hs);
            CHECK_STR(lo, "None");
            CHECK_STR(hi, "None");
            if (csp) {
                mode->value = 2; /* cool */
                zw_mqtt_climate_payloads(n7, 0, t, lo, hi, sizeof(t));
                CHECK_STR(t, cs);
                mode->value = 3; /* auto: the range */
                zw_mqtt_climate_payloads(n7, 0, t, lo, hi, sizeof(t));
                CHECK_STR(t, "None");
                CHECK_STR(lo, hs);
                CHECK_STR(hi, cs);
            }
            mode->value = 0; /* off: nothing */
            zw_mqtt_climate_payloads(n7, 0, t, lo, hi, sizeof(t));
            CHECK_STR(t, "None");
            mode->value = was;
        } else {
            CHECK(!"thermostat values");
        }
        char tt[64];
        zw_mqtt_climate_topic("zwave", 7, 0, "low", tt, sizeof(tt));
        CHECK_STR(tt, "zwave/node7/climate0/low");
    }
    {
        const zw_value_t *sp = zw_node_value(zw_ctrl_node(&h->ctrl, 7), 0, CC_THERMOSTAT_SETPOINT, 1, 0);
        CHECK(sp && zw_mqtt_climate_input(sp));
        const zw_value_t *tm = zw_node_value(zw_ctrl_node(&h->ctrl, 7), 0, CC_THERMOSTAT_MODE, 0, 0);
        CHECK(tm && !zw_mqtt_climate_input(tm));
    }

    /* Notification: only the events matching the device class turn it on */
    {
        zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
        zw_value_t fake = {.cc = CC_NOTIFICATION, .prop = 7, .value = 3};
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &fake, topic, sizeof(topic));
        CHECK(o && strstr(topic, "/binary_sensor/"));
        CHECK_STR(str(o, "device_class"), "motion");
        CHECK_STR(str(o, "value_template"), "{{ 'ON' if value | int in [7, 8] else 'OFF' }}");
        cJSON_Delete(o);
        fake.prop = 6;
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &fake, topic, sizeof(topic));
        CHECK_STR(str(o, "value_template"), "{{ 'ON' if value | int == 22 else 'OFF' }}");
        cJSON_Delete(o);
        fake.prop = 1;
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &fake, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "smoke");
        CHECK(strstr(str(o, "value_template"), "in [1, 2]") != NULL);
        cJSON_Delete(o);
        fake.prop = 8; /* power management: generic problem */
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &fake, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "problem");
        CHECK(strstr(str(o, "value_template"), "!= 0") != NULL);
        cJSON_Delete(o);
        /* Binary Sensor: type -> device class */
        zw_value_t bin = {.cc = CC_SENSOR_BINARY, .prop = 10};
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &bin, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "door");
        cJSON_Delete(o);
        bin.prop = 12;
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &bin, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "motion");
        cJSON_Delete(o);
        bin.prop = 1; /* general purpose */
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &bin, topic, sizeof(topic));
        CHECK(o && cJSON_GetObjectItem(o, "device_class") == NULL);
        cJSON_Delete(o);
        bin.prop = 200;
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &bin, topic, sizeof(topic));
        CHECK(o && cJSON_GetObjectItem(o, "device_class") == NULL);
        cJSON_Delete(o);
    }

    /* HA units: illuminance only in "lx"; absolute humidity (g/m³) is not "humidity" */
    {
        zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
        zw_value_t lux = {.cc = CC_SENSOR_MULTILEVEL, .prop = 3, .scale = 1};
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &lux, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "illuminance");
        CHECK_STR(str(o, "unit_of_measurement"), "lx");
        cJSON_Delete(o);
        zw_value_t ah = {.cc = CC_SENSOR_MULTILEVEL, .prop = 5, .scale = 1};
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &ah, topic, sizeof(topic));
        CHECK(o && cJSON_GetObjectItem(o, "device_class") == NULL);
        CHECK_STR(str(o, "unit_of_measurement"), "g/m³");
        cJSON_Delete(o);
        ah.scale = 0;
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &ah, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "humidity");
        cJSON_Delete(o);
        zw_value_t kpa = {.cc = CC_SENSOR_MULTILEVEL, .prop = 9, .scale = 0};
        o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &kpa, topic, sizeof(topic));
        CHECK_STR(str(o, "device_class"), "pressure");
        cJSON_Delete(o);
    }

    /* device signature: a rename changes it (configs announced again), a status change doesn't */
    {
        zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
        uint32_t sig = zw_mqtt_device_signature(n3);
        CHECK(sig != 0);
        zw_node_status_t st = n3->status;
        n3->status = ZW_STATUS_DEAD;
        CHECK_EQ(zw_mqtt_device_signature(n3), sig);
        n3->status = st;
        zw_ctrl_set_name(&h->ctrl, 3, "Front door", "Hall");
        uint32_t renamed = zw_mqtt_device_signature(n3);
        CHECK(renamed != sig);
        zw_ctrl_set_name(&h->ctrl, 3, NULL, "Porch");
        CHECK(zw_mqtt_device_signature(n3) != renamed);
        uint16_t pid = n3->info.product_id;
        uint32_t before = zw_mqtt_device_signature(n3);
        n3->info.product_id ^= 1; /* manufacturer details arrive later in the interview */
        CHECK(zw_mqtt_device_signature(n3) != before);
        n3->info.product_id = pid;
    }

    /* removal: the topic helper matches every discovery topic, and skips unexposed values */
    for (int i = 0; i < h->ctrl.node_count; i++) {
        const zw_node_t *nn = h->ctrl.nodes[i];
        for (int k = 0; k < nn->value_count; k++) {
            char t1[128] = "", t2[128] = "";
            cJSON *d = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", nn, &nn->values[k], t1, sizeof(t1));
            bool has = zw_mqtt_discovery_topic(&h->ctrl, "homeassistant", nn, &nn->values[k], t2, sizeof(t2));
            CHECK_EQ(d != NULL, has);
            if (d && has) CHECK_STR(t1, t2);
            cJSON_Delete(d);
        }
    }

    const zw_value_t *t = zw_node_value(zw_ctrl_node(&h->ctrl, 3), 0, CC_SENSOR_MULTILEVEL, 1, 0);
    char payload[24];
    zw_mqtt_state_payload(t, payload, sizeof(payload));
    CHECK_STR(payload, "21.5");
    zw_mqtt_state_topic("zwave", 3, t, topic, sizeof(topic));
    CHECK_STR(topic, "zwave/node3/0_49_1_0");
    CHECK(zw_mqtt_value_retained(t));

    /* Central Scene: HA event entity, not retained */
    const uint8_t scene[] = {CC_CENTRAL_SCENE, CENTRAL_SCENE_NOTIFICATION, 1, 0x02, 3}; /* scene 3 held */
    sim_send_report(&h->sim, sim_node(&h->sim, 4), 0, scene, sizeof(scene));
    h_run(h, 200);
    o = disc(h, 4, 0, CC_CENTRAL_SCENE, 3, 0, topic);
    CHECK(o && strstr(topic, "/event/"));
    if (o) {
        CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(o, "event_types")), 7);
        CHECK(strstr(str(o, "value_template"), "'held'") != NULL);
        CHECK_STR(str(o, "device_class"), "button");
    }
    cJSON_Delete(o);
    const zw_value_t *sc = zw_node_value(zw_ctrl_node(&h->ctrl, 4), 0, CC_CENTRAL_SCENE, 3, 0);
    CHECK(sc && sc->value == 2 && !zw_mqtt_value_retained(sc));
    h_deinit(h);
}

static zw_status_t set(harness_t *h, const char *topic, const char *payload)
{
    return zw_mqtt_handle_set(&h->ctrl, "zwave", topic, payload, strlen(payload));
}

TEST(mqtt_set_commands)
{
    h_init(&H);
    harness_t *h = &H;
    sim_node_t *sw = sim_add_switch(&h->sim, 2);
    sim_node_t *dim = sim_add_dimmer(&h->sim, 4);
    sim_node_t *th = sim_add_thermostat(&h->sim, 7);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    CHECK_EQ(set(h, "zwave/node2/0_37_0_0/set", "ON"), ZW_OK);
    CHECK_EQ(set(h, "zwave/node4/0_38_0_0/set", "40\n"), ZW_OK);
    CHECK_EQ(set(h, "zwave/node7/0_67_1_0/set", "70.5"), ZW_OK);
    CHECK_EQ(set(h, "zwave/node7/0_64_0_0/set", "cool"), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(sw->sw, 0xFF);
    CHECK_EQ(dim->level, 40);
    CHECK_EQ(th->setpoint_x10[1], 705);
    CHECK_EQ(th->tmode, 2);
    /* the climate entity's mode_command_template sends the mode number */
    CHECK_EQ(set(h, "zwave/node7/0_64_0_0/set", "1"), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(th->tmode, 1);
    /* its target means the heating setpoint in heat mode; low / high are heating / cooling */
    CHECK_EQ(set(h, "zwave/node7/climate0/target/set", "69"), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(th->setpoint_x10[1], 690);
    CHECK_EQ(set(h, "zwave/node7/climate0/low/set", "66.5"), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(th->setpoint_x10[1], 665);
    CHECK_EQ(set(h, "zwave/node7/climate0/middle/set", "66"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node7/climate0/target/set", "warm"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node4/0_38_0_0/set", "OFF"), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(dim->level, 0);
    CHECK_EQ(set(h, "other/node2/0_37_0_0/set", "ON"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node2/0_37_0_0", "ON"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node2/0_37_0_0/set", "maybe"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node7/0_64_0_0/set", "party"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/node99/0_37_0_0/set", "ON"), ZW_ERR_INVALID);
    h_deinit(h);
}

TEST(mqtt_gateway_device)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    char topic[128], hid[32];
    snprintf(hid, sizeof(hid), "espdomo_%08lx", (unsigned long)h->ctrl.info.home_id);
    int buttons = 0, sensors = 0, events = 0;
    for (int i = 0; i < ZW_MQTT_GATEWAY_ENTITIES; i++) {
        cJSON *o = zw_mqtt_gateway_discovery(&h->ctrl, "zwave", "homeassistant", i, "0.3.0", topic, sizeof(topic));
        CHECK(o != NULL);
        if (!o) continue;
        CHECK(strstr(topic, hid) && strstr(topic, "/gw_"));
        cJSON *dev = cJSON_GetObjectItem(o, "device");
        CHECK(!strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(dev, "identifiers"), 0)->valuestring, hid));
        CHECK(!strcmp(str(o, "availability_topic"), "zwave/status"));
        if (!strncmp(topic, "homeassistant/event/", 20)) {
            events++;
            CHECK(!strcmp(str(o, "state_topic"), "zwave/notify"));
            CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(o, "event_types")), 5);
        } else if (!strncmp(topic, "homeassistant/button/", 21)) {
            buttons++;
            CHECK(!strncmp(str(o, "command_topic"), "zwave/gateway/", 14));
        } else {
            sensors++;
            CHECK(!strcmp(str(o, "state_topic"), "zwave/gateway/state"));
            CHECK(!strncmp(str(o, "value_template"), "{{ value_json.", 14));
        }
        cJSON_Delete(o);
    }
    CHECK_EQ(buttons, 5);
    CHECK_EQ(sensors, 5);
    CHECK_EQ(events, 1);
    CHECK(zw_mqtt_gateway_discovery(&h->ctrl, "zwave", "homeassistant", ZW_MQTT_GATEWAY_ENTITIES, NULL, topic,
                                    sizeof(topic)) == NULL);
    /* nodes hang off the gateway device */
    cJSON *o = disc(h, 2, 0, CC_SWITCH_BINARY, 0, 0, topic);
    CHECK(o && !strcmp(str(cJSON_GetObjectItem(o, "device"), "via_device"), hid));
    cJSON_Delete(o);

    cJSON *st = zw_mqtt_gateway_state(&h->ctrl);
    CHECK_EQ(cJSON_GetObjectItem(st, "nodes")->valueint, 1);
    CHECK(!strcmp(str(st, "inclusion"), "idle"));
    cJSON_Delete(st);

    /* buttons */
    CHECK_EQ(set(h, "zwave/gateway/include/set", "1"), ZW_OK);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_INCLUDING);
    st = zw_mqtt_gateway_state(&h->ctrl);
    CHECK(strcmp(str(st, "inclusion"), "idle") != 0);
    cJSON_Delete(st);
    CHECK_EQ(set(h, "zwave/gateway/stop/set", "1"), ZW_OK);
    h_run(h, 2000);
    CHECK_EQ(h->ctrl.incl_state, ZW_INCL_IDLE);
    CHECK_EQ(set(h, "zwave/gateway/backup/set", "PRESS"), ZW_OK);
    h_run(h, 3000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    CHECK_EQ(set(h, "zwave/gateway/heal/set", "1"), ZW_OK);
    h_run(h, 20000);
    CHECK_EQ(set(h, "zwave/gateway/reboot/set", "1"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/gateway/include", "1"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/gateway/include/set/x", "1"), ZW_ERR_INVALID);
    CHECK_EQ(set(h, "zwave/gateway/averyveryverylongcommand/set", "1"), ZW_ERR_INVALID);
    h_deinit(h);
}

static int extra_count(harness_t *h, const zw_node_t *n, const char *want_key, cJSON **out)
{
    int count = 0;
    for (int i = 0; i < ZW_MQTT_NODE_EXTRAS; i++) {
        char topic[128];
        cJSON *o = zw_mqtt_node_extra(&h->ctrl, "zwave", "homeassistant", n, i, topic, sizeof(topic));
        if (!o) continue;
        count++;
        if (want_key && out && strstr(topic, want_key)) {
            *out = o;
            continue;
        }
        cJSON_Delete(o);
    }
    return count;
}

TEST(mqtt_entity_mapping)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    sim_add_dimmer(&h->sim, 4);
    sim_node_t *bulb = sim_add_bulb(&h->sim, 8);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);
    char topic[128];
    zw_node_t *dim = zw_ctrl_node(&h->ctrl, 4);
    CHECK(dim != NULL);
    if (!dim) {
        h_deinit(h);
        return;
    }
    uint8_t g = dim->info.generic, s = dim->info.specific;

    /* Multilevel Switch: light, or cover / fan from the device class */
    cJSON *o = disc(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, topic);
    CHECK(o && strstr(topic, "/light/"));
    cJSON_Delete(o);
    dim->info.generic = 0x11;
    dim->info.specific = 0x06; /* motor control class B */
    o = disc(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, topic);
    CHECK(o && strstr(topic, "/cover/"));
    if (o) {
        CHECK_STR(str(o, "position_topic"), "zwave/node4/0_38_0_0");
        CHECK_STR(str(o, "set_position_topic"), "zwave/node4/0_38_0_0/set");
        CHECK_EQ(cJSON_GetObjectItem(o, "position_open")->valueint, 99);
        CHECK(cJSON_IsNull(cJSON_GetObjectItem(o, "payload_stop")));
        CHECK(cJSON_GetObjectItem(o, "state_topic") == NULL);
    }
    cJSON_Delete(o);
    dim->info.specific = 0x08; /* fan switch */
    o = disc(h, 4, 0, CC_SWITCH_MULTILEVEL, 0, 0, topic);
    CHECK(o && strstr(topic, "/fan/"));
    if (o) CHECK_EQ(cJSON_GetObjectItem(o, "speed_range_max")->valueint, 99);
    cJSON_Delete(o);
    /* the removal helper agrees with whichever component was chosen */
    char t2[128];
    const zw_value_t *ml = zw_node_value(dim, 0, CC_SWITCH_MULTILEVEL, 0, 0);
    CHECK(ml && zw_mqtt_discovery_topic(&h->ctrl, "homeassistant", dim, ml, t2, sizeof(t2)) && strstr(t2, "/fan/"));

    /* Basic: a binary sensor only for a sensor class with no Notification / Binary Sensor */
    zw_value_t basic = {.cc = CC_BASIC, .value = 99};
    o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", dim, &basic, topic, sizeof(topic));
    CHECK(o == NULL); /* a multilevel switch: Basic is just its level */
    dim->info.generic = 0x20; /* binary sensor class */
    o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", dim, &basic, topic, sizeof(topic));
    CHECK(o && strstr(topic, "/binary_sensor/") && strstr(topic, "0_32_0_0"));
    if (o) CHECK(strstr(str(o, "value_template"), "> 0") != NULL);
    cJSON_Delete(o);
    zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
    o = zw_mqtt_discovery(&h->ctrl, "zwave", "homeassistant", n3, &basic, topic, sizeof(topic));
    CHECK(o == NULL); /* the sensor reports through Notification: Basic would duplicate it */
    dim->info.generic = g;
    dim->info.specific = s;

    /* Scene Activation: an event with the scene number */
    const uint8_t sa[] = {CC_SCENE_ACTIVATION, SCENE_ACTIVATION_SET, 5, 0};
    sim_send_report(&h->sim, sim_node(&h->sim, 4), 0, sa, sizeof(sa));
    h_run(h, 200);
    o = disc(h, 4, 0, CC_SCENE_ACTIVATION, 0, 0, topic);
    CHECK(o && strstr(topic, "/event/"));
    if (o) CHECK(strstr(str(o, "value_template"), "\"scene\":{{ value | int }}") != NULL);
    cJSON_Delete(o);

    /* per-node extras: status + rssi + refresh everywhere, identify with Indicator, battery low
     * with Battery */
    CHECK_EQ(extra_count(h, zw_ctrl_node(&h->ctrl, 2), NULL, NULL), 3);
    cJSON *bl = NULL;
    CHECK_EQ(extra_count(h, n3, "x_battery_low", &bl), 4);
    CHECK(bl != NULL);
    if (bl) {
        CHECK_STR(str(bl, "state_topic"), "zwave/node3/0_128_0_0");
        CHECK_STR(str(bl, "device_class"), "battery");
        CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(bl, "availability")), 1); /* shown while asleep/dead */
    }
    cJSON_Delete(bl);
    cJSON *idf = NULL;
    CHECK_EQ(extra_count(h, zw_ctrl_node(&h->ctrl, 8), "x_identify", &idf), 4);
    CHECK(idf != NULL);
    if (idf) {
        CHECK_STR(str(idf, "command_topic"), "zwave/node8/identify/set");
        CHECK_STR(str(idf, "device_class"), "identify");
    }
    cJSON_Delete(idf);
    cJSON *st = NULL;
    extra_count(h, n3, "x_status", &st);
    CHECK(st != NULL);
    if (st) {
        CHECK_STR(str(st, "state_topic"), "zwave/node3/diag");
        CHECK_STR(str(st, "entity_category"), "diagnostic");
        CHECK_STR(str(cJSON_GetObjectItem(st, "device"), "via_device"), "espdomo_1a2b3c4d");
    }
    cJSON_Delete(st);

    /* diag payload */
    cJSON *d = zw_mqtt_node_diag(n3);
    CHECK(cJSON_IsString(cJSON_GetObjectItem(d, "status")));
    cJSON_Delete(d);
    zw_mqtt_node_diag_topic("zwave", 3, topic, sizeof(topic));
    CHECK_STR(topic, "zwave/node3/diag");

    /* node buttons over MQTT */
    bulb->last_cmd[0] = 0;
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node8/identify/set", "1", 1), ZW_OK);
    h_run(h, 1000);
    CHECK_EQ(bulb->last_cmd[0], CC_INDICATOR);
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node2/refresh/set", "1", 1), ZW_OK);
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node2/identify/set", "1", 1), ZW_ERR_INVALID);
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node99/refresh/set", "1", 1), ZW_ERR_INVALID);
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node2/explode/set", "1", 1), ZW_ERR_INVALID);
    CHECK_EQ(zw_mqtt_handle_set(&h->ctrl, "zwave", "zwave/node2/refresh/sets", "1", 1), ZW_ERR_INVALID);
    h_deinit(h);
}
