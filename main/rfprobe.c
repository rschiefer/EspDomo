/* Find a CC1101 433 MHz radio wired to the hub, without being told the pins.
 *
 * 1. Listen: a powered CC1101 puts a ~135 kHz clock (26 MHz / 192) on GDO0 by default.
 * 2. Ask: with every candidate pin pulled up, pulling one low (CSN) makes the chip pull its SO
 *    (MISO) low once ready. Then try each pair of the rest as SCK/MOSI, reading the VERSION
 *    register (0x14 on a CC1101). Last, a reset strobe puts the chip back to its defaults.
 *
 * Only pins free on this board are touched: never USB (19/20, the Z-Wave stick), flash/PSRAM
 * (26-37), the console UART (43/44) or the boot straps (0, 3, 45, 46). Outputs use the weakest
 * drive and last microseconds. */
#include "rfprobe.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"

static const int8_t PINS[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 47, 48};
#define NPINS ((int)sizeof(PINS))

static inline uint64_t read_all(void)
{
    return (uint64_t)REG_READ(GPIO_IN_REG) | ((uint64_t)REG_READ(GPIO_IN1_REG) << 32);
}

static void pin_in(int p, bool pullup)
{
    gpio_set_direction(p, GPIO_MODE_INPUT);
    gpio_set_pull_mode(p, pullup ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
}

static void pin_out(int p, int level)
{
    gpio_set_level(p, level);
    gpio_set_drive_capability(p, GPIO_DRIVE_CAP_0);
    gpio_set_direction(p, GPIO_MODE_OUTPUT);
}

static uint8_t xfer(int sck, int mosi, int miso, uint8_t out)
{
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        gpio_set_level(mosi, (out >> b) & 1);
        esp_rom_delay_us(2);
        gpio_set_level(sck, 1);
        esp_rom_delay_us(1);
        in = (uint8_t)(in << 1 | gpio_get_level(miso));
        esp_rom_delay_us(1);
        gpio_set_level(sck, 0);
    }
    return in;
}

/* CSN low, wait for SO low (chip ready), send header + one byte; false if it never got ready */
static bool reg_read(int csn, int sck, int mosi, int miso, uint8_t hdr, uint8_t *status, uint8_t *val)
{
    gpio_set_level(csn, 0);
    int64_t t = esp_timer_get_time();
    while (gpio_get_level(miso) && esp_timer_get_time() - t < 500) {}
    bool ready = !gpio_get_level(miso);
    if (ready) {
        *status = xfer(sck, mosi, miso, hdr);
        *val = xfer(sck, mosi, miso, 0x00);
    }
    esp_rom_delay_us(2);
    gpio_set_level(csn, 1);
    esp_rom_delay_us(20);
    return ready;
}

static void strobe(int csn, int sck, int mosi, int miso, uint8_t s)
{
    gpio_set_level(csn, 0);
    int64_t t = esp_timer_get_time();
    while (gpio_get_level(miso) && esp_timer_get_time() - t < 500) {}
    xfer(sck, mosi, miso, s);
    esp_rom_delay_us(2);
    gpio_set_level(csn, 1);
}

static bool good_version(uint8_t v) { return v == 0x14 || v == 0x04 || v == 0x17 || v == 0x18 || v == 0x08; }

