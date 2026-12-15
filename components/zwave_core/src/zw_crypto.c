/*
 * Crypto for Z-Wave Security 2, written from the public standards: FIPS-197 (AES), RFC 4493
 * (CMAC), RFC 3610 (CCM), NIST SP 800-90A (CTR_DRBG), RFC 7748 (X25519), FIPS 180-4 (SHA-1).
 * The X25519 field arithmetic follows the well-known 16 x 16-bit limb layout of TweetNaCl
 * (public domain).
 */
#include "zw_crypto.h"

#include <string.h>

void zw_wipe(void *p, size_t len)
{
    volatile uint8_t *v = p;
    while (len--) *v++ = 0;
}

bool zw_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t d = 0;
    for (size_t i = 0; i < len; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

/* ------------------------------------------------------------------------- */
/* AES-128                                                                    */

static const uint8_t SBOX[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

void zw_aes_init(zw_aes_t *a, const uint8_t key[16])
{
    static const uint8_t RCON[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};
    memcpy(a->rk, key, 16);
    for (int i = 4; i < 44; i++) {
        uint8_t t[4];
        memcpy(t, &a->rk[(i - 1) * 4], 4);
        if (i % 4 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(SBOX[t[1]] ^ RCON[i / 4 - 1]);
            t[1] = SBOX[t[2]];
            t[2] = SBOX[t[3]];
            t[3] = SBOX[u];
        }
        for (int j = 0; j < 4; j++) a->rk[i * 4 + j] = (uint8_t)(a->rk[(i - 4) * 4 + j] ^ t[j]);
    }
}

void zw_aes_encrypt(const zw_aes_t *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a->rk[i]);
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        /* SubBytes + ShiftRows (state is column-major: s[col*4 + row]) */
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++) t[c * 4 + row] = SBOX[s[((c + row) % 4) * 4 + row]];
        if (r < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = &t[c * 4];
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3], x = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                col[0] = (uint8_t)(a0 ^ x ^ xtime((uint8_t)(a0 ^ a1)));
                col[1] = (uint8_t)(a1 ^ x ^ xtime((uint8_t)(a1 ^ a2)));
                col[2] = (uint8_t)(a2 ^ x ^ xtime((uint8_t)(a2 ^ a3)));
                col[3] = (uint8_t)(a3 ^ x ^ xtime((uint8_t)(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(t[i] ^ a->rk[r * 16 + i]);
    }
    memcpy(out, s, 16);
}

void zw_aes_ecb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    zw_aes_t a;
    zw_aes_init(&a, key);
    zw_aes_encrypt(&a, in, out);
    zw_wipe(&a, sizeof(a));
}

/* ------------------------------------------------------------------------- */
/* CMAC                                                                       */

static void shift1(const uint8_t in[16], uint8_t out[16])
{
    uint8_t carry = (in[0] & 0x80) ? 0x87 : 0;
    for (int i = 0; i < 15; i++) out[i] = (uint8_t)((in[i] << 1) | (in[i + 1] >> 7));
    out[15] = (uint8_t)((in[15] << 1) ^ carry);
}

void zw_cmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t mac[16])
{
    zw_aes_t a;
    zw_aes_init(&a, key);
    uint8_t l[16] = {0}, k1[16], k2[16], x[16] = {0}, last[16];
    zw_aes_encrypt(&a, l, l);
    shift1(l, k1);
    shift1(k1, k2);
    size_t n = (len + 15) / 16;
    bool complete = n > 0 && len % 16 == 0;
    if (n == 0) n = 1;
    for (size_t b = 0; b + 1 < n; b++) {
        for (int i = 0; i < 16; i++) x[i] ^= msg[b * 16 + i];
        zw_aes_encrypt(&a, x, x);
    }
    size_t rest = len - (n - 1) * 16;
    memset(last, 0, 16);
    memcpy(last, msg + (n - 1) * 16, rest);
    if (complete) {
        for (int i = 0; i < 16; i++) last[i] ^= k1[i];
    } else {
        last[rest] = 0x80;
        for (int i = 0; i < 16; i++) last[i] ^= k2[i];
    }
    for (int i = 0; i < 16; i++) x[i] ^= last[i];
    zw_aes_encrypt(&a, x, mac);
    zw_wipe(&a, sizeof(a));
    zw_wipe(l, 16);
    zw_wipe(k1, 16);
    zw_wipe(k2, 16);
}

/* ------------------------------------------------------------------------- */
/* CCM: L = 2 (13-byte nonce), M = 8                                          */

