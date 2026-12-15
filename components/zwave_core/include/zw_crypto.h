/*
 * Small, self-contained crypto for Z-Wave Security 2: AES-128 (encrypt only), AES-CCM
 * (13-byte nonce, 8-byte tag), AES-CMAC, the NIST SP 800-90A CTR_DRBG subset S2 uses,
 * X25519 (RFC 7748) and SHA-1 (QR code checksums). Plain C, stack only, no heap.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t rk[176]; /* round keys */
} zw_aes_t;

void zw_aes_init(zw_aes_t *a, const uint8_t key[16]);
void zw_aes_encrypt(const zw_aes_t *a, const uint8_t in[16], uint8_t out[16]);
void zw_aes_ecb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

/* AES-128-CMAC (RFC 4493) */
void zw_cmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t mac[16]);

/* AES-128-CCM with a 13-byte nonce and an 8-byte tag (RFC 3610, L=2, M=8): the data is
 * encrypted or decrypted in place. decrypt returns false (and leaves garbage) if the tag
 * does not match. */
#define ZW_CCM_TAG 8
void zw_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    uint8_t *data, size_t len, uint8_t tag[ZW_CCM_TAG]);
bool zw_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    uint8_t *data, size_t len, const uint8_t tag[ZW_CCM_TAG]);

/* CTR_DRBG, AES-128, no derivation function, no reseed counter (what S2 needs) */
typedef struct {
    uint8_t key[16];
    uint8_t v[16];
} zw_drbg_t;

/* entropy: 32 bytes; pers: up to 32 bytes (NULL for none) */
void zw_drbg_init(zw_drbg_t *d, const uint8_t entropy[32], const uint8_t *pers, size_t pers_len);
void zw_drbg_update(zw_drbg_t *d, const uint8_t *provided /* 32 bytes or NULL */);
void zw_drbg_generate(zw_drbg_t *d, uint8_t *out, size_t len);

/* X25519: out = scalar * point (32-byte little-endian u-coordinates). */
void zw_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void zw_x25519_base(uint8_t out[32], const uint8_t scalar[32]);

void zw_sha1(const uint8_t *data, size_t len, uint8_t out[20]);

/* constant-time compare */
bool zw_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);
/* clears memory the compiler may not drop */
void zw_wipe(void *p, size_t len);

/* Known-answer check of CMAC (RFC 4493) and X25519 (RFC 7748) on this chip, with the stack
 * the key exchange uses. */
bool zw_crypto_selftest(void);
