/* Random and mutated frames through every parser in frame.c (run under AddressSanitizer). */
#include <stdio.h>
#include <stdlib.h>
#include "../main/frame.h"
int main(void)
{
    uint8_t b[130], seed[64];
    uint8_t ext[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    size_t sn = build_discovery_request(seed, 1, ext);
    srand(12345);
    for (long it = 0; it < 3000000; it++) {
        size_t n = rand() % 128;
        if (it & 1) { for (size_t i = 0; i < n; i++) b[i] = rand(); }
        else { n = sn; for (size_t i = 0; i < n; i++) b[i] = seed[i]; for (int k = rand() % 4; k >= 0; k--) b[rand() % n] = rand(); n = rand() % (sn + 1); }
        mac_frame_t f; nwk_info_t w; beacon_info_t bi;
        if (!mac_parse(b, n, &f)) continue;
        if (f.payload + f.payload_len > b + n) { printf("payload past the end\n"); return 1; }
        frame_proto(&f, &w); beacon_parse(&f, &bi); mle_discovery_response(&f, &bi);
    }
    printf("fuzz ok\n");
    return 0;
}
