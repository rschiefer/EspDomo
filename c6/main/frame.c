/* IEEE 802.15.4 / Zigbee / Thread frame parsing for the survey. References: IEEE 802.15.4-2006 and
 * -2015 (MAC frame formats), Zigbee PRO (NWK header, beacon payload), RFC 6282 (6LoWPAN IPHC and
 * UDP NHC), Thread 1.x (beacon payload, MLE Discovery, MeshCoP TLVs). */
#include "frame.h"

#include <string.h>

#define MLE_PORT 19788

static void rev8(uint8_t *dst, const uint8_t *src)
{
    for (int i = 0; i < 8; i++) dst[i] = src[7 - i];
}

bool mac_parse(const uint8_t *b, size_t len, mac_frame_t *f)
{
    memset(f, 0, sizeof(*f));
    f->dst_pan = f->src_pan = 0xffff;
    if (len < 5) return false;
    uint16_t fc = b[0] | b[1] << 8;
    f->type = fc & 7;
    f->secured = fc >> 3 & 1;
    f->ack_req = fc >> 5 & 1;
    f->pan_comp = fc >> 6 & 1;
    bool seq_suppressed = fc >> 8 & 1, ie_present = fc >> 9 & 1;
    f->dst_mode = fc >> 10 & 3;
    f->version = fc >> 12 & 3;
    f->src_mode = fc >> 14 & 3;
    if (f->dst_mode == 1 || f->src_mode == 1) return false;
    size_t end = len - 2, p = 2;
    if (f->version < 2) seq_suppressed = false, ie_present = false;
    if (!seq_suppressed) {
        if (p >= end) return false;
        f->seq = b[p++];
    }
    bool dpan, span;
    if (f->version < 2) {
        dpan = f->dst_mode != 0;
        span = f->src_mode != 0 && !f->pan_comp;
    } else { /* 802.15.4-2015 table 7-2 */
        bool d = f->dst_mode != 0, s = f->src_mode != 0;
        if (!d && !s) dpan = f->pan_comp, span = false;
        else if (d && !s) dpan = !f->pan_comp, span = false;
        else if (!d && s) dpan = false, span = !f->pan_comp;
        else if (f->dst_mode == 3 && f->src_mode == 3) dpan = !f->pan_comp, span = false;
        else dpan = true, span = !f->pan_comp;
    }
    if (dpan) {
        if (p + 2 > end) return false;
        f->dst_pan = b[p] | b[p + 1] << 8;
        p += 2;
    }
    if (f->dst_mode == 2) {
        if (p + 2 > end) return false;
        f->dst_short = b[p] | b[p + 1] << 8;
        p += 2;
    } else if (f->dst_mode == 3) {
        if (p + 8 > end) return false;
        rev8(f->dst_ext, b + p);
        p += 8;
    }
    if (span) {
        if (p + 2 > end) return false;
        f->src_pan = b[p] | b[p + 1] << 8;
        p += 2;
    } else if (f->src_mode) {
        f->src_pan = f->dst_pan; /* compressed: the same PAN */
    }
    if (f->src_mode == 2) {
        if (p + 2 > end) return false;
        f->src_short = b[p] | b[p + 1] << 8;
        p += 2;
    } else if (f->src_mode == 3) {
        if (p + 8 > end) return false;
        rev8(f->src_ext, b + p);
        p += 8;
    }
    size_t mic = 0;
    if (f->secured) {
        if (p >= end) return false;
        uint8_t sc = b[p++];
        uint8_t level = sc & 7, kid = sc >> 3 & 3;
        bool fc_suppressed = f->version >= 2 && (sc >> 5 & 1);
        if (!fc_suppressed) p += 4;
        p += kid == 0 ? 0 : kid == 1 ? 1 : kid == 2 ? 5 : 9;
        mic = (level & 3) == 1 ? 4 : (level & 3) == 2 ? 8 : (level & 3) == 3 ? 16 : 0;
        if (p > end) return false;
    }
    if (ie_present) { /* header IEs, up to a termination IE */
        while (p + 2 <= end) {
            uint16_t d = b[p] | b[p + 1] << 8;
            size_t l = d & 0x7f;
            uint8_t id = d >> 7 & 0xff;
            p += 2 + l;
            if (id == 0x7e || id == 0x7f) break;
        }
        if (p > end) return false;
    }
    f->payload = b + p;
    f->payload_len = end - p >= mic ? end - p - mic : 0;
    return true;
}

