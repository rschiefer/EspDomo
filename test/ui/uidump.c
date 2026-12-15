/* Dumps real API responses (from the simulated stick + devices) as one JSON object
 * {path: response}, used by run_ui.py to drive the web UI in a JS engine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "harness.h"
#include "zw_api.h"
#include "zw_entity.h"
#include "hub_registry.h"
#include "hub_auto.h"
#include "cam_model.h"
#include "meshlight_model.h"
#include "hub_group.h"
#include "hub_helper.h"
#include "hub_scene.h"
#include "hub_alarm.h"

static harness_t H;
static zw_event_log_t LOG;
static zw_hub_feed_t FEED;
static hub_registry_t REG;
static hub_auto_t AUTOS;
static void (*prev)(void *, const zw_event_t *);
static void log_event(void *ctx, const zw_event_t *ev)
{
    zw_event_log_push(&LOG, ev, zw_ctrl_uptime_s((zw_ctrl_t *)&H.ctrl));
    zw_hub_feed_on_event(&H.ctrl, &FEED, ev);
    prev(ctx, ev);
}
static void sys_status(void *ctx, cJSON *o)
{
    cJSON *s = o; /* the API passes the "system" object */
    cJSON_AddStringToObject(s, "firmware", "0.3.0");
    cJSON_AddNumberToObject(s, "uptime_s", 3725);
    cJSON_AddNumberToObject(s, "heap_internal", 198000);
    cJSON *w = cJSON_AddObjectToObject(s, "wifi");
    cJSON_AddBoolToObject(w, "connected", true);
    cJSON_AddStringToObject(w, "ssid", "Home");
    cJSON_AddStringToObject(w, "ip", "192.168.1.50");
    cJSON_AddNumberToObject(w, "rssi", -55);
    cJSON *m = cJSON_AddObjectToObject(s, "mqtt");
    cJSON_AddBoolToObject(m, "configured", false);
    cJSON_AddBoolToObject(m, "connected", false);
    cJSON_AddStringToObject(m, "uri", "");
    cJSON_AddStringToObject(m, "user", "");
    cJSON_AddStringToObject(m, "prefix", "zwave");
    cJSON_AddBoolToObject(m, "discovery", true);
    cJSON *t = cJSON_AddObjectToObject(s, "time");
    cJSON_AddStringToObject(t, "tz", "UTC0");
    cJSON_AddBoolToObject(t, "synced", true);
    cJSON_AddStringToObject(t, "local", "2026-12-12 07:30");
}
static cam_list_t CAMS;
static const hub_provider_t CAM_PROV = {.prefix = "cam_", .device_count = cam_device_count, .device = cam_device,
                                        .state = cam_state, .service = cam_service, .ctx = &CAMS};
static hub_group_t GROUPS;
static bool g_state(void *ctx, const char *id, char *st, size_t len, cJSON *a) { return zw_entity_state(&H.ctrl, id, st, len, a); }
static ml_list_t MESH;
static const hub_provider_t MESH_PROV = {.prefix = "mesh_", .device_count = ml_device_count, .device = ml_device,
                                         .state = ml_state, .service = ml_service, .ctx = &MESH};
static hub_helper_t HELPERS;
static hub_scene_t SCENES;
static hub_alarm_t ALARM;
static const hub_provider_t *PROVS[6] = {&CAM_PROV, &MESH_PROV, NULL, NULL, NULL, NULL};
static zw_api_t API = {.events = &LOG, .hub = &FEED, .registry = &REG, .autos = &AUTOS, .sys_status = sys_status,
                       .groups = &GROUPS, .helpers = &HELPERS, .scenes = &SCENES, .alarm = &ALARM, .providers = PROVS, .provider_count = 6};

static void add(cJSON *all, const char *path)
{
    char *out = NULL;
    int st = zw_api_handle(&H.ctrl, &API, "GET", path, NULL, &out);
    cJSON *j = cJSON_Parse(out);
    if (!j || st != 200) { fprintf(stderr, "%s -> %d\n", path, st); exit(1); }
    cJSON_AddItemToObject(all, path, j);
    free(out);
}

