/*
 * Z-Wave Security 2, written from the Z-Wave specification (SDS13783, "Security 2 Command
 * Class") with Z-Wave JS (MIT) as the behavioural reference for the details the spec leaves
 * open (key derivation constants and the order of inputs are the spec's).
 */
#include "zw_s2.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const uint8_t C_PRK = 0x33, C_TE = 0x88, C_NK = 0x55, C_NONCE = 0x26, C_EI = 0x88;

void zw_s2_init(zw_s2_t *s, const uint8_t entropy[32])
{
    memset(s, 0, sizeof(*s));
    zw_drbg_init(&s->rng, entropy, NULL, 0);
}

void zw_s2_set_network(zw_s2_t *s, uint32_t home_id, uint16_t own_id)
{
    if (s->home_id != home_id || s->own_id != own_id) {
        /* another network: no SPAN carries over */
        for (int i = 0; i < ZW_S2_PEERS; i++) memset(&s->peers[i], 0, sizeof(s->peers[i]));
        zw_s2_clear_temp(s);
    }
    s->home_id = home_id;
    s->own_id = own_id;
}

void zw_s2_reseed(zw_s2_t *s, const uint8_t entropy[32]) { zw_drbg_update(&s->rng, entropy); }

void zw_s2_random(zw_s2_t *s, uint8_t *out, size_t len) { zw_drbg_generate(&s->rng, out, len); }

/* CKDF expand: T1 = CMAC(k, c||1), Tn = CMAC(k, Tn-1||c||n) with a 15-byte constant c */
static void ckdf_expand(const uint8_t prk[16], uint8_t constant, uint8_t *t, int n)
{
    uint8_t buf[32];
    for (int i = 1; i <= n; i++) {
        size_t k = 0;
        if (i > 1) memcpy(buf, t + (i - 2) * 16, 16), k = 16;
        memset(buf + k, constant, 15);
        buf[k + 15] = (uint8_t)i;
        zw_cmac(prk, buf, k + 16, t + (i - 1) * 16);
    }
    zw_wipe(buf, sizeof(buf));
}

void zw_s2_set_key(zw_s2_t *s, zw_s2_slot_t slot, const uint8_t pnk[16])
{
    if (slot >= S2_KEY_COUNT) return;
    uint8_t t[64];
    ckdf_expand(pnk, C_NK, t, 3); /* T4 would be the multicast (MPAN) key: not used */
    zw_s2_key_t *k = &s->keys[slot];
    memcpy(k->ccm, t, 16);
    memcpy(k->pers, t + 16, 32);
    k->set = true;
    zw_wipe(t, sizeof(t));
    /* SPANs made with the old key are void */
    for (int i = 0; i < ZW_S2_PEERS; i++)
        if (s->peers[i].peer && s->peers[i].slot == slot) zw_s2_reset_span(s, s->peers[i].peer);
}

bool zw_s2_has_key(const zw_s2_t *s, zw_s2_slot_t slot)
{
    return slot < S2_KEY_COUNT && s->keys[slot].set;
}

static bool is_lr(uint16_t id) { return id >= 256; }

zw_s2_slot_t zw_s2_slot_for(uint16_t node_id, uint8_t class_bit)
{
    if (is_lr(node_id)) {
        return class_bit == S2_CLASS_ACCESS ? S2_KEY_LR_ACCESS : class_bit == S2_CLASS_AUTH ? S2_KEY_LR_AUTH : S2_KEY_NONE;
    }
    return class_bit == S2_CLASS_ACCESS ? S2_KEY_ACCESS
           : class_bit == S2_CLASS_AUTH ? S2_KEY_AUTH
           : class_bit == S2_CLASS_UNAUTH ? S2_KEY_UNAUTH
                                          : S2_KEY_NONE;
}

