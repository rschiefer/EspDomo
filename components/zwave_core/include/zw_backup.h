/*
 * When to make an automatic controller (NVM) backup, kept apart from the flash I/O so the
 * host tests can run it.
 *
 * A backup starts when the device list differs from the one in the newest saved backup and
 * has been stable for ZW_BACKUP_STABLE_MS (no add/remove, interview or heal running), at most
 * once per ZW_BACKUP_RETRY_MS. A finished backup is handed to the platform to save; a save
 * that fails is reported back, so the next attempt happens instead of never.
 *
 * All calls run in the controller (driver) task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "zw_ctrl.h"

#define ZW_BACKUP_STABLE_MS (5u * 60 * 1000)
#define ZW_BACKUP_RETRY_MS  (30u * 60 * 1000)
#define ZW_BACKUP_HOLD_MS   (2u * 60 * 1000) /* after user activity: radio-off time would be in their way */

typedef struct {
    uint32_t seen;               /* c->nvm.backups already handled */
    uint32_t last_key, stable_since;
    uint32_t retry_at, hold_until;
    bool retry_wait, hold, topo_init, auto_running;
    uint32_t topo_base;          /* c->topology_changes covered by the newest saved or queued backup */
    uint32_t queued_sig;         /* copy handed to the platform, maybe not on flash yet (0 = none) */
    uint32_t queued_topo_prev;   /* topo_base before that copy was queued */
    uint32_t saved_sig;          /* newest backup on flash (0 = none); the platform keeps it current */
} zw_backup_policy_t;

typedef enum {
    ZW_BACKUP_NOTHING,
    ZW_BACKUP_SAVE,     /* c->nvm.buf holds a finished backup: copy it, queue it, call zw_backup_queued() */
    ZW_BACKUP_STARTED,  /* an automatic backup was started */
    ZW_BACKUP_FAILED,   /* the running automatic backup failed (c->nvm.error says why) */
} zw_backup_step_t;

/* Order-independent hash of the home id and node ids (never 0). */
uint32_t zw_backup_signature(const zw_ctrl_t *c);
/* About once a second. For ZW_BACKUP_SAVE, *automatic says who started that backup. */
zw_backup_step_t zw_backup_tick(zw_backup_policy_t *p, zw_ctrl_t *c, uint32_t now, bool *automatic);
/* After ZW_BACKUP_SAVE: queued = the copy is on its way to flash. Frees an automatic backup's
 * buffer either way (no "download" offer in the UI for it). */
void zw_backup_queued(zw_backup_policy_t *p, zw_ctrl_t *c, uint32_t sig, bool automatic, bool queued);
/* The platform finished writing the copy with this signature. */
void zw_backup_save_result(zw_backup_policy_t *p, uint32_t sig, bool ok);
/* The user is doing something (e.g. a web UI action): no automatic backup for a while. */
void zw_backup_hold(zw_backup_policy_t *p, uint32_t now);
