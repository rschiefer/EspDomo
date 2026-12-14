/* Bluetooth Mesh lights (meshlight_model.h). The "mesh" task brings Bluetooth and the mesh
 * stack up (the hub is the provisioner), sets up each newly joined bulb (composition data,
 * application key, key bindings), sends what was asked for and reads every bulb now and then.
 * One message is in flight at a time; the mesh stack's callbacks hand replies back to it. */
#include "mesh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "meshlight_model.h"
#include "storage.h"
#include "zw_driver.h"

#include <time.h>

#include "esp_ble_mesh_ble_api.h"
#include "esp_ble_mesh_common_api.h"
#include "esp_ble_mesh_config_model_api.h"
#include "esp_ble_mesh_defs.h"
#include "esp_ble_mesh_generic_model_api.h"
#include "esp_ble_mesh_lighting_model_api.h"
#include "esp_ble_mesh_networking_api.h"
#include "esp_ble_mesh_provisioning_api.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "mesh";

#define OWN_ADDR      0x0001
#define FIRST_NODE    0x0005
#define NET_IDX       0x0000
#define APP_IDX       0x0000
#define SEND_TTL      7
#define OP_WAIT_MS    12000   /* the stack gives up on a reply after a few seconds and says so */
#define POLL_MS       30000
#define FOUND_MAX     8
#define FOUND_KEEP_MS 60000
#define ADD_WAIT_MS   60000

static EXT_RAM_BSS_ATTR ml_list_t s_list;
static SemaphoreHandle_t s_lock, s_bt, s_sync, s_enabled;
static TaskHandle_t s_task;
static volatile bool s_up, s_want_up;
static char s_error[96];
static uint8_t s_tid;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }
static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

static bool s_save_soon; /* the list changed on the stack's task; mesh_task saves it */

static void save(void)
{
    cJSON *a = ml_list_json(&s_list, true);
    char *s = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (s) storage_save_mesh(s);
    cJSON_free(s);
}

static void hex(const uint8_t *d, int n, char *out)
{
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

/* ---- what the task is doing ---- */

/* unprovisioned bulbs heard lately */
EXT_RAM_BSS_ATTR static struct {
    uint8_t uuid[16];
    esp_ble_mesh_bd_addr_t addr[2]; /* heard as PB-ADV [0], PB-GATT [1] */
    esp_ble_mesh_addr_type_t addr_type[2];
    uint16_t oob;
    uint8_t bearers;                /* ESP_BLE_MESH_PROV_ADV | _GATT seen */
    int8_t rssi;
    int64_t seen;
} s_found[FOUND_MAX];

/* the bulb being added */
static struct {
    bool active;
    uint8_t uuid[16];
    char name[HUB_NAME_LEN];
    char step[48];
    char error[96];
    char id[16];
    int64_t started;
} s_add;

/* the message in flight */
typedef enum { OP_COMP, OP_APPKEY, OP_BIND, OP_RESET, OP_SET, OP_GET } op_kind_t;
static struct {
    bool active, done, timeout;
    op_kind_t kind;
    uint32_t opcode;
    uint16_t addr;
    int64_t deadline;
    char id[16];
    ml_comp_t comp;
    bool have_comp;
} s_op;

/* setting up a newly joined bulb, one at a time */
static struct {
    char id[16];
    int step; /* 0 composition, 1 key, 2 bindings */
    int bind_i;
    int tries;
    ml_comp_t comp;
    int64_t retry_at;
} s_cfg;

/* reading each bulb */
EXT_RAM_BSS_ATTR static struct {
    char id[16];
    int64_t next;
    int step;
} s_poll[ML_MAX];

/* bulbs removed: told to forget the mesh, then dropped from the stack's list */
static uint16_t s_resets[ML_MAX];
static int s_nresets;

/* ---- Bluetooth sharing with the scan ---- */

void mesh_bt_lock(void)
{
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    if (!s_bt) {
        taskENTER_CRITICAL(&mux);
        if (!s_bt) s_bt = xSemaphoreCreateMutex();
        taskEXIT_CRITICAL(&mux);
    }
    xSemaphoreTake(s_bt, portMAX_DELAY);
}
void mesh_bt_unlock(void) { xSemaphoreGive(s_bt); }
bool mesh_running(void) { return s_up; }

static mesh_adv_cb_t s_adv_cb;
static void *s_adv_ctx;

bool mesh_ble_scan(mesh_adv_cb_t cb, void *ctx, int ms)
{
    if (!s_up) return false;
    s_adv_ctx = ctx;
    s_adv_cb = cb;
    esp_ble_mesh_ble_scan_param_t p = {.duration = 0};
    esp_err_t e = esp_ble_mesh_start_ble_scanning(&p);
    if (e == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(ms));
        esp_ble_mesh_stop_ble_scanning();
    }
    s_adv_cb = NULL;
    return e == ESP_OK;
}

static void ble_cb(esp_ble_mesh_ble_cb_event_t ev, esp_ble_mesh_ble_cb_param_t *p)
{
    mesh_adv_cb_t cb = s_adv_cb;
    if (ev != ESP_BLE_MESH_SCAN_BLE_ADVERTISING_PKT_EVT || !cb) return;
    const esp_ble_mesh_ble_adv_rpt_t *r = &p->scan_ble_adv_pkt;
    uint8_t a[6];
    for (int i = 0; i < 6; i++) a[i] = r->addr[5 - i];
    cb(a, r->addr_type != 0, r->adv_type == 0 || r->adv_type == 1, r->rssi, r->data, r->length, s_adv_ctx);
}

/* ---- the stack's callbacks (on its own task) ---- */

static void finish_op(uint16_t addr, uint32_t opcode, bool timeout)
{
    if (s_op.active && !s_op.done && s_op.addr == addr && s_op.opcode == opcode) {
        s_op.done = true;
        s_op.timeout = timeout;
        kick();
    }
}