static void ccm_mac(const zw_aes_t *a, const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    const uint8_t *plain, size_t len, uint8_t x[16])
{
    uint8_t b[16];
    b[0] = (uint8_t)((aad_len ? 0x40 : 0) | (((ZW_CCM_TAG - 2) / 2) << 3) | (2 - 1));
    memcpy(&b[1], nonce, 13);
    b[14] = (uint8_t)(len >> 8);
    b[15] = (uint8_t)len;
    zw_aes_encrypt(a, b, x);
    if (aad_len) {
        /* 2-byte length (aad_len < 0xFF00), then the data, zero padded */
        size_t i = 0, pos = 2;
        memset(b, 0, 16);
        b[0] = (uint8_t)(aad_len >> 8);
        b[1] = (uint8_t)aad_len;
        while (i < aad_len) {
            b[pos++] = aad[i++];
            if (pos == 16) {
                for (int k = 0; k < 16; k++) x[k] ^= b[k];
                zw_aes_encrypt(a, x, x);
                memset(b, 0, 16);
                pos = 0;
            }
        }
        if (pos) {
            for (int k = 0; k < 16; k++) x[k] ^= b[k];
            zw_aes_encrypt(a, x, x);
        }
    }
    for (size_t off = 0; off < len; off += 16) {
        size_t n = len - off < 16 ? len - off : 16;
        for (size_t k = 0; k < n; k++) x[k] ^= plain[off + k];
        zw_aes_encrypt(a, x, x);
    }
}

static void ccm_ctr(const zw_aes_t *a, const uint8_t nonce[13], uint16_t i, uint8_t s[16])
{
    uint8_t b[16];
    b[0] = 2 - 1;
    memcpy(&b[1], nonce, 13);
    b[14] = (uint8_t)(i >> 8);
    b[15] = (uint8_t)i;
    zw_aes_encrypt(a, b, s);
}

static void ccm_crypt(const zw_aes_t *a, const uint8_t nonce[13], uint8_t *data, size_t len)
{
    uint8_t s[16];
    uint16_t ctr = 1;
    for (size_t off = 0; off < len; off += 16, ctr++) {
        ccm_ctr(a, nonce, ctr, s);
        size_t n = len - off < 16 ? len - off : 16;
        for (size_t k = 0; k < n; k++) data[off + k] ^= s[k];
    }
}

void zw_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    uint8_t *data, size_t len, uint8_t tag[ZW_CCM_TAG])
{
    zw_aes_t a;
    zw_aes_init(&a, key);
    uint8_t x[16], s0[16];
    ccm_mac(&a, nonce, aad, aad_len, data, len, x);
    ccm_ctr(&a, nonce, 0, s0);
    for (int k = 0; k < ZW_CCM_TAG; k++) tag[k] = (uint8_t)(x[k] ^ s0[k]);
    ccm_crypt(&a, nonce, data, len);
    zw_wipe(&a, sizeof(a));
}

bool zw_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    uint8_t *data, size_t len, const uint8_t tag[ZW_CCM_TAG])
{
    zw_aes_t a;
    zw_aes_init(&a, key);
    ccm_crypt(&a, nonce, data, len);
    uint8_t x[16], s0[16], t[ZW_CCM_TAG];
    ccm_mac(&a, nonce, aad, aad_len, data, len, x);
    ccm_ctr(&a, nonce, 0, s0);
    for (int k = 0; k < ZW_CCM_TAG; k++) t[k] = (uint8_t)(x[k] ^ s0[k]);
    zw_wipe(&a, sizeof(a));
    return zw_ct_equal(t, tag, ZW_CCM_TAG);
}

/* ------------------------------------------------------------------------- */
/* CTR_DRBG                                                                   */

static void inc128(uint8_t v[16])
{
    for (int i = 15; i >= 0; i--)
        if (++v[i]) break;
}

void zw_drbg_update(zw_drbg_t *d, const uint8_t *provided)
{
    zw_aes_t a;
    zw_aes_init(&a, d->key);
    uint8_t temp[32];
    for (int b = 0; b < 2; b++) {
        inc128(d->v);
        zw_aes_encrypt(&a, d->v, &temp[b * 16]);
    }
    if (provided)
        for (int i = 0; i < 32; i++) temp[i] ^= provided[i];
    memcpy(d->key, temp, 16);
    memcpy(d->v, temp + 16, 16);
    zw_wipe(&a, sizeof(a));
    zw_wipe(temp, sizeof(temp));
}

void zw_drbg_init(zw_drbg_t *d, const uint8_t entropy[32], const uint8_t *pers, size_t pers_len)
{
    uint8_t seed[32];
    memcpy(seed, entropy, 32);
    if (pers)
        for (size_t i = 0; i < pers_len && i < 32; i++) seed[i] ^= pers[i];
    memset(d, 0, sizeof(*d));
    zw_drbg_update(d, seed);
    zw_wipe(seed, sizeof(seed));
}