static bool nwk_parse(const uint8_t *p, size_t n, nwk_info_t *w)
{
    memset(w, 0, sizeof(*w));
    if (n < 8) return false;
    uint16_t fc = p[0] | p[1] << 8;
    w->frame_type = fc & 3;
    w->version = fc >> 2 & 0xf;
    if (w->frame_type > 1 || (w->version != 2 && w->version != 3)) return false;
    if ((fc >> 6 & 3) == 3) return false; /* discover route: 0 or 1 only */
    w->secured = fc >> 9 & 1;
    w->dst = p[2] | p[3] << 8;
    w->src = p[4] | p[5] << 8;
    size_t q = 8;
    if (fc >> 11 & 1) q += 8;
    if (fc >> 12 & 1) {
        if (q + 8 > n) return false;
        rev8(w->src_ieee, p + q);
        w->has_src_ieee = true;
    }
    w->ok = true;
    return true;
}

static bool sixlowpan(uint8_t d)
{
    return (d & 0xe0) == 0x60 || d == 0x41 || (d & 0xc0) == 0x80 || (d & 0xf8) == 0xc0 || (d & 0xf8) == 0xe0;
}

uint8_t frame_proto(const mac_frame_t *f, nwk_info_t *nwk)
{
    if (nwk) memset(nwk, 0, sizeof(*nwk));
    switch (f->type) {
    case F_BEACON: {
        beacon_info_t b;
        return beacon_parse(f, &b) ? b.proto : P_OTHER;
    }
    case F_DATA:
        if (f->secured) return P_THREAD; /* Zigbee never uses MAC security; Thread always does for data */
        if (!f->payload_len) return P_UNKNOWN;
        {
            nwk_info_t w;
            if (nwk_parse(f->payload, f->payload_len, &w)) {
                if (nwk) *nwk = w;
                return P_ZIGBEE;
            }
        }
        if (sixlowpan(f->payload[0])) return P_THREAD; /* MLE (Advertisements, Discovery) is MAC-unsecured */
        return P_OTHER;
    case F_CMD:
        if (f->secured) return P_THREAD;
        return P_UNKNOWN; /* beacon / data requests: anyone */
    default:
        return P_UNKNOWN;
    }
}

bool beacon_parse(const mac_frame_t *f, beacon_info_t *b)
{
    memset(b, 0, sizeof(*b));
    if (f->type != F_BEACON || f->payload_len < 4) return false;
    const uint8_t *p = f->payload;
    size_t n = f->payload_len, q = 0;
    uint16_t sf = p[0] | p[1] << 8;
    b->permit_join = sf >> 15 & 1;
    q = 2;
    uint8_t gts = p[q++];
    if (gts & 7) q += 1 + 3 * (gts & 7);
    if (q >= n) return false;
    uint8_t pa = p[q++];
    q += 2 * (pa & 7) + 8 * (pa >> 4 & 7);
    if (q >= n) {
        b->proto = P_OTHER;
        return true;
    }
    const uint8_t *bp = p + q;
    size_t bn = n - q;
    if (bp[0] == 0x00 && bn >= 11) {
        b->proto = P_ZIGBEE;
        b->stack_profile = bp[1] & 0xf;
        b->zb_version = bp[1] >> 4;
        b->router_cap = bp[2] >> 2 & 1;
        b->depth = bp[2] >> 3 & 0xf;
        b->end_device_cap = bp[2] >> 7 & 1;
        rev8(b->epid, bp + 3);
        b->has_epid = true;
    } else if (bp[0] == 0x03 && bn >= 26) {
        b->proto = P_THREAD;
        b->permit_join = bp[1] & 1;
        memcpy(b->name, bp + 2, 16);
        b->name[16] = 0;
        memcpy(b->epid, bp + 18, 8);
        b->has_epid = true;
    } else {
        b->proto = P_OTHER;
    }
    return true;
}