static void prov_cb(esp_ble_mesh_prov_cb_event_t ev, esp_ble_mesh_prov_cb_param_t *p)
{
    switch (ev) {
    case ESP_BLE_MESH_PROXY_CLIENT_RECV_ADV_PKT_EVT: {
        /* a bulb of ours saying "I'm here" (proxy advert with our network's id): its signal,
         * heard without asking it anything. At most one per bulb every few seconds (the
         * controller drops repeats). */
        const struct ble_mesh_proxy_client_recv_adv_pkt_param *a = &p->proxy_client_recv_adv_pkt;
        bool learnt;
        lock();
        ml_bulb_t *b = ml_heard_adv(&s_list, a->addr, a->rssi, (int64_t)time(NULL), &learnt);
        if (b && learnt) {
            ESP_LOGI(TAG, "%s: learnt its Bluetooth address from its adverts", b->id);
            s_save_soon = true; /* saved on the mesh task, not on the stack's */
        }
        unlock();
        break;
    }
    case ESP_BLE_MESH_PROVISIONER_PROV_ENABLE_COMP_EVT:
        if (p->provisioner_prov_enable_comp.err_code) ESP_LOGW(TAG, "provisioning enable: %d", p->provisioner_prov_enable_comp.err_code);
        if (s_enabled) xSemaphoreGive(s_enabled);
        break;
    case ESP_BLE_MESH_PROVISIONER_RECV_UNPROV_ADV_PKT_EVT: {
        const struct ble_mesh_provisioner_recv_unprov_adv_pkt_param *u = &p->provisioner_recv_unprov_adv_pkt;
        lock();
        int slot = -1, oldest = 0;
        for (int i = 0; i < FOUND_MAX; i++) {
            if (!memcmp(s_found[i].uuid, u->dev_uuid, 16)) { slot = i; break; }
            if (s_found[i].seen < s_found[oldest].seen) oldest = i;
        }
        if (slot < 0) {
            slot = oldest;
            memset(&s_found[slot], 0, sizeof(s_found[slot]));
        }
        int g = u->bearer == ESP_BLE_MESH_PROV_GATT;
        memcpy(s_found[slot].uuid, u->dev_uuid, 16);
        memcpy(s_found[slot].addr[g], u->addr, sizeof(s_found[slot].addr[g]));
        s_found[slot].addr_type[g] = u->addr_type;
        s_found[slot].oob = u->oob_info;
        s_found[slot].bearers |= u->bearer;
        s_found[slot].rssi = u->rssi;
        s_found[slot].seen = now_ms();
        unlock();
        break;
    }
    case ESP_BLE_MESH_PROVISIONER_PROV_LINK_OPEN_EVT:
        lock();
        if (s_add.active) snprintf(s_add.step, sizeof(s_add.step), "joining");
        unlock();
        break;
    case ESP_BLE_MESH_PROVISIONER_PROV_LINK_CLOSE_EVT:
        lock();
        if (s_add.active && !s_add.id[0]) {
            snprintf(s_add.error, sizeof(s_add.error), "the light did not join (reason %d)",
                     p->provisioner_prov_link_close.reason);
            s_add.active = false;
            esp_ble_mesh_device_delete_t del = {.flag = DEL_DEV_UUID_FLAG};
            memcpy(del.uuid, s_add.uuid, 16);
            unlock();
            esp_ble_mesh_provisioner_delete_dev(&del); /* no endless retries */
            break;
        }
        unlock();
        break;
    case ESP_BLE_MESH_PROVISIONER_PROV_COMPLETE_EVT: {
        const struct ble_mesh_provisioner_prov_comp_param *c = &p->provisioner_prov_complete;
        ESP_LOGI(TAG, "joined: address 0x%04x, %d element(s)", c->unicast_addr, c->element_num);
        char id[16] = "";
        lock();
        const char *name = s_add.active && !memcmp(s_add.uuid, c->device_uuid, 16) ? s_add.name : NULL;
        ml_bulb_t *b = ml_add(&s_list, c->device_uuid, c->unicast_addr, c->element_num, name);
        if (b) {
            snprintf(id, sizeof(id), "%s", b->id);
            save();
            if (name) {
                snprintf(s_add.id, sizeof(s_add.id), "%s", id);
                snprintf(s_add.step, sizeof(s_add.step), "setting up");
            }
        } else if (s_add.active) {
            snprintf(s_add.error, sizeof(s_add.error), "the list of lights is full");
            s_add.active = false;
        }
        unlock();
        if (id[0]) zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
        kick();
        break;
    }
    case ESP_BLE_MESH_PROVISIONER_ADD_UNPROV_DEV_COMP_EVT:
        if (p->provisioner_add_unprov_dev_comp.err_code) {
            lock();
            if (s_add.active) {
                snprintf(s_add.error, sizeof(s_add.error), "could not start joining (%d)", p->provisioner_add_unprov_dev_comp.err_code);
                s_add.active = false;
            }
            unlock();
        }
        break;
    case ESP_BLE_MESH_PROVISIONER_ADD_LOCAL_APP_KEY_COMP_EVT:
        if (!p->provisioner_add_app_key_comp.err_code) {
            uint16_t ids[] = {ESP_BLE_MESH_MODEL_ID_GEN_ONOFF_CLI, ESP_BLE_MESH_MODEL_ID_LIGHT_LIGHTNESS_CLI,
                              ESP_BLE_MESH_MODEL_ID_LIGHT_HSL_CLI, ESP_BLE_MESH_MODEL_ID_LIGHT_CTL_CLI};
            for (int i = 0; i < 4; i++)
                esp_ble_mesh_provisioner_bind_app_key_to_local_model(OWN_ADDR, APP_IDX, ids[i], ESP_BLE_MESH_CID_NVAL);
        } else {
            ESP_LOGE(TAG, "application key not made (%d)", p->provisioner_add_app_key_comp.err_code);
        }
        break;
    default:
        break;
    }
}

