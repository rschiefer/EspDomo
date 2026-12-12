/*
 * MQTT self-test: a minimal MQTT 3.1.1 broker on 127.0.0.1:1884 (lwIP loopback), the real
 * client pointed at it, then checks that the client connects, announces itself, subscribes to
 * <prefix>/+/+/set and passes an injected /set message to the controller. The previous MQTT
 * settings are put back afterwards. Development aid: no WiFi or external broker needed.
 */
#include "selftest_mqtt.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mqtt.h"

#define PORT 1884
#define MAX_SEEN 96

typedef struct {
    volatile bool done, connected, subscribed;
    volatile int listen_fd;
    char sub[64];
    char seen[MAX_SEEN][96]; /* topics published by the client */
    int n_seen;
    const char *inject_topic; /* sent to the client once it subscribed */
} broker_t;

static int read_full(int fd, uint8_t *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        int r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static void broker_task(void *arg)
{
    broker_t *b = arg;
    int fd = accept(b->listen_fd, NULL, NULL);
    if (fd < 0) goto out;
    struct timeval tv = {.tv_sec = 1};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    static EXT_RAM_BSS_ATTR uint8_t pkt[2048]; /* test only: keep it out of internal RAM */
    while (!b->done) {
        uint8_t h;
        int r = recv(fd, &h, 1, 0);
        if (r == 0) break;
        if (r < 0) continue; /* timeout: check done */
        uint32_t len = 0, mul = 1;
        uint8_t d;
        do {
            if (read_full(fd, &d, 1)) goto close;
            len += (d & 0x7F) * mul;
            mul *= 128;
        } while ((d & 0x80) && mul < 128 * 128 * 128);
        if (len > sizeof(pkt) || read_full(fd, pkt, len)) goto close;
        switch (h >> 4) {
        case 1: { /* CONNECT -> CONNACK */
            const uint8_t ack[] = {0x20, 0x02, 0x00, 0x00};
            send(fd, ack, sizeof(ack), 0);
            b->connected = true;
            break;
        }
        case 3: { /* PUBLISH: record the topic, PUBACK for QoS 1 */
            uint16_t tl = (uint16_t)(pkt[0] << 8 | pkt[1]);
            if (tl + 2u > len) break;
            if (b->n_seen < MAX_SEEN) {
                snprintf(b->seen[b->n_seen], sizeof(b->seen[0]), "%.*s", tl, (const char *)pkt + 2);
                b->n_seen++;
            }
            if (((h >> 1) & 3) == 1 && tl + 4u <= len) {
                const uint8_t ack[] = {0x40, 0x02, pkt[2 + tl], pkt[3 + tl]};
                send(fd, ack, sizeof(ack), 0);
            }
            break;
        }
        case 8: { /* SUBSCRIBE -> SUBACK (QoS 0), then inject a /set */
            if (len < 5) break;
            uint16_t tl = (uint16_t)(pkt[2] << 8 | pkt[3]);
            if (tl + 4u <= len) snprintf(b->sub, sizeof(b->sub), "%.*s", tl, (const char *)pkt + 4);
            const uint8_t ack[] = {0x90, 0x03, pkt[0], pkt[1], 0x00};
            send(fd, ack, sizeof(ack), 0);
            b->subscribed = true;
            if (b->inject_topic) {
                const char *payload = "ON";
                size_t itl = strlen(b->inject_topic), pl = strlen(payload);
                uint8_t out[128];
                size_t rl = 2 + itl + pl;
                if (rl < 128) {
                    out[0] = 0x30;
                    out[1] = (uint8_t)rl;
                    out[2] = (uint8_t)(itl >> 8);
                    out[3] = (uint8_t)itl;
                    memcpy(out + 4, b->inject_topic, itl);
                    memcpy(out + 4 + itl, payload, pl);
                    send(fd, out, 2 + rl, 0);
                }
            }
            break;
        }
        case 12: { /* PINGREQ */
            const uint8_t resp[] = {0xD0, 0x00};
            send(fd, resp, sizeof(resp), 0);
            break;
        }
        case 14: /* DISCONNECT */
            goto close;
        default:
            break;
        }
    }
close:
    close(fd);
out:
    b->done = true;
    vTaskDelete(NULL);
}

static cJSON *mqtt_status(void)
{
    cJSON *o = cJSON_CreateObject();
    mqtt_status_json(o);
    return o;
}

static int num(cJSON *o, const char *k) { return cJSON_GetObjectItem(o, k) ? cJSON_GetObjectItem(o, k)->valueint : 0; }

int selftest_mqtt(void)
{
    /* remember the current settings (the stored password is kept by passing NULL) */
    cJSON *prev = mqtt_status();
    char uri[128], user[64], prefix[32];
    snprintf(uri, sizeof(uri), "%s", cJSON_GetObjectItem(prev, "uri")->valuestring);
    snprintf(user, sizeof(user), "%s", cJSON_GetObjectItem(prev, "user")->valuestring);
    snprintf(prefix, sizeof(prefix), "%s", cJSON_GetObjectItem(prev, "prefix")->valuestring);
    bool disc = cJSON_IsTrue(cJSON_GetObjectItem(prev, "discovery"));
    int sets0 = num(prev, "sets");
    cJSON_Delete(prev);

    static EXT_RAM_BSS_ATTR broker_t b;
    memset(&b, 0, sizeof(b));
    b.inject_topic = "zt/node999/0_37_0_0/set";
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) || listen(lfd, 1)) {
        printf("FAIL can't listen on 127.0.0.1:%d\n", PORT);
        if (lfd >= 0) close(lfd);
        return 1;
    }
    b.listen_fd = lfd;
    xTaskCreate(broker_task, "fake_broker", 4096, &b, 5, NULL);

    int fail = 0;
    /* settings errors name the field that is wrong */
    {
        char longpw[80];
        memset(longpw, 'p', sizeof(longpw) - 1);
        longpw[sizeof(longpw) - 1] = 0;
        const char *w1 = mqtt_config_problem("mqtts://broker:8883", "u", longpw, "zt");
        const char *w2 = mqtt_config_problem("mqtt://broker", "", "", "a/#");
        const char *w3 = mqtt_config_problem("http://broker", "", "", "zt");
        const char *w4 = mqtt_config_problem("ws://broker/mqtt", "", "", "zt");
        bool ok = w1 && strstr(w1, "password") && w2 && strstr(w2, "prefix") && w3 && strstr(w3, "URI") && !w4;
        printf("%s settings errors are specific (password / prefix / URI)\n", ok ? "ok  " : "FAIL");
        fail += !ok;
    }
    esp_err_t err = mqtt_configure("mqtt://127.0.0.1:1884", "", NULL, "zt", true); /* NULL: keep the stored password */
    printf("%s configure client -> %s\n", err == ESP_OK ? "ok  " : "FAIL", esp_err_to_name(err));
    fail += err != ESP_OK;
    bool connected = false;
    for (int i = 0; i < 100 && !(connected && b.subscribed); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        cJSON *s = mqtt_status();
        connected = cJSON_IsTrue(cJSON_GetObjectItem(s, "connected"));
        cJSON_Delete(s);
    }
    vTaskDelay(pdMS_TO_TICKS(1500)); /* let the status message and the injected /set through */
    printf("%s client connected (broker saw CONNECT: %s)\n", connected ? "ok  " : "FAIL", b.connected ? "yes" : "no");
    fail += !connected;
    bool sub_ok = !strcmp(b.sub, "zt/+/+/set");
    printf("%s subscribed to '%s'\n", sub_ok ? "ok  " : "FAIL", b.sub);
    fail += !sub_ok;
    bool status_ok = false;
    for (int i = 0; i < b.n_seen; i++) status_ok |= !strcmp(b.seen[i], "zt/status");
    printf("%s published zt/status (%d topic(s) seen)\n", status_ok ? "ok  " : "FAIL", b.n_seen);
    fail += !status_ok;
    bool gw_state = false, gw_button = false;
    for (int i = 0; i < b.n_seen; i++) {
        gw_state |= !strcmp(b.seen[i], "zt/gateway/state");
        gw_button |= !strncmp(b.seen[i], "homeassistant/button/espdomo_", 30) && strstr(b.seen[i], "/gw_include/config");
    }
    printf("%s published gateway state and HA gateway device\n", gw_state && gw_button ? "ok  " : "FAIL");
    fail += !(gw_state && gw_button);
    /* with devices paired: their diagnostics (status/signal entities and the diag state) */
    bool node_diag = false, node_status = false, any_node = false;
    for (int i = 0; i < b.n_seen; i++) {
        any_node |= !strncmp(b.seen[i], "zt/node", 7);
        node_diag |= !strncmp(b.seen[i], "zt/node", 7) && strstr(b.seen[i], "/diag");
        node_status |= strstr(b.seen[i], "/x_status/config") != NULL;
    }
    if (any_node) {
        printf("%s published node diagnostics (diag state + status entity)\n", node_diag && node_status ? "ok  " : "FAIL");
        fail += !(node_diag && node_status);
    } else {
        printf("skip node diagnostics: no devices paired\n");
    }
    cJSON *s = mqtt_status();
    int sets = num(s, "sets") - sets0;
    cJSON_Delete(s);
    printf("%s injected /set reached the controller (%d) -- 'rejected' above is expected: node 999 doesn't exist\n",
           sets == 1 ? "ok  " : "FAIL", sets);
    fail += sets != 1;

    /* put the old settings back, stop the broker */
    mqtt_configure(uri, user, NULL, prefix, disc);
    b.done = true;
    vTaskDelay(pdMS_TO_TICKS(1500));
    close(lfd);
    printf("%s (%d failed); MQTT settings restored%s\n", fail ? "MQTT SELFTEST FAILED" : "mqtt selftest passed", fail,
           uri[0] ? "" : " (off)");
    return fail ? 1 : 0;
}