/* 6LoWPAN IPHC + UDP NHC (RFC 6282) up to the UDP payload; returns it if the UDP port is MLE's */
static const uint8_t *udp_mle_payload(const uint8_t *p, size_t n, size_t *out_len)
{
    if (n < 2 || (p[0] & 0xe0) != 0x60) return NULL;
    uint8_t b0 = p[0], b1 = p[1];
    size_t q = 2;
    static const uint8_t TF[4] = {4, 3, 1, 0};
    bool nh_inline = !(b0 >> 2 & 1);
    uint8_t nh = 0;
    q += TF[b0 >> 3 & 3];
    if (nh_inline) {
        if (q >= n) return NULL;
        nh = p[q++];
    }
    if ((b0 & 3) == 0) q++;    /* hop limit inline */
    if (b1 >> 7 & 1) q++;      /* context identifiers */
    static const uint8_t AM[4] = {16, 8, 2, 0};
    uint8_t sam = b1 >> 4 & 3, dam = b1 & 3;
    bool sac = b1 >> 6 & 1, m = b1 >> 3 & 1, dac = b1 >> 2 & 1;
    q += sac ? (sam == 0 ? 0 : AM[sam]) : AM[sam];
    if (!m) q += dac ? (dam == 0 ? 0 : AM[dam]) : AM[dam];
    else if (!dac) {
        static const uint8_t MM[4] = {16, 6, 4, 1};
        q += MM[dam];
    } else q += 6;
    if (q > n) return NULL;
    uint16_t sport, dport;
    if (nh_inline) {
        if (nh != 17 || q + 8 > n) return NULL;
        sport = p[q] << 8 | p[q + 1];
        dport = p[q + 2] << 8 | p[q + 3];
        q += 8;
    } else {
        if (q >= n || (p[q] & 0xf8) != 0xf0) return NULL;
        uint8_t u = p[q++];
        switch (u & 3) {
        case 0:
            if (q + 4 > n) return NULL;
            sport = p[q] << 8 | p[q + 1], dport = p[q + 2] << 8 | p[q + 3], q += 4;
            break;
        case 1:
            if (q + 3 > n) return NULL;
            sport = p[q] << 8 | p[q + 1], dport = 0xf000 | p[q + 2], q += 3;
            break;
        case 2:
            if (q + 3 > n) return NULL;
            sport = 0xf000 | p[q], dport = p[q + 1] << 8 | p[q + 2], q += 3;
            break;
        default:
            if (q + 1 > n) return NULL;
            sport = 0xf0b0 | p[q] >> 4, dport = 0xf0b0 | (p[q] & 0xf), q += 1;
            break;
        }
        if (!(u >> 2 & 1)) q += 2; /* checksum inline */
    }
    if (q > n || (sport != MLE_PORT && dport != MLE_PORT)) return NULL;
    *out_len = n - q;
    return p + q;
}

bool mle_discovery_response(const mac_frame_t *f, beacon_info_t *b)
{
    memset(b, 0, sizeof(*b));
    if (f->type != F_DATA || f->secured) return false;
    size_t n;
    const uint8_t *m = udp_mle_payload(f->payload, f->payload_len, &n);
    if (!m || n < 2 || m[0] != 0xff || m[1] != 17) return false; /* unsecured MLE, Discovery Response */
    b->proto = P_THREAD;
    for (size_t q = 2; q + 2 <= n;) {
        uint8_t t = m[q], l = m[q + 1];
        if (q + 2 + l > n) break;
        if (t == 26) { /* Discovery TLV: MeshCoP sub-TLVs */
            const uint8_t *s = m + q + 2;
            for (size_t r = 0; r + 2 <= l;) {
                uint8_t st = s[r], sl = s[r + 1];
                if (r + 2 + sl > l) break;
                const uint8_t *v = s + r + 2;
                if (st == 2 && sl == 8) memcpy(b->epid, v, 8), b->has_epid = true;
                else if (st == 3 && sl <= 16) memcpy(b->name, v, sl), b->name[sl] = 0;
                else if (st == 8) for (int i = 0; i < sl; i++) b->permit_join |= v[i] != 0; /* steering data */
                r += 2 + sl;
            }
        }
        q += 2 + l;
    }
    return true;
}