static void cfg_cb(esp_ble_mesh_cfg_client_cb_event_t ev, esp_ble_mesh_cfg_client_cb_param_t *p)
{
    uint32_t op = p->params->opcode;
    uint16_t addr = p->params->ctx.addr;
    if (ev == ESP_BLE_MESH_CFG_CLIENT_GET_STATE_EVT && op == ESP_BLE_MESH_MODEL_OP_COMPOSITION_DATA_GET && !p->error_code) {
        struct net_buf_simple *d = p->status_cb.comp_data_status.composition_data;
        lock();
        if (s_op.active && s_op.kind == OP_COMP && s_op.addr == addr)
            s_op.have_comp = d && ml_parse_comp(d->data, d->len, &s_op.comp);
        unlock();
    }
    if (ev == ESP_BLE_MESH_CFG_CLIENT_PUBLISH_EVT) return;
    lock();
    finish_op(addr, op, ev == ESP_BLE_MESH_CFG_CLIENT_TIMEOUT_EVT || p->error_code);
    unlock();
}

/* the signal of a message heard from a bulb (a reply or its own report) */
static void heard_rssi(uint16_t addr, int8_t rssi)
{
    if (!rssi) return;
    lock();
    ml_bulb_t *b = ml_by_addr(&s_list, addr);
    if (b) {
        b->rssi = rssi;
        b->rssi_at = (int64_t)time(NULL);
    }
    unlock();
}

static void got(uint16_t addr, bool (*apply)(ml_bulb_t *, void *), void *arg)
{
    char id[16] = "";
    lock();
    ml_bulb_t *b = ml_by_addr(&s_list, addr);
    if (b && apply(b, arg)) snprintf(id, sizeof(id), "%s", b->id);
    unlock();
    if (id[0]) zw_driver_provider_changed(id, ZW_PROVIDER_STATES);
}

static bool apply_onoff(ml_bulb_t *b, void *a) { return ml_got_onoff(b, ((esp_ble_mesh_gen_onoff_status_cb_t *)a)->present_onoff); }
static bool apply_lightness(ml_bulb_t *b, void *a)
{
    const esp_ble_mesh_light_lightness_status_cb_t *s = a;
    return ml_got_lightness(b, s->op_en ? s->target_lightness : s->present_lightness);
}
static bool apply_hsl(ml_bulb_t *b, void *a)
{
    const esp_ble_mesh_light_hsl_status_cb_t *s = a;
    return ml_got_hsl(b, s->hsl_lightness, s->hsl_hue, s->hsl_saturation);
}
static bool apply_ctl(ml_bulb_t *b, void *a)
{
    const esp_ble_mesh_light_ctl_status_cb_t *s = a;
    return ml_got_ctl(b, s->op_en ? s->target_ctl_lightness : s->present_ctl_lightness,
                      s->op_en ? s->target_ctl_temperature : s->present_ctl_temperature);
}

static void gen_cb(esp_ble_mesh_generic_client_cb_event_t ev, esp_ble_mesh_generic_client_cb_param_t *p)
{
    uint32_t op = p->params->opcode;
    uint16_t addr = p->params->ctx.addr;
    bool timeout = ev == ESP_BLE_MESH_GENERIC_CLIENT_TIMEOUT_EVT || p->error_code;
    if (!timeout) heard_rssi(addr, p->params->ctx.recv_rssi);
    if (!timeout && (op == ESP_BLE_MESH_MODEL_OP_GEN_ONOFF_GET || op == ESP_BLE_MESH_MODEL_OP_GEN_ONOFF_SET ||
                     op == ESP_BLE_MESH_MODEL_OP_GEN_ONOFF_STATUS))
        got(addr, apply_onoff, &p->status_cb.onoff_status);
    if (ev == ESP_BLE_MESH_GENERIC_CLIENT_PUBLISH_EVT) return;
    lock();
    finish_op(addr, op, timeout);
    unlock();
}

static void light_cb(esp_ble_mesh_light_client_cb_event_t ev, esp_ble_mesh_light_client_cb_param_t *p)
{
    uint32_t op = p->params->opcode;
    uint16_t addr = p->params->ctx.addr;
    bool timeout = ev == ESP_BLE_MESH_LIGHT_CLIENT_TIMEOUT_EVT || p->error_code;
    if (!timeout) heard_rssi(addr, p->params->ctx.recv_rssi);
    if (!timeout) {
        if (op == ESP_BLE_MESH_MODEL_OP_LIGHT_LIGHTNESS_GET || op == ESP_BLE_MESH_MODEL_OP_LIGHT_LIGHTNESS_SET ||
            op == ESP_BLE_MESH_MODEL_OP_LIGHT_LIGHTNESS_STATUS)
            got(addr, apply_lightness, &p->status_cb.lightness_status);
        else if (op == ESP_BLE_MESH_MODEL_OP_LIGHT_HSL_GET || op == ESP_BLE_MESH_MODEL_OP_LIGHT_HSL_SET ||
                 op == ESP_BLE_MESH_MODEL_OP_LIGHT_HSL_STATUS)
            got(addr, apply_hsl, &p->status_cb.hsl_status);
        else if (op == ESP_BLE_MESH_MODEL_OP_LIGHT_CTL_GET || op == ESP_BLE_MESH_MODEL_OP_LIGHT_CTL_SET ||
                 op == ESP_BLE_MESH_MODEL_OP_LIGHT_CTL_STATUS)
            got(addr, apply_ctl, &p->status_cb.ctl_status);
    }
    if (ev == ESP_BLE_MESH_LIGHT_CLIENT_PUBLISH_EVT) return;
    lock();
    finish_op(addr, op, timeout);
    unlock();
}

/* ---- the hub's own mesh node ---- */

