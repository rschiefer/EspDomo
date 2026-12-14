/*
 * Long-term statistics on flash (hub_stats.h lines in /data/stat_h_<n>.txt and stat_d_<n>.txt).
 * Driver task only, like the statistics themselves.
 */
#pragma once

#include "hub_stats.h"

/* Reads the saved files back into s (after the storage partition is mounted). */
void stats_load(hub_stats_t *s);
/* Appends the hours and days finished since the last call. */
void stats_flush(hub_stats_t *s);
