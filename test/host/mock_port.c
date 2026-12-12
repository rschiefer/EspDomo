#include "mock_port.h"

#include <stdio.h>
#include <string.h>

#include "testing.h"

static int mock_write(void *ctx, const uint8_t *data, size_t len)
{
    mock_port_t *m = ctx;
    if (m->len + len <= sizeof(m->buf)) {
        memcpy(m->buf + m->len, data, len);
        m->len += len;
    }
    return 0;
}

void mock_port_init(mock_port_t *m, zw_port_t *port)
{
    memset(m, 0, sizeof(*m));
    port->write = mock_write;
    port->ctx = m;
}

void mock_port_clear(mock_port_t *m) { m->len = 0; }

int mock_port_equals(mock_port_t *m, const char *hex)
{
    uint8_t exp[1024];
    size_t n = hex2bin(hex, exp, sizeof(exp));
    int ok = n == m->len && memcmp(exp, m->buf, n) == 0;
    if (!ok) {
        fprintf(stderr, "  expected: %s\n  actual:  ", hex);
        mock_port_dump(m);
    }
    return ok;
}

int mock_port_count_frames(const mock_port_t *m)
{
    int n = 0;
    size_t i = 0;
    while (i < m->len) {
        if (m->buf[i] == 0x01 && i + 1 < m->len) {
            n++;
            i += (size_t)m->buf[i + 1] + 2;
        } else {
            i++;
        }
    }
    return n;
}

void mock_port_dump(const mock_port_t *m)
{
    for (size_t i = 0; i < m->len; i++) fprintf(stderr, "%02x ", m->buf[i]);
    fprintf(stderr, "\n");
}