zw_s2_slot_t zw_s2_highest_slot(uint16_t node_id, uint8_t granted)
{
    static const uint8_t order[] = {S2_CLASS_ACCESS, S2_CLASS_AUTH, S2_CLASS_UNAUTH};
    for (size_t i = 0; i < sizeof(order); i++) {
        if (!(granted & order[i])) continue;
        zw_s2_slot_t sl = zw_s2_slot_for(node_id, order[i]);
        if (sl != S2_KEY_NONE) return sl;
    }
    return S2_KEY_NONE;
}

static const zw_s2_key_t *key_of(const zw_s2_t *s, zw_s2_slot_t slot, uint16_t peer)
{
    if (slot == S2_KEY_TEMP) return s->temp_peer && s->temp_peer == peer ? &s->temp : NULL;
    if (slot >= S2_KEY_COUNT || !s->keys[slot].set) return NULL;
    return &s->keys[slot];
}

static zw_s2_peer_t *peer_find(zw_s2_t *s, uint16_t peer);

void zw_s2_set_temp(zw_s2_t *s, uint16_t peer, const uint8_t secret[32], const uint8_t pub_ctrl[32],
                    const uint8_t pub_node[32])
{
    uint8_t m[96], prk[16], c[16], t[48];
    memcpy(m, secret, 32);
    memcpy(m + 32, pub_ctrl, 32);
    memcpy(m + 64, pub_node, 32);
    memset(c, C_PRK, 16);
    zw_cmac(c, m, sizeof(m), prk);
    ckdf_expand(prk, C_TE, t, 3);
    memcpy(s->temp.ccm, t, 16);
    memcpy(s->temp.pers, t + 16, 32);
    s->temp.set = true;
    s->temp_peer = peer;
    zw_wipe(m, sizeof(m));
    zw_wipe(prk, sizeof(prk));
    zw_wipe(t, sizeof(t));
    /* a SPAN under another key is no use; an EI exchange in progress is (it has no key yet):
     * the joining device's first encrypted frame may already be waiting to be read */
    zw_s2_peer_t *p = peer_find(s, peer);
    if (p && p->state == SPAN_READY) zw_s2_reset_span(s, peer);
}

void zw_s2_clear_temp(zw_s2_t *s)
{
    if (s->temp_peer) zw_s2_reset_span(s, s->temp_peer);
    zw_wipe(&s->temp, sizeof(s->temp));
    s->temp_peer = 0;
}

/* ---- the peer table ---- */

static zw_s2_peer_t *peer_find(zw_s2_t *s, uint16_t peer)
{
    for (int i = 0; i < ZW_S2_PEERS; i++)
        if (s->peers[i].peer == peer) return &s->peers[i];
    return NULL;
}

static zw_s2_peer_t *peer_get(zw_s2_t *s, uint16_t peer)
{
    zw_s2_peer_t *p = peer_find(s, peer);
    if (!p) {
        /* a free entry, or the least recently used one */
        p = &s->peers[0];
        for (int i = 0; i < ZW_S2_PEERS; i++) {
            if (!s->peers[i].peer) {
                p = &s->peers[i];
                break;
            }
            if ((int32_t)(s->peers[i].used - p->used) < 0) p = &s->peers[i];
        }
        zw_wipe(p, sizeof(*p));
        p->peer = peer;
        uint8_t r;
        zw_drbg_generate(&s->rng, &r, 1);
        p->own_seq = r;
    }
    p->used = ++s->tick;
    return p;
}

void zw_s2_reset_span(zw_s2_t *s, uint16_t peer)
{
    zw_s2_peer_t *p = peer_find(s, peer);
    if (!p) return;
    p->state = SPAN_NONE;
    p->slot = S2_KEY_NONE;
    zw_wipe(&p->span, sizeof(p->span));
    zw_wipe(p->ei, sizeof(p->ei));
    p->peer_seq_set = false;
}

bool zw_s2_span_ready(zw_s2_t *s, uint16_t peer)
{
    zw_s2_peer_t *p = peer_find(s, peer);
    return p && p->state == SPAN_READY;
}

