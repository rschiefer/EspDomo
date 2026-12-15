/* Host helper for test_frame.py: "parse <hex>" prints what frame.c makes of a frame (JSON);
 * "beacon_req" / "discovery_req <ext hex>" print the frames it builds (hex, FCS included). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../main/frame.h"

static size_t unhex(const char *s, uint8_t *o) { size_t n = 0; while (s[0] && s[1]) { sscanf(s, "%2hhx", &o[n++]); s += 2; } return n; }
static void phex(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", b[i]); }

int main(int argc, char **argv)
{
    uint8_t b[256], o[256];
    if (argc == 3 && !strcmp(argv[1], "parse")) {
        size_t n = unhex(argv[2], b);
        mac_frame_t f;
        if (!mac_parse(b, n, &f)) { printf("{\"ok\":false}\n"); return 0; }
        nwk_info_t w;
        int proto = frame_proto(&f, &w);
        printf("{\"ok\":true,\"type\":%d,\"secured\":%s,\"proto\":%d,\"dst_pan\":%d,\"src_pan\":%d,\"src_short\":%d,\"src_ext\":\"",
               f.type, f.secured ? "true" : "false", proto, f.dst_pan, f.src_pan, f.src_short);
        phex(f.src_ext, 8);
        printf("\",\"payload\":\""); phex(f.payload, f.payload_len); printf("\"");
        if (w.ok) { printf(",\"nwk_src\":%d,\"nwk_ieee\":\"", w.src); if (w.has_src_ieee) phex(w.src_ieee, 8); printf("\""); }
        beacon_info_t bi;
        if (beacon_parse(&f, &bi) || mle_discovery_response(&f, &bi)) {
            printf(",\"info\":{\"proto\":%d,\"permit\":%s,\"profile\":%d,\"router_cap\":%s,\"depth\":%d,\"name\":\"%s\",\"epid\":\"",
                   bi.proto, bi.permit_join ? "true" : "false", bi.stack_profile, bi.router_cap ? "true" : "false", bi.depth, bi.name);
            if (bi.has_epid) phex(bi.epid, 8);
            printf("\"}");
        }
        printf("}\n");
    } else if (argc == 2 && !strcmp(argv[1], "beacon_req")) {
        phex(o, build_beacon_request(o, 7)); printf("\n");
    } else if (argc == 3 && !strcmp(argv[1], "discovery_req")) {
        unhex(argv[2], b);
        phex(o, build_discovery_request(o, 9, b)); printf("\n");
    } else return 2;
    return 0;
}
