/*
 * History on flash: the records of hub_history.h appended to text files in the storage
 * partition (/data/hist_<n>.txt, HIST_FILES of up to HIST_FILE_BYTES; the oldest is deleted
 * when a new one starts). Driver task only, like the history itself.
 */
#pragma once

#include "hub_history.h"

/* Reads the saved files back into h (after the storage partition is mounted). */
void history_load(hub_history_t *h);
/* Appends what is new since the last call. */
void history_flush(hub_history_t *h);