void zw_drbg_generate(zw_drbg_t *d, uint8_t *out, size_t len)
{
    zw_aes_t a;
    zw_aes_init(&a, d->key);
    uint8_t blk[16];
    for (size_t off = 0; off < len; off += 16) {
        inc128(d->v);
        zw_aes_encrypt(&a, d->v, blk);
        size_t n = len - off < 16 ? len - off : 16;
        memcpy(out + off, blk, n);
    }
    zw_wipe(&a, sizeof(a));
    zw_drbg_update(d, NULL);
}

/* ------------------------------------------------------------------------- */
/* X25519                                                                     */

typedef int64_t gf[16];

static void car(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        int64_t c = o[i] >> 16;
        if (i < 15) o[i + 1] += c - 1;
        else o[0] += 38 * (c - 1);
        o[i] -= c * 65536;
    }
}

static void sel(gf p, gf q, int b)
{
    int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack(uint8_t o[32], const gf n)
{
    gf m, t;
    memcpy(t, n, sizeof(gf));
    car(t);
    car(t);
    car(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack(gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}

static void fsub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}

static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car(o);
    car(o);
}

static void fsq(gf o, const gf a) { fmul(o, a, a); }

static void finv(gf o, const gf in)
{
    gf c;
    memcpy(c, in, sizeof(gf));
    for (int a = 253; a >= 0; a--) {
        fsq(c, c);
        if (a != 2 && a != 4) fmul(c, c, in);
    }
    memcpy(o, c, sizeof(gf));
}

void zw_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    static const gf k121665 = {0xDB41, 1};
    uint8_t z[32];
    gf x, a, b, c, d, e, f;
    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64);
    z[0] &= 248;
    unpack(x, point);
    memcpy(b, x, sizeof(gf));
    memset(a, 0, sizeof(gf));
    memset(c, 0, sizeof(gf));
    memset(d, 0, sizeof(gf));
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; i--) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        sel(a, b, r);
        sel(c, d, r);
        fadd(e, a, c);
        fsub(a, a, c);
        fadd(c, b, d);
        fsub(b, b, d);
        fsq(d, e);
        fsq(f, a);
        fmul(a, c, a);
        fmul(c, b, e);
        fadd(e, a, c);
        fsub(a, a, c);
        fsq(b, a);
        fsub(c, d, f);
        fmul(a, c, k121665);
        fadd(a, a, d);
        fmul(c, c, a);
        fmul(a, d, f);
        fmul(d, b, x);
        fsq(b, e);
        sel(a, b, r);
        sel(c, d, r);
    }
    finv(c, c);
    fmul(a, a, c);
    pack(out, a);
    zw_wipe(z, sizeof(z));
}

void zw_x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t nine[32] = {9};
    zw_x25519(out, scalar, nine);
}

/* ------------------------------------------------------------------------- */
/* SHA-1                                                                      */

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
        else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
        else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
        else f = b ^ c ^ d, k = 0xCA62C1D6;
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void zw_sha1(const uint8_t *data, size_t len, uint8_t out[20])
{
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    size_t off = 0;
    for (; off + 64 <= len; off += 64) sha1_block(h, data + off);
    uint8_t blk[128] = {0};
    size_t rest = len - off;
    memcpy(blk, data + off, rest);
    blk[rest] = 0x80;
    size_t total = rest + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) blk[total - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha1_block(h, blk);
    if (total == 128) sha1_block(h, blk + 64);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(h[i] >> 8);
        out[4 * i + 3] = (uint8_t)h[i];
    }
}

static void unhex(const char *h, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        for (int j = 0; j < 2; j++) {
            char ch = h[2 * i + j];
            v = v * 16 + (unsigned)(ch <= '9' ? ch - '0' : ch - 'a' + 10);
        }
        out[i] = (uint8_t)v;
    }
}

bool zw_crypto_selftest(void)
{
    uint8_t k[16], m[16], e[32], o[32], a[32], b[32], ap[32], bp[32];
    unhex("2b7e151628aed2a6abf7158809cf4f3c", k, 16);
    unhex("6bc1bee22e409f96e93d7e117393172a", m, 16);
    unhex("070a16b46b4d4144f79bdd9dd04a287c", e, 16);
    zw_cmac(k, m, 16, o);
    bool ok = zw_ct_equal(o, e, 16);
    unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a, 32);
    unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b, 32);
    zw_x25519_base(ap, a);
    unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", e, 32);
    ok = ok && zw_ct_equal(ap, e, 32);
    zw_x25519_base(bp, b);
    zw_x25519(o, a, bp);
    unhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", e, 32);
    return ok && zw_ct_equal(o, e, 32);
}