zw_s2_slot_t zw_s2_span_slot(zw_s2_t *s, uint16_t peer)
{
    zw_s2_peer_t *p = peer_find(s, peer);
    return p && p->state == SPAN_READY ? (zw_s2_slot_t)p->slot : S2_KEY_NONE;
}

static uint8_t next_seq(zw_s2_peer_t *p) { return ++p->own_seq; }

/* MEI from both entropy inputs, then the SPAN generator seeded with it and the key's string */
static void span_init(zw_drbg_t *d, const uint8_t sender_ei[16], const uint8_t receiver_ei[16],
                      const zw_s2_key_t *k)
{
    uint8_t m[32], c[16], prk[16], mei[32], buf[32];
    memcpy(m, sender_ei, 16);
    memcpy(m + 16, receiver_ei, 16);
    memset(c, C_NONCE, 16);
    zw_cmac(c, m, 32, prk);
    memset(buf, C_EI, 15);
    buf[15] = 0x00;
    memset(buf + 16, C_EI, 15);
    buf[31] = 0x01;
    zw_cmac(prk, buf, 32, mei);
    memcpy(buf, mei, 16);
    memset(buf + 16, C_EI, 15);
    buf[31] = 0x02;
    zw_cmac(prk, buf, 32, mei + 16);
    zw_drbg_init(d, mei, k->pers, 32);
    zw_wipe(prk, sizeof(prk));
    zw_wipe(mei, sizeof(mei));
}

size_t zw_s2_nonce_get(zw_s2_t *s, uint16_t peer, uint8_t *out, size_t max)
{
    if (max < 3) return 0;
    zw_s2_peer_t *p = peer_get(s, peer);
    out[0] = CC_SECURITY_2;
    out[1] = S2_NONCE_GET;
    out[2] = next_seq(p);
    return 3;
}

size_t zw_s2_nonce_report(zw_s2_t *s, uint16_t peer, uint8_t *out, size_t max)
{
    if (max < 20) return 0;
    zw_s2_peer_t *p = peer_get(s, peer);
    /* several frames it sent may fail at once: one EI answers them all, or each Nonce Report
     * would undo the SPAN the peer just made from the one before */
    if (p->state != SPAN_LOCAL_EI) zw_drbg_generate(&s->rng, p->ei, 16);
    p->state = SPAN_LOCAL_EI;
    p->slot = S2_KEY_NONE;
    zw_wipe(&p->span, sizeof(p->span));
    out[0] = CC_SECURITY_2;
    out[1] = S2_NONCE_REPORT;
    out[2] = next_seq(p);
    out[3] = 0x01; /* SOS: here is our EI */
    memcpy(&out[4], p->ei, 16);
    return 20;
}

bool zw_s2_on_nonce_report(zw_s2_t *s, uint16_t peer, const uint8_t *d, size_t len)
{
    if (len < 4 || d[0] != CC_SECURITY_2 || d[1] != S2_NONCE_REPORT) return false;
    if (!(d[3] & 0x01)) return false; /* MOS only: multicast, which we don't use */
    if (len < 20) return false;
    zw_s2_peer_t *p = peer_get(s, peer);
    /* the same EI again (it answered two of our frames): our SPAN already uses it */
    if (p->state == SPAN_READY && memcmp(p->ei, d + 4, 16) == 0) return false;
    memcpy(p->ei, d + 4, 16);
    p->state = SPAN_REMOTE_EI;
    p->slot = S2_KEY_NONE;
    zw_wipe(&p->span, sizeof(p->span));
    return true;
}

static size_t put_id(uint8_t *b, uint16_t id, bool wide)
{
    if (wide) {
        b[0] = (uint8_t)(id >> 8);
        b[1] = (uint8_t)id;
        return 2;
    }
    b[0] = (uint8_t)id;
    return 1;
}

