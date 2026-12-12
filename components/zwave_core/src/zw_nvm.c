/*
 * Controller NVM backup (Serial API 0x2E, NVM Backup/Restore).
 *
 * Sequence, as Z-Wave JS does it for 700/800-series sticks:
 *   radio off (0x10) -> open (returns NVM size) -> read chunks -> close -> radio on.
 * The radio is turned off so the protocol doesn't write to the NVM mid-dump. Node queues
 * are paused for the duration (node_kick checks zw_ctrl_nvm_busy()).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zw_internal.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *big_alloc(size_t n) { return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT); }
#else
static void *big_alloc(size_t n) { return malloc(n); }
#endif

#define NVM_CHUNK 128
#define NVM_WRITE_CHUNK 64
#define NVM_MAX_SIZE 0x10000u /* 16-bit offsets */

enum { STEP_RF_OFF, STEP_OPEN, STEP_READ, STEP_WRITE, STEP_CLOSE, STEP_RF_ON };

static void nvm_next(zw_ctrl_t *c);

bool zw_ctrl_nvm_busy(const zw_ctrl_t *c) { return c->nvm.state == ZW_NVM_RUNNING; }

const char *zw_nvm_state_str(zw_nvm_state_t s)
{
    switch (s) {
    case ZW_NVM_IDLE: return "idle";
    case ZW_NVM_RUNNING: return "running";
    case ZW_NVM_DONE: return "done";
    case ZW_NVM_FAILED: return "failed";
    }
    return "?";
}

void zw_ctrl_nvm_free(zw_ctrl_t *c)
{
    if (c->nvm.state == ZW_NVM_RUNNING) return;
    free(c->nvm.buf);
    c->nvm.buf = NULL;
    c->nvm.size = c->nvm.offset = 0;
    c->nvm.state = ZW_NVM_IDLE;
}

static void nvm_fail(zw_ctrl_t *c, const char *msg)
{
    if (!c->nvm.error[0]) snprintf(c->nvm.error, sizeof(c->nvm.error), "%s", msg);
    ctrl_log(c, 0, "NVM %s failed: %s%s", c->nvm.restore ? "restore" : "backup", c->nvm.error,
             c->nvm.restore && c->nvm.step == STEP_WRITE ? " (stick memory partly written: restore again)" : "");
    /* Always try to close the NVM and turn the radio back on. */
    if (c->nvm.step < STEP_CLOSE && c->nvm.step > STEP_OPEN) {
        c->nvm.step = STEP_CLOSE;
    } else if (c->nvm.step < STEP_RF_ON && c->nvm.step > STEP_RF_OFF) {
        c->nvm.step = STEP_RF_ON;
    } else {
        free(c->nvm.buf);
        c->nvm.buf = NULL;
        c->nvm.state = ZW_NVM_FAILED;
        ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "NVM %s failed", c->nvm.restore ? "restore" : "backup");
        return;
    }
    nvm_next(c);
}

