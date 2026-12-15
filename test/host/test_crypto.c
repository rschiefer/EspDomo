/* The S2 crypto against published test vectors. */
#include "testing.h"
#include "zw_crypto.h"

size_t hex2bin(const char *hex, uint8_t *out, size_t max);

static size_t hx(const char *h, uint8_t *out) { return hex2bin(h, out, 256); }

TEST(crypto_aes_fips197)
{
    uint8_t k[16], p[16], e[16], o[16];
    hx("000102030405060708090a0b0c0d0e0f", k);
    hx("00112233445566778899aabbccddeeff", p);
    hx("69c4e0d86a7b0430d8cdb78070b4c55a", e);
    zw_aes_ecb(k, p, o);
    CHECK_MEM(o, e, 16);
    /* SP 800-38A F.1.1 (ECB-AES128) */
    hx("2b7e151628aed2a6abf7158809cf4f3c", k);
    hx("6bc1bee22e409f96e93d7e117393172a", p);
    hx("3ad77bb40d7a3660a89ecaf32466ef97", e);
    zw_aes_ecb(k, p, o);
    CHECK_MEM(o, e, 16);
}

TEST(crypto_cmac_rfc4493)
{
    uint8_t k[16], m[64], e[16], o[16];
    hx("2b7e151628aed2a6abf7158809cf4f3c", k);
    hx("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", m);
    zw_cmac(k, m, 0, o);
    hx("bb1d6929e95937287fa37d129b756746", e);
    CHECK_MEM(o, e, 16);
    zw_cmac(k, m, 16, o);
    hx("070a16b46b4d4144f79bdd9dd04a287c", e);
    CHECK_MEM(o, e, 16);
    zw_cmac(k, m, 40, o);
    hx("dfa66747de9ae63030ca32611497c827", e);
    CHECK_MEM(o, e, 16);
    zw_cmac(k, m, 64, o);
    hx("51f0bebf7e3b9d92fc49741779363cfe", e);
    CHECK_MEM(o, e, 16);
}

TEST(crypto_ccm_rfc3610)
{
    /* Packet vector #1: 8-byte header (authenticated only), 23-byte payload, M = 8, L = 2 */
    uint8_t k[16], n[13], pkt[64], e[64], tag[8];
    hx("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", k);
    hx("00000003020100a0a1a2a3a4a5", n);
    size_t len = hx("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e", pkt);
    hx("0001020304050607588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0", e);
    CHECK_EQ(len, 31);
    zw_ccm_encrypt(k, n, pkt, 8, pkt + 8, 23, tag);
    CHECK_MEM(pkt, e, 31);
    CHECK_MEM(tag, e + 31, 8);
    CHECK(zw_ccm_decrypt(k, n, pkt, 8, pkt + 8, 23, tag));
    uint8_t plain[31];
    hx("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e", plain);
    CHECK_MEM(pkt, plain, 31);
    /* a flipped bit anywhere fails */
    zw_ccm_encrypt(k, n, pkt, 8, pkt + 8, 23, tag);
    pkt[3] ^= 1;
    CHECK(!zw_ccm_decrypt(k, n, pkt, 8, pkt + 8, 23, tag));
    pkt[3] ^= 1;
    hx("588c979a61c663d2f066d0c2c0f989806d5f6b61dac384", pkt + 8);
    tag[0] ^= 0x80;
    CHECK(!zw_ccm_decrypt(k, n, pkt, 8, pkt + 8, 23, tag));
}

/* NIST CAVS CTR_DRBG AES-128 no df, no prediction resistance: instantiate, reseed, generate twice,
 * the second output is the expected one. */
static void drbg_vector(const char *ent, const char *reseed, const char *want)
{
    uint8_t en[32], rs[32], w[64], out[64];
    hx(ent, en);
    hx(reseed, rs);
    hx(want, w);
    zw_drbg_t d;
    zw_drbg_init(&d, en, NULL, 0);
    zw_drbg_update(&d, rs);
    zw_drbg_generate(&d, out, 64);
    zw_drbg_generate(&d, out, 64);
    CHECK_MEM(out, w, 64);
}

TEST(crypto_ctr_drbg_nist)
{
    drbg_vector("ed1e7f21ef66ea5d8e2a85b9337245445b71d6393a4eecb0e63c193d0f72f9a9",
                "303fb519f0a4e17d6df0b6426aa0ecb2a36079bd48be47ad2a8dbfe48da3efad",
                "f80111d08e874672f32f42997133a5210f7a9375e22cea70587f9cfafebe0f6a6aa2eb68e7dd9164536d53fa020fcab20f54caddfab7d6d91e5ffec1dfd8deaa");
    drbg_vector("eab5a9f23ceac9e4195e185c8cea549d6d97d03276225a7452763c396a7f70bf",
                "4258765c65a03af92fc5816f966f1a6644a6134633aad2d5d19bd192e4c1196a",
                "2915c9fabfbf7c62d68d83b4e65a239885e809ceac97eb8ef4b64df59881c277d3a15e0e15b01d167c49038fad2f54785ea714366d17bb2f8239fd217d7e1cba");
    drbg_vector("4465bf169297819160b8ef406ce768f70d094588322e8a214a8d67d55704931c",
                "a461f049fca9349c29f4aa4909a4d15d11e4ce72747ad5b0a7b1ca6d83f88ff1",
                "1ed1079763fbe2dcfc65532d2f1db0e1ccd271a9c73b3479f16b0d3d993bc0516f4caf6f0185ecba912ebb8e42437e2016a6121459e64e82b414ba7f994a53bd");
}

TEST(crypto_x25519_rfc7748)
{
    uint8_t s[32], u[32], e[32], o[32];
    hx("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", s);
    hx("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u);
    hx("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", e);
    zw_x25519(o, s, u);
    CHECK_MEM(o, e, 32);

    uint8_t a[32], ap[32], b[32], bp[32], k1[32], k2[32];
    hx("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a);
    hx("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b);
    zw_x25519_base(ap, a);
    zw_x25519_base(bp, b);
    hx("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", e);
    CHECK_MEM(ap, e, 32);
    hx("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", e);
    CHECK_MEM(bp, e, 32);
    zw_x25519(k1, a, bp);
    zw_x25519(k2, b, ap);
    hx("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", e);
    CHECK_MEM(k1, e, 32);
    CHECK_MEM(k2, e, 32);
}

TEST(crypto_sha1)
{
    uint8_t o[20], e[20];
    zw_sha1((const uint8_t *)"abc", 3, o);
    hx("a9993e364706816aba3e25717850c26c9cd0d89d", e);
    CHECK_MEM(o, e, 20);
    zw_sha1((const uint8_t *)"", 0, o);
    hx("da39a3ee5e6b4b0d3255bfef95601890afd80709", e);
    CHECK_MEM(o, e, 20);
    const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    zw_sha1((const uint8_t *)m, strlen(m), o);
    hx("84983e441c3bd26ebaae4aa1f95129e5e54670f1", e);
    CHECK_MEM(o, e, 20);
}

TEST(crypto_selftest)
{
    CHECK(zw_crypto_selftest());
}