size_t build_beacon_request(uint8_t *o, uint8_t seq)
{
    /* MAC command, no security, dst short 0xffff on PAN 0xffff, no source */
    o[0] = 0x03, o[1] = 0x08, o[2] = seq;
    o[3] = 0xff, o[4] = 0xff, o[5] = 0xff, o[6] = 0xff;
    o[7] = 0x07; /* beacon request */
    o[8] = o[9] = 0;
    return 10;
}

static uint32_t sum16(uint32_t s, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i + 1 < n; i += 2) s += p[i] << 8 | p[i + 1];
    if (n & 1) s += p[n - 1] << 8;
    return s;
}

size_t build_discovery_request(uint8_t *o, uint8_t seq, const uint8_t ext[8])
{
    size_t q = 0;
    /* data frame, PAN ID compression, dst short, version 2006, src extended */
    o[q++] = 0x41, o[q++] = 0xd8, o[q++] = seq;
    o[q++] = 0xff, o[q++] = 0xff; /* dst PAN */
    o[q++] = 0xff, o[q++] = 0xff; /* dst broadcast */
    for (int i = 7; i >= 0; i--) o[q++] = ext[i];
    /* IPHC: TF elided, next header inline (UDP), hop limit 255 (MLE needs it); src from the MAC
     * address, dst ff02::1. (Inline UDP rather than compressed: 0x7f, the first byte with both,
     * is also RFC 4944's ESC dispatch, which some 6LoWPAN stacks read that way.) */
    o[q++] = 0x7b, o[q++] = 0x3b, o[q++] = 17, o[q++] = 0x01;
    size_t udp = q;
    o[q++] = MLE_PORT >> 8, o[q++] = MLE_PORT & 0xff, o[q++] = MLE_PORT >> 8, o[q++] = MLE_PORT & 0xff;
    size_t ulen_at = q;
    q += 2;
    size_t ck = q;
    q += 2;
    size_t mle = q;
    o[q++] = 0xff;               /* no MLE security */
    o[q++] = 16;                 /* Discovery Request */
    o[q++] = 26, o[q++] = 4;     /* Discovery TLV */
    o[q++] = 128, o[q++] = 2;    /* Discovery Request: Thread version 4 (1.3), not a joiner */
    o[q++] = 0x40, o[q++] = 0x00;
    size_t mle_len = q - mle, ulen = 8 + mle_len;
    o[ulen_at] = ulen >> 8, o[ulen_at + 1] = ulen & 0xff;
    /* UDP checksum over the IPv6 pseudo header */
    uint8_t src[16] = {0xfe, 0x80}, dst[16] = {0xff, 0x02};
    memcpy(src + 8, ext, 8);
    src[8] ^= 0x02;
    dst[15] = 1;
    uint32_t s = sum16(0, src, 16);
    s = sum16(s, dst, 16);
    s += ulen + 17;
    uint8_t uh[8] = {MLE_PORT >> 8, MLE_PORT & 0xff, MLE_PORT >> 8, MLE_PORT & 0xff, ulen >> 8, ulen & 0xff, 0, 0};
    s = sum16(s, uh, 8);
    s = sum16(s, o + mle, mle_len);
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    uint16_t c = ~s & 0xffff;
    if (!c) c = 0xffff;
    o[ck] = c >> 8, o[ck + 1] = c & 0xff;
    (void)udp;
    o[q++] = 0, o[q++] = 0; /* FCS */
    return q;
}