static void nvm_done(void *ctx, zw_status_t st, const zw_frame_t *res, const zw_frame_t *cb)
{
    zw_ctrl_t *c = ctx;
    if (c->nvm.state != ZW_NVM_RUNNING) return;
    if (st == ZW_ERR_ABORTED) {
        /* soft reset / restart / disconnect: startup closes the NVM and turns the radio on */
        snprintf(c->nvm.error, sizeof(c->nvm.error), "aborted");
        free(c->nvm.buf);
        c->nvm.buf = NULL;
        c->nvm.state = ZW_NVM_FAILED;
        return;
    }
    bool failing = c->nvm.error[0] != 0;
    if (st != ZW_OK || !res) {
        char m[40];
        snprintf(m, sizeof(m), "serial api: %s", zw_status_str(st));
        nvm_fail(c, m);
        return;
    }
    const uint8_t *p = res->payload;
    switch (c->nvm.step) {
    case STEP_RF_OFF:
        if (res->len < 1 || !p[0]) return nvm_fail(c, "could not turn the radio off");
        c->nvm.step = STEP_OPEN;
        break;
    case STEP_OPEN: {
        if (res->len < 4 || p[0] != NVM_STATUS_OK) return nvm_fail(c, "open refused");
        uint32_t size = (uint32_t)p[2] << 8 | p[3];
        if (size == 0) size = NVM_MAX_SIZE; /* 0 means 64 KiB */
        if (c->nvm.restore) {
            if (size != c->nvm.size) {
                char m[48];
                snprintf(m, sizeof(m), "backup is %lu bytes, stick has %lu", (unsigned long)c->nvm.size,
                         (unsigned long)size);
                c->nvm.step = STEP_READ; /* it is open: the failure path closes it */
                return nvm_fail(c, m);
            }
            c->nvm.offset = 0;
            c->nvm.step = STEP_WRITE;
            break;
        }
        c->nvm.buf = big_alloc(size);
        if (!c->nvm.buf) {
            c->nvm.step = STEP_CLOSE; /* close first, then report */
            snprintf(c->nvm.error, sizeof(c->nvm.error), "out of memory (%lu bytes)", (unsigned long)size);
            nvm_next(c);
            return;
        }
        c->nvm.size = size;
        c->nvm.offset = 0;
        c->nvm.step = STEP_READ;
        break;
    }
    case STEP_READ: {
        if (res->len < 4 || (p[0] != NVM_STATUS_OK && p[0] != NVM_STATUS_EOF)) {
            char m[40];
            snprintf(m, sizeof(m), "read error, status %u", res->len ? p[0] : 0);
            return nvm_fail(c, m);
        }
        uint32_t off = (uint32_t)p[2] << 8 | p[3];
        uint32_t n = p[1];
        if (n > (uint32_t)res->len - 4) n = (uint32_t)res->len - 4;
        if (off != c->nvm.offset || off + n > c->nvm.size) return nvm_fail(c, "read returned wrong offset");
        memcpy(c->nvm.buf + off, p + 4, n);
        c->nvm.offset += n;
        if (p[0] == NVM_STATUS_EOF || c->nvm.offset >= c->nvm.size) {
            c->nvm.size = c->nvm.offset;
            c->nvm.step = STEP_CLOSE;
        } else if (n == 0) {
            return nvm_fail(c, "read returned no data");
        }
        break;
    }
    case STEP_WRITE: {
        if (res->len < 1 || (p[0] != NVM_STATUS_OK && p[0] != NVM_STATUS_EOF)) {
            char m[40];
            snprintf(m, sizeof(m), "write error, status %u", res->len ? p[0] : 0);
            return nvm_fail(c, m);
        }
        uint32_t left = c->nvm.size - c->nvm.offset;
        c->nvm.offset += left < NVM_WRITE_CHUNK ? left : NVM_WRITE_CHUNK;
        if (c->nvm.offset >= c->nvm.size) c->nvm.step = STEP_CLOSE;
        break;
    }
    case STEP_CLOSE:
        if (res->len < 1 || p[0] != NVM_STATUS_OK) ctrl_log(c, 0, "NVM close returned status %u", res->len ? p[0] : 0);
        if (c->nvm.restore && !failing) {
            /* the stick reads its new memory only at boot: reset it, it comes back with radio on */
            free(c->nvm.buf);
            c->nvm.buf = NULL;
            c->nvm.state = ZW_NVM_DONE;
            ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "NVM restore done (%lu bytes): restarting the controller",
                      (unsigned long)c->nvm.size);
            ctrl_restart_fresh(c);
            return;
        }
        c->nvm.step = STEP_RF_ON;
        break;
    case STEP_RF_ON:
        if (res->len < 1 || !p[0]) ctrl_log(c, 0, "NVM backup: turning the radio back on failed");
        if (failing) {
            free(c->nvm.buf);
            c->nvm.buf = NULL;
            c->nvm.state = ZW_NVM_FAILED;
        } else {
            c->nvm.state = ZW_NVM_DONE;
            if (!c->nvm.restore) c->nvm.backups++;
        }
        ctrl_emit(c, ZW_EVT_CTRL_STATE, 0, NULL, "NVM %s %s (%lu bytes)", c->nvm.restore ? "restore" : "backup",
                  zw_nvm_state_str(c->nvm.state), (unsigned long)c->nvm.size);
        return;
    }
    nvm_next(c);
    (void)cb;
}

