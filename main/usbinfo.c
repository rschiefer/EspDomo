/* What is plugged into the hub's USB port (through the USB hub): each device's IDs and names.
 * A short-lived USB host client opens each device only to read its descriptors, so it never
 * disturbs the drivers using them (Z-Wave stick, C6 radio). */
#include "usbinfo.h"

#include <string.h>

#include "esp_log.h"
#include "usb/usb_host.h"

static const char *TAG = "usbinfo";

static void client_cb(const usb_host_client_event_msg_t *msg, void *arg) { (void)msg, (void)arg; }

static void str16(const usb_str_desc_t *d, char *out, size_t n)
{
    out[0] = 0;
    if (!d || n < 2) return;
    size_t chars = (d->bLength - 2) / 2, j = 0;
    for (size_t i = 0; i < chars && j + 1 < n; i++) {
        uint16_t c = d->wData[i];
        out[j++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    out[j] = 0;
}

int usbinfo_list(usbinfo_dev_t *out, int max)
{
    usb_host_client_handle_t cl = NULL;
    const usb_host_client_config_t cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 4,
        .async = {.client_event_callback = client_cb, .callback_arg = NULL},
    };
    if (usb_host_client_register(&cfg, &cl) != ESP_OK) return -1;
    uint8_t addrs[8];
    int n = 0, got = 0;
    usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n);
    for (int i = 0; i < n && got < max; i++) {
        usb_device_handle_t h;
        if (usb_host_device_open(cl, addrs[i], &h) != ESP_OK) continue;
        const usb_device_desc_t *dd;
        usb_device_info_t info;
        usbinfo_dev_t *d = &out[got];
        memset(d, 0, sizeof(*d));
        d->addr = addrs[i];
        if (usb_host_get_device_descriptor(h, &dd) == ESP_OK) {
            d->vid = dd->idVendor;
            d->pid = dd->idProduct;
            d->cls = dd->bDeviceClass;
        }
        if (usb_host_device_info(h, &info) == ESP_OK) {
            d->speed = info.speed;
            d->parent_port = info.parent.port_num;
            str16(info.str_desc_manufacturer, d->maker, sizeof(d->maker));
            str16(info.str_desc_product, d->product, sizeof(d->product));
        }
        usb_host_device_close(cl, h);
        got++;
    }
    /* the client must have handled its events before it can go */
    for (int t = 0; t < 10 && usb_host_client_deregister(cl) != ESP_OK; t++) usb_host_client_handle_events(cl, 10);
    return got;
}

bool usbinfo_is_espressif_board(uint16_t vid, uint16_t pid)
{
    if (vid == 0x303A) return true; /* an ESP32's own USB (USB-Serial-JTAG, TinyUSB) */
    /* the USB-serial chips on ESP32 dev boards (CH343, CH340, CP210x): never a Z-Wave stick here */
    if (vid == 0x1A86 && (pid == 0x55D3 || pid == 0x7522 || pid == 0x7523 || pid == 0x5523)) return true;
    if (vid == 0x10C4 && (pid == 0xEA60 || pid == 0xEA70 || pid == 0xEA71)) return true;
    return false;
}

cJSON *usbinfo_json(void)
{
    usbinfo_dev_t d[8];
    int n = usbinfo_list(d, 8);
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        char id[12];
        snprintf(id, sizeof(id), "%04x:%04x", d[i].vid, d[i].pid);
        cJSON_AddNumberToObject(o, "addr", d[i].addr);
        cJSON_AddStringToObject(o, "id", id);
        cJSON_AddNumberToObject(o, "class", d[i].cls);
        cJSON_AddStringToObject(o, "speed", d[i].speed == USB_SPEED_HIGH ? "high" : d[i].speed == USB_SPEED_FULL ? "full" : "low");
        if (d[i].parent_port) cJSON_AddNumberToObject(o, "hub_port", d[i].parent_port);
        if (d[i].maker[0]) cJSON_AddStringToObject(o, "maker", d[i].maker);
        if (d[i].product[0]) cJSON_AddStringToObject(o, "product", d[i].product);
        const char *what = d[i].vid == 0x1A86 && d[i].pid == 0x55D4 ? "Z-Wave stick (Zooz ZST39)"
                         : d[i].cls == 0x09 ? "USB hub"
                         : d[i].vid == 0x303A && d[i].pid == 0x1001 ? "ESP32 (its own USB port)"
                         : usbinfo_is_espressif_board(d[i].vid, d[i].pid) ? "ESP32 board (its USB-serial chip)" : NULL;
        if (what) cJSON_AddStringToObject(o, "kind", what);
        cJSON_AddItemToArray(a, o);
    }
    if (n < 0) ESP_LOGW(TAG, "USB host not running");
    return a;
}
