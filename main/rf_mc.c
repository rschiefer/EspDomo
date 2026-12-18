#include "rf_mc.h"
#include <stdlib.h>

static bool near(int w, int c) { return c > 0 && abs(w - c) * 10 <= c * 3; }

bool rf_mc_looks(int hs, int hl, int ls, int ll, int *unit)
{
    if (hs <= 0 || hl <= 0 || ls <= 0 || ll <= 0) return false;
    int u = (hs + ls) / 2;
    if (!near(hs, u) || !near(ls, u) || !near(hl, 2 * u) || !near(ll, 2 * u)) return false;
    if (unit) *unit = u;
    return true;
}

/* one row of half-bit levels -> bits; a pair of equal halves breaks the row and shifts by one */
static int row_bits(const uint8_t *h, int n, uint8_t *bits, int nb, int max)
{
    if (n < 2) return nb;
    /* line up on the pairing with fewer broken pairs */
    int bad[2] = {0, 0};
    for (int off = 0; off < 2; off++)
        for (int j = off; j + 1 < n; j += 2)
            if (h[j] == h[j + 1]) bad[off]++;
    int j = bad[1] < bad[0] ? 1 : 0;
    int start = nb;
    while (j + 1 < n && nb < max) {
        if (h[j] != h[j + 1]) {
            bits[nb++] = h[j]; /* "10" = 1, "01" = 0 */
            j += 2;
        } else {
            if (nb > start && bits[nb - 1] != 2 && nb < max) bits[nb++] = 2;
            j += 1;
        }
    }
    /* a last lone carrier half: the gap after it is the frame's end, so it was a "10" */
    if (j == n - 1 && h[j] == 1 && nb < max) bits[nb++] = 1;
    return nb;
}

int rf_mc_decode(const int16_t *p, int np, int unit, int row_gap, uint8_t *bits, int max)
{
    uint8_t h[1024];
    int nh = 0, nb = 0;
    if (unit <= 0) return 0;
    for (int i = 0; i <= np; i++) {
        bool end = i == np;
        int w = end ? 0 : abs(p[i]);
        bool hi = !end && p[i] > 0;
        if (!end && !hi && w > row_gap) end = true;
        if (end) {
            int before = nb;
            nb = row_bits(h, nh, bits, nb, max);
            if (nb > before && bits[nb - 1] != 2 && nb < max && i < np) bits[nb++] = 2;
            nh = 0;
            continue;
        }
        int k = (w + unit / 2) / unit;
        if (k < 1) k = 1;
        if (k > 2) k = 2; /* a long carrier pulse: as long as it can be */
        for (int m = 0; m < k && nh < (int)sizeof(h); m++) h[nh++] = hi;
    }
    if (nb && bits[nb - 1] == 2) nb--;
    return nb;
}