static void nvm_next(zw_ctrl_t *c)
{
    zw_request_t req;
    switch (c->nvm.step) {
    case STEP_RF_OFF:
    case STEP_RF_ON:
        zw_request_init(&req, FUNC_SET_RF_RECEIVE_MODE);
        req.payload[0] = c->nvm.step == STEP_RF_ON;
        req.len = 1;
        break;
    case STEP_OPEN:
    case STEP_CLOSE:
        zw_request_init(&req, FUNC_NVM_BACKUP_RESTORE);
        req.payload[0] = c->nvm.step == STEP_OPEN ? NVM_OP_OPEN : NVM_OP_CLOSE;
        req.len = 1;
        break;
    case STEP_WRITE: {
        uint32_t left = c->nvm.size - c->nvm.offset;
        uint8_t n = (uint8_t)(left < NVM_WRITE_CHUNK ? left : NVM_WRITE_CHUNK);
        zw_request_init(&req, FUNC_NVM_BACKUP_RESTORE);
        req.payload[0] = NVM_OP_WRITE;
        req.payload[1] = n;
        req.payload[2] = (uint8_t)(c->nvm.offset >> 8);
        req.payload[3] = (uint8_t)c->nvm.offset;
        memcpy(req.payload + 4, c->nvm.buf + c->nvm.offset, n);
        req.len = (uint8_t)(4 + n);
        break;
    }
    default: { /* STEP_READ */
        uint32_t left = c->nvm.size - c->nvm.offset;
        zw_request_init(&req, FUNC_NVM_BACKUP_RESTORE);
        req.payload[0] = NVM_OP_READ;
        req.payload[1] = (uint8_t)(left < NVM_CHUNK ? left : NVM_CHUNK);
        req.payload[2] = (uint8_t)(c->nvm.offset >> 8);
        req.payload[3] = (uint8_t)c->nvm.offset;
        req.len = 4;
        break;
    }
    }
    req.done = nvm_done;
    req.ctx = c;
    if (ctrl_submit(c, &req) != ZW_OK) {
        /* queue full: should not happen as node traffic is paused */
        free(c->nvm.buf);
        c->nvm.buf = NULL;
        snprintf(c->nvm.error, sizeof(c->nvm.error), "serial api queue full");
        c->nvm.state = ZW_NVM_FAILED;
    }
}

zw_status_t zw_ctrl_nvm_backup(zw_ctrl_t *c)
{
    if (c->state != ZW_CTRL_READY || c->incl_state != ZW_INCL_IDLE || c->nvm.state == ZW_NVM_RUNNING) {
        return ZW_ERR_INVALID;
    }
    if (!ctrl_func_supported(c, FUNC_NVM_BACKUP_RESTORE) || !ctrl_func_supported(c, FUNC_SET_RF_RECEIVE_MODE)) {
        return ZW_ERR_INVALID;
    }
    zw_ctrl_nvm_free(c);
    memset(c->nvm.error, 0, sizeof(c->nvm.error));
    c->nvm.restore = 0;
    c->nvm.state = ZW_NVM_RUNNING;
    c->nvm.step = STEP_RF_OFF;
    c->nvm.home_id = c->info.home_id;
    ctrl_log(c, 0, "NVM backup started (radio off, node traffic paused)");
    nvm_next(c);
    return c->nvm.state == ZW_NVM_RUNNING ? ZW_OK : ZW_ERR_QUEUE_FULL;
}

zw_status_t zw_ctrl_nvm_restore(zw_ctrl_t *c, const uint8_t *data, size_t len)
{
    if (c->state != ZW_CTRL_READY || c->incl_state != ZW_INCL_IDLE || c->nvm.state == ZW_NVM_RUNNING) {
        return ZW_ERR_INVALID;
    }
    if (!ctrl_func_supported(c, FUNC_NVM_BACKUP_RESTORE) || !ctrl_func_supported(c, FUNC_SET_RF_RECEIVE_MODE)) {
        return ZW_ERR_INVALID;
    }
    if (!data || len < 64 || len > NVM_MAX_SIZE) return ZW_ERR_INVALID;
    zw_ctrl_nvm_free(c);
    c->nvm.buf = big_alloc(len);
    if (!c->nvm.buf) return ZW_ERR_INVALID;
    memcpy(c->nvm.buf, data, len);
    memset(c->nvm.error, 0, sizeof(c->nvm.error));
    c->nvm.restore = 1;
    c->nvm.size = (uint32_t)len;
    c->nvm.offset = 0;
    c->nvm.state = ZW_NVM_RUNNING;
    c->nvm.step = STEP_RF_OFF;
    ctrl_log(c, 0, "NVM restore started (%lu bytes, radio off, node traffic paused)", (unsigned long)len);
    nvm_next(c);
    return c->nvm.state == ZW_NVM_RUNNING ? ZW_OK : ZW_ERR_QUEUE_FULL;
}
