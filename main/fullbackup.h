/* One-file backup of the whole hub; see fullbackup.c and zw_fullbackup.h. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_ctrl.h"

/* Build the file (HTTP task). Returns malloc'd JSON and its download name, or NULL and *err.
 * *need = "controller_backup" when a fresh controller backup would let it go ahead.
 * *settings_only: the Z-Wave stick wasn't ready, so the file has the hub's settings only. */
char *fullbackup_build(const char **err, const char **need, bool *settings_only, char *filename, size_t fn_len);

/* What a restore did with the Z-Wave part */
typedef enum {
    FULLBACKUP_ZW_SKIPPED,  /* settings-only file, or no stick ready */
    FULLBACKUP_ZW_RELOADED, /* the stick already has that network: records reloaded, stick untouched */
    FULLBACKUP_ZW_REPLACED, /* the stick's memory written with the file's network */
} fullbackup_zw_t;

/* Check a file and restore it (HTTP task). replace_stick: allowed to write the stick when it has
 * another network (otherwise 409 and *need = "replace_stick"). Returns an HTTP status and a
 * message; *zw says what happened with Z-Wave. */
int fullbackup_restore(char *json, bool replace_stick, char *msg, size_t msg_len, const char **need,
                       fullbackup_zw_t *zw);
/* From the load_nodes hook (driver task): true if a restore in progress supplied the records. */
bool fullbackup_load_pending(zw_ctrl_t *c, uint32_t home_id);