static size_t make_aad(const zw_s2_t *s, uint16_t sender, uint16_t dest, size_t total, const uint8_t *hdr,
                       size_t hlen, uint8_t *aad)
{
    bool wide = is_lr(sender) || is_lr(dest);
    size_t k = put_id(aad, sender, wide);
    k += put_id(aad + k, dest, wide);
    aad[k++] = (uint8_t)(s->home_id >> 24);
    aad[k++] = (uint8_t)(s->home_id >> 16);
    aad[k++] = (uint8_t)(s->home_id >> 8);
    aad[k++] = (uint8_t)s->home_id;
    aad[k++] = (uint8_t)(total >> 8);
    aad[k++] = (uint8_t)total;
    memcpy(aad + k, hdr, hlen);
    return k + hlen;
}

int zw_s2_encap(zw_s2_t *s, uint16_t peer, zw_s2_slot_t slot, const uint8_t *plain, size_t plen,
                uint8_t *out, size_t max)
{
    const zw_s2_key_t *key = key_of(s, slot, peer);
    if (!key) return S2_NO_KEY;
    zw_s2_peer_t *p = peer_get(s, peer);
    bool span_ext = false;
    uint8_t sender_ei[16];
    if (p->state == SPAN_READY && p->slot != slot) {
        /* the SPAN is under another key: start a new one */
        p->state = SPAN_NONE;
    }
    if (p->state == SPAN_NONE || p->state == SPAN_LOCAL_EI) return S2_NEED_NONCE;
    size_t hlen = 2 + 18 * (p->state == SPAN_REMOTE_EI);
    size_t total = 2 + hlen + plen + ZW_CCM_TAG;
    if (total > max) return S2_TOO_BIG;
    if (p->state == SPAN_REMOTE_EI) {
        zw_drbg_generate(&s->rng, sender_ei, 16);
        span_init(&p->span, sender_ei, p->ei, key);
        p->state = SPAN_READY;
        p->slot = (uint8_t)slot;
        span_ext = true;
    }
    out[0] = CC_SECURITY_2;
    out[1] = S2_MSG_ENCAP;
    out[2] = next_seq(p);
    out[3] = span_ext ? 0x01 : 0x00;
    if (span_ext) {
        out[4] = 18;
        out[5] = 0x40 | 0x01; /* critical, SPAN */
        memcpy(&out[6], sender_ei, 16);
    }
    size_t k = 2 + hlen;
    uint8_t nonce[16], aad[40];
    zw_drbg_generate(&p->span, nonce, 16);
    size_t alen = make_aad(s, s->own_id, peer, total, out + 2, hlen, aad);
    memcpy(out + k, plain, plen);
    zw_ccm_encrypt(key->ccm, nonce, aad, alen, out + k, plen, out + k + plen);
    return (int)total;
}

