/* Records everything the engine writes. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "zw_serialapi.h"

typedef struct {
    uint8_t buf[8192];
    size_t len;
} mock_port_t;

void mock_port_init(mock_port_t *m, zw_port_t *port);
void mock_port_clear(mock_port_t *m);
/* True if the written bytes equal hex (and clears on match when clear=1). */
int mock_port_equals(mock_port_t *m, const char *hex);
/* Count of data frames (SOF) written. */
int mock_port_count_frames(const mock_port_t *m);
void mock_port_dump(const mock_port_t *m);