static uint8_t s_uuid[16];
static esp_ble_mesh_client_t s_cfg_cli, s_onoff_cli, s_lightness_cli, s_hsl_cli, s_ctl_cli;
static esp_ble_mesh_cfg_srv_t s_cfg_srv = {
    .net_transmit = ESP_BLE_MESH_TRANSMIT(4, 20), /* each packet 5 times: Wi-Fi shares the radio */
    .relay = ESP_BLE_MESH_RELAY_DISABLED,
    .relay_retransmit = ESP_BLE_MESH_TRANSMIT(2, 20),
    .beacon = ESP_BLE_MESH_BEACON_ENABLED,
    .gatt_proxy = ESP_BLE_MESH_GATT_PROXY_NOT_SUPPORTED,
    .friend_state = ESP_BLE_MESH_FRIEND_NOT_SUPPORTED,
    .default_ttl = SEND_TTL,
};
static esp_ble_mesh_model_t s_models[] = {
    ESP_BLE_MESH_MODEL_CFG_SRV(&s_cfg_srv),
    ESP_BLE_MESH_MODEL_CFG_CLI(&s_cfg_cli),
    ESP_BLE_MESH_MODEL_GEN_ONOFF_CLI(NULL, &s_onoff_cli),
    ESP_BLE_MESH_MODEL_LIGHT_LIGHTNESS_CLI(NULL, &s_lightness_cli),
    ESP_BLE_MESH_MODEL_LIGHT_HSL_CLI(NULL, &s_hsl_cli),
    ESP_BLE_MESH_MODEL_LIGHT_CTL_CLI(NULL, &s_ctl_cli),
};
static esp_ble_mesh_elem_t s_elems[] = {ESP_BLE_MESH_ELEMENT(0, s_models, ESP_BLE_MESH_MODEL_NONE)};
static esp_ble_mesh_comp_t s_comp = {.cid = 0x02E5, .element_count = 1, .elements = s_elems};
static esp_ble_mesh_prov_t s_prov = {
    .prov_uuid = s_uuid,
    .prov_unicast_addr = OWN_ADDR,
    .prov_start_address = FIRST_NODE,
};

static void host_task(void *p)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}
static void on_sync(void) { xSemaphoreGive(s_sync); }

static void fail(const char *what, int code)
{
    snprintf(s_error, sizeof(s_error), "%s (%d)", what, code);
    ESP_LOGE(TAG, "%s", s_error);
    s_want_up = false;
}