cJSON *rfprobe_run(void)
{
    cJSON *o = cJSON_CreateObject();
    for (int i = 0; i < NPINS; i++) {
        gpio_reset_pin(PINS[i]);
        pin_in(PINS[i], false);
    }
    vTaskDelay(pdMS_TO_TICKS(5));

    /* 1. listen: edges per pin over ~2 ms (a 135 kHz clock gives ~540) */
    int edges[NPINS] = {0};
    uint64_t prev = read_all();
    int64_t t0 = esp_timer_get_time();
    int samples = 0;
    while (esp_timer_get_time() - t0 < 2000) {
        uint64_t now = read_all();
        uint64_t diff = now ^ prev;
        if (diff)
            for (int i = 0; i < NPINS; i++)
                if (diff >> PINS[i] & 1) edges[i]++;
        prev = now;
        samples++;
    }
    cJSON *clk = cJSON_AddArrayToObject(o, "clock_pins");
    cJSON *busy = cJSON_AddObjectToObject(o, "edges");
    for (int i = 0; i < NPINS; i++) {
        if (edges[i] > 4) {
            char k[8];
            snprintf(k, sizeof(k), "%d", PINS[i]);
            cJSON_AddNumberToObject(busy, k, edges[i]);
        }
        if (edges[i] > 300 && edges[i] < 900) cJSON_AddItemToArray(clk, cJSON_CreateNumber(PINS[i]));
    }
    cJSON_AddNumberToObject(o, "samples", samples);

    /* 2a. pulled up, which pin pulled low makes another go low? (CSN -> SO) */
    for (int i = 0; i < NPINS; i++) pin_in(PINS[i], true);
    vTaskDelay(pdMS_TO_TICKS(2));
    uint64_t idle = read_all();
    cJSON *lows = cJSON_AddArrayToObject(o, "idle_low");
    for (int i = 0; i < NPINS; i++)
        if (!(idle >> PINS[i] & 1)) cJSON_AddItemToArray(lows, cJSON_CreateNumber(PINS[i]));
    int pairs[8][2], np = 0;
    for (int i = 0; i < NPINS && np < 8; i++) {
        int c = PINS[i];
        if (!(idle >> c & 1)) continue; /* held low by something: not a CSN */
        pin_out(c, 0);
        esp_rom_delay_us(300);
        uint64_t now = read_all();
        pin_in(c, true);
        esp_rom_delay_us(300);
        for (int k = 0; k < NPINS && np < 8; k++) {
            int p = PINS[k];
            if (p != c && (idle >> p & 1) && !(now >> p & 1)) {
                pairs[np][0] = c;
                pairs[np][1] = p;
                np++;
            }
        }
    }
    cJSON *pj = cJSON_AddArrayToObject(o, "csn_so_candidates");
    for (int i = 0; i < np; i++) {
        cJSON *x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "csn", pairs[i][0]);
        cJSON_AddNumberToObject(x, "so", pairs[i][1]);
        cJSON_AddItemToArray(pj, x);
    }

    /* 2b. for each CSN/SO pair, every SCK/MOSI pair: read VERSION (0x31) and PARTNUM (0x30) */
    bool found = false;
    int tries = 0;
    for (int q = 0; q < np && !found; q++) {
        int csn = pairs[q][0], miso = pairs[q][1];
        pin_out(csn, 1);
        for (int a = 0; a < NPINS && !found; a++) {
            int sck = PINS[a];
            if (sck == csn || sck == miso) continue;
            for (int b = 0; b < NPINS && !found; b++) {
                int mosi = PINS[b];
                if (mosi == csn || mosi == miso || mosi == sck) continue;
                pin_out(sck, 0);
                pin_out(mosi, 0);
                uint8_t st = 0, ver = 0, st2 = 0, part = 0xFF;
                tries++;
                if (reg_read(csn, sck, mosi, miso, 0xF1, &st, &ver) && good_version(ver) &&
                    reg_read(csn, sck, mosi, miso, 0xF0, &st2, &part) && part == 0x00 && !(st & 0x80)) {
                    found = true;
                    strobe(csn, sck, mosi, miso, 0x30); /* SRES: back to defaults */
                    cJSON *f = cJSON_AddObjectToObject(o, "cc1101");
                    cJSON_AddNumberToObject(f, "csn", csn);
                    cJSON_AddNumberToObject(f, "sck", sck);
                    cJSON_AddNumberToObject(f, "mosi", mosi);
                    cJSON_AddNumberToObject(f, "miso", miso);
                    char v[8];
                    snprintf(v, sizeof(v), "0x%02x", ver);
                    cJSON_AddStringToObject(f, "version", v);
                    snprintf(v, sizeof(v), "0x%02x", st);
                    cJSON_AddStringToObject(f, "status", v);
                }
                pin_in(sck, true);
                pin_in(mosi, true);
                if ((tries & 63) == 0) vTaskDelay(1);
            }
        }
        pin_in(csn, true);
    }
    cJSON_AddNumberToObject(o, "tries", tries);
    cJSON_AddBoolToObject(o, "found", found);
    for (int i = 0; i < NPINS; i++) gpio_reset_pin(PINS[i]);
    return o;
}