int zw_s2_decap(zw_s2_t *s, uint16_t peer, const uint8_t *d, size_t len, const zw_s2_slot_t *slots,
                int n_slots, uint8_t *out, size_t max, size_t *olen, zw_s2_slot_t *slot_used)
{
    if (len < 4 + ZW_CCM_TAG || d[0] != CC_SECURITY_2 || d[1] != S2_MSG_ENCAP) return S2_MALFORMED;
    uint8_t seq = d[2], flags = d[3];
    size_t off = 4;
    const uint8_t *span_ei = NULL;
    if (flags & 0x01) {
        for (;;) {
            if (off + 2 > len) return S2_MALFORMED;
            uint8_t elen = d[off], t = d[off + 1];
            if (elen < 2 || off + elen > len) return S2_MALFORMED;
            uint8_t type = t & 0x3F;
            if (type == 0x01) {
                if (elen != 18) return S2_MALFORMED;
                span_ei = d + off + 2;
            } else if (type != 0x03 && type != 0x04 && (t & 0x40)) {
                return S2_MALFORMED; /* a critical extension we don't know: discard */
            }
            off += elen;
            if (!(t & 0x80)) break;
        }
    }
    if (len < off + ZW_CCM_TAG) return S2_MALFORMED;
    size_t clen = len - off - ZW_CCM_TAG;
    if (clen > max) return S2_TOO_BIG;
    zw_s2_peer_t *p = peer_get(s, peer);
    if (p->peer_seq_set && p->peer_seq == seq) return S2_DUPLICATE;

    uint8_t aad[48];
    size_t alen = make_aad(s, peer, s->own_id, len, d + 2, off - 2, aad);
    const uint8_t *tag = d + len - ZW_CCM_TAG;
    uint8_t nonce[16];
    bool ok = false;
    zw_s2_slot_t used = S2_KEY_NONE;

    if (span_ei) {
        if (p->state != SPAN_LOCAL_EI) return S2_NO_SPAN;
        for (int i = 0; i < n_slots && !ok; i++) {
            const zw_s2_key_t *key = key_of(s, slots[i], peer);
            if (!key) continue;
            zw_drbg_t d2;
            span_init(&d2, span_ei, p->ei, key);
            zw_drbg_generate(&d2, nonce, 16);
            memcpy(out, d + off, clen);
            if (zw_ccm_decrypt(key->ccm, nonce, aad, alen, out, clen, tag)) {
                p->span = d2;
                p->state = SPAN_READY;
                p->slot = (uint8_t)slots[i];
                used = slots[i];
                ok = true;
            }
            zw_wipe(&d2, sizeof(d2));
        }
    } else {
        if (p->state != SPAN_READY) return S2_NO_SPAN;
        const zw_s2_key_t *key = key_of(s, (zw_s2_slot_t)p->slot, peer);
        if (!key) return S2_NO_SPAN;
        /* a frame or two from the peer may have been lost: look a few nonces ahead */
        zw_drbg_t d2 = p->span;
        for (int attempt = 0; attempt < 5 && !ok; attempt++) {
            zw_drbg_generate(&d2, nonce, 16);
            memcpy(out, d + off, clen);
            if (zw_ccm_decrypt(key->ccm, nonce, aad, alen, out, clen, tag)) {
                p->span = d2;
                used = (zw_s2_slot_t)p->slot;
                ok = true;
            }
        }
        zw_wipe(&d2, sizeof(d2));
    }
    if (!ok) return S2_AUTH_FAILED;
    p->peer_seq = seq;
    p->peer_seq_set = true;

    size_t start = 0;
    if (flags & 0x02) {
        /* encrypted extensions (MPAN): skipped */
        for (;;) {
            if (start + 2 > clen) return S2_MALFORMED;
            uint8_t elen = out[start], t = out[start + 1];
            if (elen < 2 || start + elen > clen) return S2_MALFORMED;
            uint8_t type = t & 0x3F;
            if (type != 0x02 && (t & 0x40)) return S2_MALFORMED;
            start += elen;
            if (!(t & 0x80)) break;
        }
        memmove(out, out + start, clen - start);
    }
    *olen = clen - start;
    if (slot_used) *slot_used = used;
    return S2_OK;
}

/* ---- DSK ---- */

void zw_dsk_to_str(const uint8_t dsk[16], char out[48])
{
    char *o = out;
    for (int i = 0; i < 8; i++) {
        o += sprintf(o, "%s%05u", i ? "-" : "", (unsigned)(dsk[2 * i] << 8 | dsk[2 * i + 1]));
    }
}