int main(void)
{
    h_init(&H);
    zw_event_log_init(&LOG);
    zw_hub_feed_init(&FEED);
    hub_registry_init(&REG, NULL, NULL);
    hub_auto_init(&AUTOS, NULL);
    hub_group_hooks_t gh = {.state = g_state};
    hub_group_init(&GROUPS, &gh);
    PROVS[2] = &GROUPS.provider;
    hub_helper_init(&HELPERS, NULL);
    hub_helper_tick(&HELPERS, 1797100000);
    PROVS[3] = &HELPERS.provider;
    hub_scene_init(&SCENES, NULL);
    PROVS[4] = &SCENES.provider;
    hub_alarm_init(&ALARM, NULL);
    PROVS[5] = &ALARM.provider;
    prev = H.ctrl.hooks.event;
    H.ctrl.hooks.event = log_event;
    sim_add_switch(&H.sim, 2);
    sim_add_sensor(&H.sim, 3);
    sim_add_dimmer(&H.sim, 4);
    sim_add_power_strip(&H.sim, 5);
    sim_add_thermostat(&H.sim, 7);
    sim_add_bulb(&H.sim, 8);
    sim_node_t *siren = sim_add_switch(&H.sim, 9); /* Aeotec Siren Gen5: sound and volume */
    siren->generic = 0x10;
    siren->specific = 0x05;
    siren->manuf = 0x0086; siren->ptype = 0x0104; siren->pid = 0x0050;
    siren->config[37] = 0x0203; siren->config_size[37] = 2;
    if (!h_start_ready(&H)) return 1;
    h_run(&H, 15000);
    sim_wake_up(&H.sim, sim_node(&H.sim, 3));
    h_run(&H, 15000);
    zw_ctrl_set_name(&H.ctrl, 2, "Lamp", "Living room");
    char *rout = NULL;
    zw_api_handle(&H.ctrl, &API, "POST", "/api/rules",
                  "{\"trigger\":{\"node\":2,\"cc\":37,\"op\":\"eq\",\"value\":1},"
                  "\"action\":{\"node\":4,\"cc\":38,\"value\":50},"
                  "\"only_between\":[\"20:00\",\"06:00\"]}", &rout);
    free(rout);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/rules",
                  "{\"name\":\"Morning\",\"trigger\":{\"op\":\"time\",\"at\":\"07:30\",\"days\":[1,2,3,4,5]},"
                  "\"actions\":[{\"node\":4,\"cc\":38,\"value\":30},{\"node\":2,\"cc\":37,\"value\":1}]}", &rout);
    free(rout);
    zw_ctrl_assoc_refresh(&H.ctrl, 5);
    zw_ctrl_assoc_change(&H.ctrl, 5, 3, 4, 0, false, true);
    h_run(&H, 3000);
    /* hub settings: a room for the sensor, a renamed + hidden dimmer entity */
    char path[128], body[512];
    snprintf(path, sizeof(path), "/api/hub/devices/zwave_%08lx_3", (unsigned long)H.ctrl.info.home_id);
    zw_api_handle(&H.ctrl, &API, "POST", path, "{\"area\":\"Hall\"}", &rout);
    free(rout);
    snprintf(path, sizeof(path), "/api/hub/entities/zwave_%08lx_4_0_38_0_0", (unsigned long)H.ctrl.info.home_id);
    snprintf(body, sizeof(body), "{\"name\":\"Desk lamp\",\"hidden\":true}");
    zw_api_handle(&H.ctrl, &API, "POST", path, body, &rout);
    free(rout);
    snprintf(body, sizeof(body), "{\"name\":\"Lamp follows\",\"triggers\":[{\"type\":\"state\",\"entity_id\":"
             "\"zwave_%08lx_2_0_37_0_0\",\"to\":\"on\"}],\"actions\":[{\"delay_s\":5}]}", (unsigned long)H.ctrl.info.home_id);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/automations", body, &rout);
    free(rout);
    /* a group of the switch and the dimmer */
    snprintf(body, sizeof(body), "{\"name\":\"Downstairs\",\"type\":\"switch\",\"members\":[\"zwave_%08lx_2_0_37_0_0\","
             "\"zwave_%08lx_4_0_38_0_0\"]}", (unsigned long)H.ctrl.info.home_id, (unsigned long)H.ctrl.info.home_id);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/groups", body, &rout);
    free(rout);
    /* cameras: one online in the Hall, one offline */
    cam_list_init(&CAMS);
    cJSON *cb = cJSON_Parse("{\"name\":\"Porch cam\",\"host\":\"192.168.1.60\",\"user\":\"admin\",\"pass\":\"pw\"}");
    cam_put(&CAMS, cb, NULL, 0);
    cJSON_Delete(cb);
    cb = cJSON_Parse("{\"name\":\"Garage cam\",\"host\":\"192.168.1.61\"}");
    cam_put(&CAMS, cb, NULL, 0);
    cJSON_Delete(cb);
    cam_set_info(&CAMS.cams[0], "model_number=RC8110\n");
    cam_set_result(&CAMS.cams[0], true, NULL, 1797100000);
    cam_set_result(&CAMS.cams[1], false, "no answer from the camera", 0);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/devices/cam_1", "{\"area\":\"Hall\"}", &rout);
    free(rout);
    /* a Bluetooth Mesh colour bulb, on, red */
    ml_list_init(&MESH);
    const uint8_t uuid[16] = {1};
    ml_bulb_t *mb = ml_add(&MESH, uuid, 5, 1, "Colour bulb");
    mb->feat = ML_FEAT_ONOFF | ML_FEAT_LIGHTNESS | ML_FEAT_HSL | ML_FEAT_CTL;
    mb->configured = true;
    mb->cid = 0x08B4;
    mb->mode = 'h';
    ml_got_hsl(mb, 65535, 0, 65535);
    /* helpers: a toggle, the house mode, a running timer */
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/helpers", "{\"name\":\"Guest mode\",\"type\":\"input_boolean\"}", &rout);
    free(rout);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/helpers",
                  "{\"name\":\"House mode\",\"type\":\"input_select\",\"options\":[\"Home\",\"Away\",\"Night\",\"Vacation\"]}", &rout);
    free(rout);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/helpers", "{\"name\":\"Porch timer\",\"type\":\"timer\",\"duration_s\":300}", &rout);
    free(rout);
    HELPERS.provider.service(&HELPERS, "helper_h3_state", "timer.start", NULL);
    snprintf(body, sizeof(body), "{\"name\":\"Movie night\",\"entities\":[{\"entity_id\":\"zwave_%08lx_4_0_38_0_0\","
             "\"domain\":\"light\",\"state\":\"on\",\"brightness\":51},{\"entity_id\":\"helper_h2_state\","
             "\"domain\":\"input_select\",\"state\":\"Night\"}]}", (unsigned long)H.ctrl.info.home_id);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/scenes", body, &rout);
    free(rout);
    zw_api_handle(&H.ctrl, &API, "POST", "/api/hub/alarm",
                  "{\"enabled\":true,\"name\":\"House alarm\",\"pin\":\"1234\",\"sensors\":{\"armed_away\":[\"door_x\"]}}", &rout);
    free(rout);
    cJSON *all = cJSON_CreateObject();
    add(all, "/api/hub/alarm");
    add(all, "/api/hub/scenes");
    add(all, "/api/hub/helpers");
    add(all, "/api/hub/automations");
    add(all, "/api/hub/groups");
    add(all, "/api/hub/devices");
    add(all, "/api/hub/areas");
    add(all, "/api/hub/changes?since=0");
    cJSON *cams = cJSON_CreateObject();
    cJSON_AddItemToObject(cams, "cameras", cam_list_json(&CAMS, false));
    cJSON_AddItemToObject(all, "/api/cams", cams);
    /* Security 2 for the pages: keys, the lamp shown as securely included, a SmartStart entry */
    h_s2_keys(&H);
    zw_node_t *lamp = zw_ctrl_node(&H.ctrl, 2);
    lamp->info.s2_granted = S2_CLASS_AUTH | S2_CLASS_UNAUTH;
    lamp->info.sec_flags = ZW_SEC_KNOWN | ZW_SEC_DSK | ZW_SEC_LIST;
    for (int i = 0; i < 16; i++) lamp->info.dsk[i] = (uint8_t)(0x31 * i + 7);
    lamp->info.sec_ccs[0] = 0x25;
    lamp->info.sec_cc_count = 1;
    zw_prov_t pe;
    memset(&pe, 0, sizeof(pe));
    for (int i = 0; i < 16; i++) pe.dsk[i] = (uint8_t)(0x11 * i + 3);
    pe.classes = S2_CLASS_AUTH;
    pe.protocol = 1;
    pe.active = 1;
    snprintf(pe.name, sizeof(pe.name), "Garage sensor");
    zw_ctrl_prov_add(&H.ctrl, &pe);
    add(all, "/api/smartstart");
    add(all, "/api/rules");
    add(all, "/api/status");
    add(all, "/api/nodes");
    add(all, "/api/events?since=0");
    for (int i = 0; i < H.ctrl.node_count; i++) {
        char p[32];
        snprintf(p, sizeof(p), "/api/nodes/%u", H.ctrl.nodes[i]->info.id);
        add(all, p);
        snprintf(p, sizeof(p), "/api/nodes/%u/associations", H.ctrl.nodes[i]->info.id);
        add(all, p);
    }
    char *s = cJSON_Print(all);
    puts(s);
    free(s);
    cJSON_Delete(all);
    h_deinit(&H);
    return 0;
}
