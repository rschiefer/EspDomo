#pragma once
#include "cJSON.h"
/* Look for a CC1101 on the hub's free pins; returns what it saw (caller frees). */
cJSON *rfprobe_run(void);