static void bring_up(void)
{
    mesh_bt_lock(); /* waits for a scan using Bluetooth to finish */
    size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
#define HEAP(what) ESP_LOGI(TAG, "%s: internal heap %u", what, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL))
    if (!s_sync) s_sync = xSemaphoreCreateBinary();
    if (!s_enabled) s_enabled = xSemaphoreCreateBinary();
    xSemaphoreTake(s_enabled, 0);
    esp_err_t e = nimble_port_init();
    HEAP("controller and host");
    if (e != ESP_OK) { fail("Bluetooth would not start", e); goto out; }
    ble_hs_cfg.sync_cb = on_sync;
    nimble_port_freertos_init(host_task);
    if (xSemaphoreTake(s_sync, pdMS_TO_TICKS(5000)) != pdTRUE) { fail("Bluetooth did not get ready", 0); goto out; }
    HEAP("host running");
    ble_hs_util_ensure_addr(0);
    uint8_t own_type, mac[6] = {0};
    if (!ble_hs_id_infer_auto(0, &own_type)) ble_hs_id_copy_addr(own_type, mac, NULL);
    memcpy(s_uuid, "EspDomo\0\0\0", 10);
    memcpy(s_uuid + 10, mac, 6);

    esp_ble_mesh_register_prov_callback(prov_cb);
    esp_ble_mesh_register_config_client_callback(cfg_cb);
    esp_ble_mesh_register_generic_client_callback(gen_cb);
    esp_ble_mesh_register_light_client_callback(light_cb);
    esp_ble_mesh_register_ble_callback(ble_cb);
    e = esp_ble_mesh_init(&s_prov, &s_comp);
    if (e != ESP_OK) { fail("Bluetooth Mesh would not start", e); goto out; }
    HEAP("mesh");
    e = esp_ble_mesh_provisioner_prov_enable(ESP_BLE_MESH_PROV_ADV | ESP_BLE_MESH_PROV_GATT);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { fail("Bluetooth Mesh provisioning would not start", e); goto out; }
    if (e == ESP_OK && xSemaphoreTake(s_enabled, pdMS_TO_TICKS(5000)) != pdTRUE) ESP_LOGW(TAG, "provisioning enable: no answer");
    HEAP("provisioner");
    if (!esp_ble_mesh_provisioner_get_local_app_key(NET_IDX, APP_IDX)) {
        e = esp_ble_mesh_provisioner_add_local_app_key(NULL, NET_IDX, APP_IDX); /* random, kept by the stack */
        if (e != ESP_OK) { fail("application key not made", e); goto out; }
    } else {
        uint16_t ids[] = {ESP_BLE_MESH_MODEL_ID_GEN_ONOFF_CLI, ESP_BLE_MESH_MODEL_ID_LIGHT_LIGHTNESS_CLI,
                          ESP_BLE_MESH_MODEL_ID_LIGHT_HSL_CLI, ESP_BLE_MESH_MODEL_ID_LIGHT_CTL_CLI};
        for (int i = 0; i < 4; i++)
            esp_ble_mesh_provisioner_bind_app_key_to_local_model(OWN_ADDR, APP_IDX, ids[i], ESP_BLE_MESH_CID_NVAL);
    }
    s_error[0] = 0;
    s_up = true;
    ESP_LOGI(TAG, "Bluetooth Mesh on, %u node(s); internal heap %u -> %u", esp_ble_mesh_provisioner_get_prov_node_count(),
             (unsigned)before, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
out:
    mesh_bt_unlock();
}

/* ---- sending ---- */

static void common(esp_ble_mesh_client_common_param_t *c, esp_ble_mesh_client_t *cli, uint32_t op, uint16_t addr)
{
    memset(c, 0, sizeof(*c));
    c->opcode = op;
    c->model = cli->model;
    c->ctx.net_idx = NET_IDX;
    c->ctx.app_idx = APP_IDX;
    c->ctx.addr = addr;
    c->ctx.send_ttl = SEND_TTL;
    c->msg_timeout = 0;
}

static bool begin(op_kind_t kind, uint32_t op, uint16_t addr, const char *id)
{
    lock();
    memset(&s_op, 0, sizeof(s_op));
    s_op.active = true;
    s_op.kind = kind;
    s_op.opcode = op;
    s_op.addr = addr;
    s_op.deadline = now_ms() + OP_WAIT_MS;
    snprintf(s_op.id, sizeof(s_op.id), "%s", id ? id : "");
    unlock();
    return true;
}

static void sent(esp_err_t e)
{
    if (e == ESP_OK) return;
    lock();
    s_op.done = s_op.timeout = true;
    unlock();
}

static void send_cfg_get_comp(uint16_t addr, const char *id)
{
    esp_ble_mesh_client_common_param_t c;
    common(&c, &s_cfg_cli, ESP_BLE_MESH_MODEL_OP_COMPOSITION_DATA_GET, addr);
    esp_ble_mesh_cfg_client_get_state_t g = {.comp_data_get.page = 0};
    begin(OP_COMP, c.opcode, addr, id);
    sent(esp_ble_mesh_config_client_get_state(&c, &g));
}

static void send_appkey(uint16_t addr, const char *id)
{
    const uint8_t *key = esp_ble_mesh_provisioner_get_local_app_key(NET_IDX, APP_IDX);
    esp_ble_mesh_client_common_param_t c;
    common(&c, &s_cfg_cli, ESP_BLE_MESH_MODEL_OP_APP_KEY_ADD, addr);
    esp_ble_mesh_cfg_client_set_state_t s = {0};
    s.app_key_add.net_idx = NET_IDX;
    s.app_key_add.app_idx = APP_IDX;
    if (key) memcpy(s.app_key_add.app_key, key, 16);
    begin(OP_APPKEY, c.opcode, addr, id);
    sent(key ? esp_ble_mesh_config_client_set_state(&c, &s) : ESP_FAIL);
}

static void send_bind(uint16_t addr, uint16_t elem_addr, uint16_t model, const char *id)
{
    esp_ble_mesh_client_common_param_t c;
    common(&c, &s_cfg_cli, ESP_BLE_MESH_MODEL_OP_MODEL_APP_BIND, addr);
    esp_ble_mesh_cfg_client_set_state_t s = {0};
    s.model_app_bind.element_addr = elem_addr;
    s.model_app_bind.model_app_idx = APP_IDX;
    s.model_app_bind.model_id = model;
    s.model_app_bind.company_id = ESP_BLE_MESH_CID_NVAL;
    begin(OP_BIND, c.opcode, addr, id);
    sent(esp_ble_mesh_config_client_set_state(&c, &s));
}

static void send_reset(uint16_t addr)
{
    esp_ble_mesh_client_common_param_t c;
    common(&c, &s_cfg_cli, ESP_BLE_MESH_MODEL_OP_NODE_RESET, addr);
    esp_ble_mesh_cfg_client_set_state_t s = {0};
    begin(OP_RESET, c.opcode, addr, NULL);
    sent(esp_ble_mesh_config_client_set_state(&c, &s));
}

/* the last thing asked of a bulb, to send again when it isn't acknowledged */
static struct {
    char id[16];
    ml_action_t a;
    int tries;
} s_last;
#define SET_TRIES 3

static void send_action(const ml_bulb_t *b, const ml_action_t *a)
{
    esp_ble_mesh_client_common_param_t c;
    if (strcmp(s_last.id, b->id) || memcmp(&s_last.a, a, sizeof(*a))) {
        snprintf(s_last.id, sizeof(s_last.id), "%s", b->id);
        s_last.a = *a;
        s_last.tries = 0;
    }
    s_last.tries++;
    uint8_t tid = ++s_tid;
    if (a->what == ML_SEND_ONOFF) {
        common(&c, &s_onoff_cli, ESP_BLE_MESH_MODEL_OP_GEN_ONOFF_SET, b->addr);
        esp_ble_mesh_generic_client_set_state_t s = {0};
        s.onoff_set.onoff = a->on;
        s.onoff_set.tid = tid;
        begin(OP_SET, c.opcode, b->addr, b->id);
        sent(esp_ble_mesh_generic_client_set_state(&c, &s));
        return;
    }
    esp_ble_mesh_light_client_set_state_t s = {0};
    if (a->what == ML_SEND_LIGHTNESS) {
        common(&c, &s_lightness_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_LIGHTNESS_SET, b->addr);
        s.lightness_set.lightness = a->lightness;
        s.lightness_set.tid = tid;
    } else if (a->what == ML_SEND_HSL) {
        common(&c, &s_hsl_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_HSL_SET, b->addr);
        s.hsl_set.hsl_lightness = a->lightness;
        s.hsl_set.hsl_hue = a->hue;
        s.hsl_set.hsl_saturation = a->sat;
        s.hsl_set.tid = tid;
    } else {
        common(&c, &s_ctl_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_CTL_SET, b->addr);
        s.ctl_set.ctl_lightness = a->lightness;
        s.ctl_set.ctl_temperature = a->temp;
        s.ctl_set.tid = tid;
    }
    begin(OP_SET, c.opcode, b->addr, b->id);
    sent(esp_ble_mesh_light_client_set_state(&c, &s));
}

static void send_get(const ml_bulb_t *b, int step)
{
    esp_ble_mesh_client_common_param_t c;
    if (step == 0) {
        common(&c, &s_onoff_cli, ESP_BLE_MESH_MODEL_OP_GEN_ONOFF_GET, b->addr);
        esp_ble_mesh_generic_client_get_state_t g = {0};
        begin(OP_GET, c.opcode, b->addr, b->id);
        sent(esp_ble_mesh_generic_client_get_state(&c, &g));
        return;
    }
    if ((b->feat & ML_FEAT_HSL) && b->mode != 't') common(&c, &s_hsl_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_HSL_GET, b->addr);
    else if (b->feat & ML_FEAT_CTL) common(&c, &s_ctl_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_CTL_GET, b->addr);
    else common(&c, &s_lightness_cli, ESP_BLE_MESH_MODEL_OP_LIGHT_LIGHTNESS_GET, b->addr);
    esp_ble_mesh_light_client_get_state_t g = {0};
    begin(OP_GET, c.opcode, b->addr, b->id);
    sent(esp_ble_mesh_light_client_get_state(&c, &g));
}

/* when a bulb is next read (under lock); slots of removed bulbs are reused */
static int poll_slot(const char *id)
{
    int free_i = -1;
    for (int i = 0; i < ML_MAX; i++) {
        if (s_poll[i].id[0] && !ml_find(&s_list, s_poll[i].id)) s_poll[i].id[0] = 0;
        if (s_poll[i].id[0] && !strcmp(s_poll[i].id, id)) return i;
        if (!s_poll[i].id[0] && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        snprintf(s_poll[free_i].id, sizeof(s_poll[free_i].id), "%s", id);
        s_poll[free_i].next = 0;
        s_poll[free_i].step = 0;
    }
    return free_i;
}

/* ---- the task ---- */

/* the reply (or silence) to the message in flight */
static void finished(void)
{
    char changed[16] = "", configured[16] = "";
    uint16_t reset_addr = 0;
    lock();
    bool ok = !s_op.timeout;
    ml_bulb_t *b = s_op.id[0] ? ml_find(&s_list, s_op.id) : NULL;
    switch (s_op.kind) {
    case OP_COMP:
    case OP_APPKEY:
    case OP_BIND:
        if (!b || strcmp(s_cfg.id, b->id)) break;
        if (s_op.kind == OP_COMP && ok && !s_op.have_comp) ok = false;
        if (!ok) {
            if (++s_cfg.tries < 3) break;
            s_cfg.tries = 0;
            if (s_op.kind == OP_BIND) { s_cfg.bind_i++; goto check_done; } /* skip a model that won't take the key */
            s_cfg.retry_at = now_ms() + 60000;
            if (ml_missed(b)) snprintf(changed, sizeof(changed), "%s", b->id);
            if (s_add.active && !strcmp(s_add.id, b->id))
                snprintf(s_add.step, sizeof(s_add.step), "setting up (the light is not answering)");
            break;
        }
        s_cfg.tries = 0;
        if (s_op.kind == OP_COMP) {
            s_cfg.comp = s_op.comp;
            s_cfg.step = 1;
            ESP_LOGI(TAG, "%s: company %04X product %04X, %d element(s), features %x", b->id, s_cfg.comp.cid,
                     s_cfg.comp.pid, s_cfg.comp.elems, s_cfg.comp.feat);
        } else if (s_op.kind == OP_APPKEY) {
            s_cfg.step = 2;
            s_cfg.bind_i = 0;
        } else {
            s_cfg.bind_i++;
        }
    check_done:
        if (s_cfg.step == 2 && s_cfg.bind_i >= s_cfg.comp.nbind) {
            ml_apply_comp(b, &s_cfg.comp);
            b->configured = true;
            save();
            snprintf(configured, sizeof(configured), "%s", b->id);
            s_cfg.id[0] = 0;
            int k = poll_slot(b->id);
            if (k >= 0) s_poll[k].next = 0, s_poll[k].step = 0;
            if (s_add.active && !strcmp(s_add.id, b->id)) {
                snprintf(s_add.step, sizeof(s_add.step), "done");
                s_add.active = false;
            }
        }
        break;
    case OP_RESET:
        reset_addr = s_op.addr;
        break;
    case OP_SET:
    case OP_GET:
        if (b && !ok && ml_missed(b)) snprintf(changed, sizeof(changed), "%s", b->id);
        if (b && s_op.kind == OP_SET) {
            /* a missed acknowledgement: the bulb may not have heard it, so say it again */
            if (!ok && !strcmp(s_last.id, b->id) && s_last.tries < SET_TRIES && ml_retry(b, &s_last.a))
                ESP_LOGW(TAG, "%s: no answer, sending again", b->id);
            else
                s_last.id[0] = 0;
        }
        if (b && s_op.kind == OP_GET) {
            int k = poll_slot(b->id);
            if (k >= 0) {
                if (ok && s_poll[k].step == 0 && (b->feat & (ML_FEAT_HSL | ML_FEAT_CTL | ML_FEAT_LIGHTNESS))) {
                    s_poll[k].step = 1;
                } else {
                    s_poll[k].step = 0;
                    s_poll[k].next = now_ms() + POLL_MS;
                }
            }
        }
        break;
    }
    s_op.active = false;
    unlock();
    if (reset_addr) esp_ble_mesh_provisioner_delete_node_with_addr(reset_addr);
    if (configured[0]) {
        ESP_LOGI(TAG, "%s set up", configured);
        zw_driver_provider_changed(configured, ZW_PROVIDER_DEVICE);
    } else if (changed[0]) {
        zw_driver_provider_changed(changed, ZW_PROVIDER_STATES);
    }
}

/* the next message to send, if any */
static void next(void)
{
    int64_t now = now_ms();
    lock();
    if (s_add.active && now - s_add.started > ADD_WAIT_MS && !s_add.id[0]) {
        snprintf(s_add.error, sizeof(s_add.error), "the light did not answer");
        s_add.active = false;
    }
    /* 1. removed bulbs: tell them to forget the mesh */
    if (s_nresets) {
        uint16_t a = s_resets[--s_nresets];
        unlock();
        send_reset(a);
        return;
    }
    /* 2. a bulb to set up */
    ml_bulb_t *cfg = s_cfg.id[0] ? ml_find(&s_list, s_cfg.id) : NULL;
    if (!cfg || cfg->configured) {
        s_cfg.id[0] = 0;
        for (int i = 0; i < s_list.count && !s_cfg.id[0]; i++) {
            if (!s_list.b[i].configured) {
                memset(&s_cfg, 0, sizeof(s_cfg));
                snprintf(s_cfg.id, sizeof(s_cfg.id), "%s", s_list.b[i].id);
                cfg = &s_list.b[i];
            }
        }
    }
    if (s_cfg.id[0] && cfg && now >= s_cfg.retry_at) {
        char id[16];
        snprintf(id, sizeof(id), "%s", cfg->id);
        uint16_t addr = cfg->addr;
        int step = s_cfg.step, bi = s_cfg.bind_i;
        uint16_t ea = addr + (bi < s_cfg.comp.nbind ? s_cfg.comp.bind[bi].elem : 0);
        uint16_t model = bi < s_cfg.comp.nbind ? s_cfg.comp.bind[bi].model : 0;
        unlock();
        if (step == 0) send_cfg_get_comp(addr, id);
        else if (step == 1) send_appkey(addr, id);
        else if (model) send_bind(addr, ea, model, id);
        return;
    }
    /* 3. what was asked for */
    for (int i = 0; i < s_list.count; i++) {
        ml_bulb_t *b = &s_list.b[i];
        ml_action_t a;
        if (b->configured && ml_next(b, &a)) {
            ml_bulb_t copy = *b;
            unlock();
            send_action(&copy, &a);
            return;
        }
    }
    /* 4. reading each bulb now and then */
    for (int i = 0; i < s_list.count; i++) {
        ml_bulb_t *b = &s_list.b[i];
        int k = b->configured ? poll_slot(b->id) : -1;
        if (k < 0 || now < s_poll[k].next) continue;
        ml_bulb_t copy = *b;
        int step = s_poll[k].step;
        unlock();
        send_get(&copy, step);
        return;
    }
    unlock();
}

static void mesh_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        if (!s_up) {
            if (s_want_up) bring_up();
            continue;
        }
        lock();
        if (s_save_soon) {
            s_save_soon = false;
            save();
        }
        bool active = s_op.active, done = s_op.done, late = now_ms() > s_op.deadline;
        if (active && !done && late) s_op.done = s_op.timeout = true;
        unlock();
        if (active && !done && !late) continue;
        if (active) finished();
        next();
    }
}

