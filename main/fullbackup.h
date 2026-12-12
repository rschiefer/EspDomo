/* One-file backup of the whole hub; see fullbackup.c and zw_fullbackup.h. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_ctrl.h"

/* Build the file (HTTP task). Returns malloc'd JSON and its download name, or NULL and *err. */
char *fullbackup_build(const char **err, char *filename, size_t fn_len);
/* Check a file and start restoring it (HTTP task). Returns an HTTP status and a message. */
int fullbackup_restore(char *json, char *msg, size_t msg_len);
/* From the load_nodes hook (driver task): true if a restore in progress supplied the records. */
bool fullbackup_load_pending(zw_ctrl_t *c, uint32_t home_id);