bool zw_dsk_parse(const char *s, uint8_t dsk[16])
{
    int g = 0;
    while (*s && g < 8) {
        while (*s == '-' || *s == ' ' || *s == '\t') s++;
        unsigned v = 0;
        int n = 0;
        while (n < 5 && isdigit((unsigned char)*s)) v = v * 10 + (unsigned)(*s++ - '0'), n++;
        if (n != 5 || v > 0xFFFF) return false;
        dsk[2 * g] = (uint8_t)(v >> 8);
        dsk[2 * g + 1] = (uint8_t)v;
        g++;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    return g == 8 && *s == 0;
}

uint16_t zw_dsk_pin(const uint8_t dsk[16]) { return (uint16_t)(dsk[0] << 8 | dsk[1]); }

void zw_dsk_nwi_home_id(const uint8_t dsk[16], uint8_t out[4])
{
    memcpy(out, dsk + 8, 4);
    out[0] |= 0xC0;
    out[3] &= 0xFE;
}

void zw_dsk_auth_home_id(const uint8_t dsk[16], uint8_t out[4])
{
    memcpy(out, dsk + 12, 4);
    out[0] &= 0x3F;
    out[3] |= 0x01;
}

/* ---- QR code ---- */

static bool num(const char *q, size_t at, size_t n, size_t len, unsigned *v)
{
    if (at + n > len) return false;
    unsigned x = 0;
    for (size_t i = 0; i < n; i++) x = x * 10 + (unsigned)(q[at + i] - '0');
    *v = x;
    return true;
}

bool zw_qr_parse(const char *text, zw_qr_info_t *out, const char **why)
{
    static const char *dummy;
    if (!why) why = &dummy;
    char q[256];
    size_t len = 0;
    for (const char *p = text; *p; p++) {
        if (isspace((unsigned char)*p)) continue;
        if (!isdigit((unsigned char)*p)) return *why = "a QR code has only digits", false;
        if (len + 1 >= sizeof(q)) return *why = "too long", false;
        q[len++] = *p;
    }
    q[len] = 0;
    memset(out, 0, sizeof(*out));
    if (len < 2 || q[0] != '9' || q[1] != '0') return *why = "a Z-Wave QR code starts with 90", false;
    if (len < 52) return *why = "too short", false;
    unsigned v, sum;
    num(q, 2, 2, len, &v);
    if (v > 1) return *why = "unknown QR code version", false;
    out->smart_start = v == 1;
    num(q, 4, 5, len, &sum);
    uint8_t h[20];
    zw_sha1((const uint8_t *)q + 9, len - 9, h);
    if (sum != (unsigned)(h[0] << 8 | h[1])) return *why = "checksum doesn't match: a digit is wrong or missing", false;
    num(q, 9, 3, len, &v);
    if (v > 0xFF) return *why = "invalid data", false;
    out->classes = (uint8_t)v;
    for (int g = 0; g < 8; g++) {
        num(q, 12 + 5 * (size_t)g, 5, len, &v);
        if (v > 0xFFFF) return *why = "invalid DSK", false;
        out->dsk[2 * g] = (uint8_t)(v >> 8);
        out->dsk[2 * g + 1] = (uint8_t)v;
    }
    size_t off = 52;
    while (off + 4 <= len) {
        unsigned tc, tl;
        num(q, off, 2, len, &tc);
        num(q, off + 2, 2, len, &tl);
        if (off + 4 + tl > len) return *why = "incomplete block", false;
        const char *dd = q + off + 4;
        unsigned type = tc >> 1;
        unsigned a, b, c;
        if (type == 0 && tl >= 10) {
            num(dd, 0, 5, tl, &a);
            out->generic = (uint8_t)(a >> 8);
            out->specific = (uint8_t)a;
        } else if (type == 1 && tl >= 15) {
            num(dd, 0, 5, tl, &a);
            num(dd, 5, 5, tl, &b);
            num(dd, 10, 5, tl, &c);
            out->manufacturer_id = (uint16_t)a;
            out->product_type = (uint16_t)b;
            out->product_id = (uint16_t)c;
            out->have_product = true;
        } else if (type == 4 && (tl == 2 || tl == 3 || tl == 5)) {
            num(dd, 0, tl, tl, &a);
            out->protocols = (uint8_t)a;
        }
        off += 4 + tl;
    }
    return true;
}