/* ---- provider: called on the driver task ---- */

static int p_count(void *ctx)
{
    lock();
    int n = ml_device_count(&s_list);
    unlock();
    return n;
}
static int p_device(void *ctx, int i, hub_device_t *d, hub_entity_t *e, int max)
{
    lock();
    int n = ml_device(&s_list, i, d, e, max);
    unlock();
    return n;
}
static bool p_state(void *ctx, const char *id, char *st, size_t len, cJSON *attrs)
{
    lock();
    bool ok = ml_state(&s_list, id, st, len, attrs);
    unlock();
    return ok;
}
static hub_result_t p_service(void *ctx, const char *id, const char *svc, const cJSON *data)
{
    lock();
    hub_result_t r = ml_service(&s_list, id, svc, data);
    unlock();
    if (r == HUB_OK) kick();
    return r;
}
static const hub_provider_t s_provider = {.prefix = "mesh_", .device_count = p_count, .device = p_device,
                                          .state = p_state, .service = p_service};

/* ---- public ---- */

const hub_provider_t *mesh_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    ml_list_init(&s_list);
    char *saved = storage_load_mesh();
    cJSON *a = saved ? cJSON_Parse(saved) : NULL;
    if (saved && !ml_list_load(&s_list, a)) ESP_LOGW(TAG, "saved lights unreadable");
    cJSON_Delete(a);
    free(saved);
    if (s_list.count) ESP_LOGI(TAG, "%d light(s)", s_list.count);
    return &s_provider;
}

esp_err_t mesh_start(void)
{
    if (s_task) return ESP_OK;
    s_want_up = s_list.count > 0;
    return xTaskCreate(mesh_task, "mesh", 4096, NULL, 4, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

static int reply_obj(char **out, int code, cJSON *o)
{
    *out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return code;
}

static int reply_msg(char **out, int code, const char *key, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, key, msg);
    return reply_obj(out, code, o);
}

static bool unhex16(const char *s, uint8_t d[16])
{
    if (!s || strlen(s) != 32) return false;
    for (int i = 0; i < 16; i++) {
        char t[3] = {s[2 * i], s[2 * i + 1], 0}, *end;
        d[i] = (uint8_t)strtoul(t, &end, 16);
        if (*end) return false;
    }
    return true;
}

static cJSON *status_json(void)
{
    cJSON *o = cJSON_CreateObject();
    int64_t now = now_ms();
    lock();
    cJSON_AddBoolToObject(o, "running", s_up);
    cJSON_AddBoolToObject(o, "starting", s_want_up && !s_up);
    if (s_error[0]) cJSON_AddStringToObject(o, "error", s_error);
    cJSON_AddItemToObject(o, "lights", ml_list_json(&s_list, false));
    cJSON *f = cJSON_AddArrayToObject(o, "found");
    for (int i = 0; i < FOUND_MAX; i++) {
        if (!s_found[i].seen || now - s_found[i].seen > FOUND_KEEP_MS) continue;
        cJSON *x = cJSON_CreateObject();
        char u[33];
        hex(s_found[i].uuid, 16, u);
        cJSON_AddStringToObject(x, "uuid", u);
        cJSON_AddNumberToObject(x, "rssi", s_found[i].rssi);
        cJSON_AddBoolToObject(x, "adv", s_found[i].bearers & ESP_BLE_MESH_PROV_ADV);
        cJSON_AddBoolToObject(x, "gatt", s_found[i].bearers & ESP_BLE_MESH_PROV_GATT);
        cJSON_AddNumberToObject(x, "oob", s_found[i].oob);
        cJSON_AddNumberToObject(x, "age", (double)((now - s_found[i].seen) / 1000));
        cJSON_AddItemToArray(f, x);
    }
    if (s_add.active || s_add.error[0] || s_add.step[0]) {
        cJSON *a = cJSON_AddObjectToObject(o, "adding");
        char u[33];
        hex(s_add.uuid, 16, u);
        cJSON_AddStringToObject(a, "uuid", u);
        cJSON_AddStringToObject(a, "name", s_add.name);
        cJSON_AddBoolToObject(a, "active", s_add.active);
        if (s_add.step[0]) cJSON_AddStringToObject(a, "step", s_add.step);
        if (s_add.error[0]) cJSON_AddStringToObject(a, "error", s_add.error);
        if (s_add.id[0]) cJSON_AddStringToObject(a, "id", s_add.id);
    }
    unlock();
    return o;
}

/* POST /api/mesh {"uuid","name"?}: joins a bulb heard lately to the hub's mesh */
static int add_light(const cJSON *body, char **out)
{
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(body, "uuid"), *n = cJSON_GetObjectItemCaseSensitive(body, "name");
    uint8_t uuid[16];
    if (!cJSON_IsString(u) || !unhex16(u->valuestring, uuid)) return reply_msg(out, 400, "error", "uuid required");
    if (cJSON_IsString(n) && strlen(n->valuestring) >= HUB_NAME_LEN) return reply_msg(out, 400, "error", "name too long");
    if (!s_up) return reply_msg(out, 409, "error", "Bluetooth Mesh is not on yet");
    esp_ble_mesh_unprov_dev_add_t add = {0};
    lock();
    int k = -1;
    for (int i = 0; i < FOUND_MAX; i++)
        if (s_found[i].seen && !memcmp(s_found[i].uuid, uuid, 16) && now_ms() - s_found[i].seen <= FOUND_KEEP_MS) k = i;
    bool busy = s_add.active;
    if (k >= 0 && !busy) {
        /* PB-ADV when the bulb offers it (no connection needed), else PB-GATT */
        int g = !(s_found[k].bearers & ESP_BLE_MESH_PROV_ADV);
        memcpy(add.addr, s_found[k].addr[g], sizeof(add.addr));
        add.addr_type = s_found[k].addr_type[g];
        memcpy(add.uuid, uuid, 16);
        add.oob_info = s_found[k].oob;
        add.bearer = g ? ESP_BLE_MESH_PROV_GATT : ESP_BLE_MESH_PROV_ADV;
        ESP_LOGI(TAG, "joining over PB-%s", g ? "GATT" : "ADV");
        memset(&s_add, 0, sizeof(s_add));
        s_add.active = true;
        memcpy(s_add.uuid, uuid, 16);
        snprintf(s_add.name, sizeof(s_add.name), "%s", cJSON_IsString(n) && *n->valuestring ? n->valuestring : "Light");
        snprintf(s_add.step, sizeof(s_add.step), "starting");
        s_add.started = now_ms();
    }
    unlock();
    if (busy) return reply_msg(out, 409, "error", "another light is being added");
    if (k < 0) return reply_msg(out, 404, "error", "that light is not being heard any more; switch it off and on and look again");
    esp_err_t e = esp_ble_mesh_provisioner_add_unprov_dev(
        &add, (esp_ble_mesh_dev_add_flag_t)(ADD_DEV_RM_AFTER_PROV_FLAG | ADD_DEV_START_PROV_NOW_FLAG | ADD_DEV_FLUSHABLE_DEV_FLAG));
    if (e != ESP_OK) {
        lock();
        s_add.active = false;
        snprintf(s_add.error, sizeof(s_add.error), "could not start joining (%d)", e);
        unlock();
        return reply_msg(out, 500, "error", "could not start joining");
    }
    kick();
    return reply_msg(out, 200, "result", "ok");
}

int mesh_api(const char *method, const char *path, const char *body_str, char **out)
{
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    const char *rest = path + strlen("/api/mesh");
    if (*rest == '/') rest++;
    if (!*rest && get) return reply_obj(out, 200, status_json());
    if (!post) return reply_msg(out, 405, "error", "use POST");
    if (!strcmp(rest, "find")) {
        s_want_up = true;
        lock();
        s_add.error[0] = 0;
        if (!s_add.active) s_add.step[0] = 0;
        unlock();
        kick();
        return reply_msg(out, 200, "result", "ok");
    }
    cJSON *body = body_str ? cJSON_Parse(body_str) : NULL;
    int code;
    if (!*rest) {
        code = add_light(body, out);
    } else {
        char id[16];
        const char *slash = strchr(rest, '/');
        size_t n = slash ? (size_t)(slash - rest) : strlen(rest);
        if (n >= sizeof(id) || (slash && strcmp(slash, "/delete"))) {
            code = reply_msg(out, 404, "error", "unknown light request");
        } else {
            memcpy(id, rest, n);
            id[n] = 0;
            if (slash) { /* remove: the bulb is told to forget the mesh (it can then be added again) */
                lock();
                ml_bulb_t *b = ml_find(&s_list, id);
                if (b && s_nresets < ML_MAX) s_resets[s_nresets++] = b->addr;
                bool ok = b && ml_delete(&s_list, id);
                if (ok) save();
                unlock();
                if (ok) zw_driver_provider_changed(id, ZW_PROVIDER_REMOVED);
                kick();
                code = ok ? reply_msg(out, 200, "result", "ok") : reply_msg(out, 404, "error", "no such light");
            } else { /* rename */
                const cJSON *nm = cJSON_GetObjectItemCaseSensitive(body, "name");
                lock();
                const char *err = ml_rename(&s_list, id, cJSON_IsString(nm) ? nm->valuestring : NULL);
                if (!err) save();
                unlock();
                if (!err) zw_driver_provider_changed(id, ZW_PROVIDER_DEVICE);
                code = err ? reply_msg(out, 400, "error", err) : reply_msg(out, 200, "result", "ok");
            }
        }
    }
    cJSON_Delete(body);
    return code;
}
