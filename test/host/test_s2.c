/* Security 2: nonces, encapsulation both ways, key derivation symmetry, DSK and QR codes. */
#include "testing.h"
#include "zw_s2.h"

#define HOME 0xE1E2E3E4u

static void seed(uint8_t e[32], uint8_t v)
{
    for (int i = 0; i < 32; i++) e[i] = (uint8_t)(v + i * 7);
}

/* controller (id ctrl_id) and a device (dev_id), both with the same network key in slot */
static void pair(zw_s2_t *c, zw_s2_t *n, uint16_t ctrl_id, uint16_t dev_id, zw_s2_slot_t slot)
{
    uint8_t e[32], key[16];
    seed(e, 1);
    zw_s2_init(c, e);
    seed(e, 2);
    zw_s2_init(n, e);
    zw_s2_set_network(c, HOME, ctrl_id);
    zw_s2_set_network(n, HOME, dev_id);
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(0xA0 + i);
    zw_s2_set_key(c, slot, key);
    zw_s2_set_key(n, slot, key);
}

/* one side sends plain to the other; handles the nonce round trip like the controller will */
static bool deliver(zw_s2_t *from, uint16_t from_id, zw_s2_t *to, uint16_t to_id, zw_s2_slot_t slot,
                    const uint8_t *plain, size_t plen, uint8_t *got, size_t *glen)
{
    uint8_t f[128], r[64];
    int n = zw_s2_encap(from, to_id, slot, plain, plen, f, sizeof(f));
    if (n == S2_NEED_NONCE) {
        size_t k = zw_s2_nonce_get(from, to_id, r, sizeof(r));
        if (k != 3 || r[1] != S2_NONCE_GET) return false;
        k = zw_s2_nonce_report(to, from_id, r, sizeof(r));
        if (k != 20 || !zw_s2_on_nonce_report(from, to_id, r, k)) return false;
        n = zw_s2_encap(from, to_id, slot, plain, plen, f, sizeof(f));
    }
    if (n <= 0) return false;
    zw_s2_slot_t slots[] = {slot}, used = S2_KEY_NONE;
    return zw_s2_decap(to, from_id, f, (size_t)n, slots, 1, got, 128, glen, &used) == S2_OK && used == slot;
}

TEST(s2_roundtrip_both_ways)
{
    zw_s2_t c, n;
    pair(&c, &n, 1, 5, S2_KEY_AUTH);
    const uint8_t cmd[] = {0x25, 0x01, 0xFF}, rep[] = {0x25, 0x03, 0xFF};
    uint8_t got[128];
    size_t glen = 0;
    CHECK(deliver(&c, 1, &n, 5, S2_KEY_AUTH, cmd, sizeof(cmd), got, &glen));
    CHECK_EQ(glen, 3);
    CHECK_MEM(got, cmd, 3);
    /* the SPAN now runs both ways without another nonce */
    CHECK(zw_s2_span_ready(&c, 5) && zw_s2_span_ready(&n, 1));
    for (int i = 0; i < 5; i++) {
        CHECK(deliver(&n, 5, &c, 1, S2_KEY_AUTH, rep, sizeof(rep), got, &glen));
        CHECK_MEM(got, rep, 3);
        CHECK(deliver(&c, 1, &n, 5, S2_KEY_AUTH, cmd, sizeof(cmd), got, &glen));
        CHECK_MEM(got, cmd, 3);
    }
}

TEST(s2_lost_frame_duplicate_tamper)
{
    zw_s2_t c, n;
    pair(&c, &n, 1, 9, S2_KEY_UNAUTH);
    const uint8_t cmd[] = {0x20, 0x01, 0x63};
    uint8_t got[128], f[128];
    size_t glen;
    zw_s2_slot_t slots[] = {S2_KEY_UNAUTH};
    CHECK(deliver(&c, 1, &n, 9, S2_KEY_UNAUTH, cmd, 3, got, &glen));
    /* a frame the device never heard: the next one still decrypts (nonce look-ahead) */
    CHECK(zw_s2_encap(&c, 9, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f)) > 0);
    int k = zw_s2_encap(&c, 9, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f));
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 1, got, sizeof(got), &glen, NULL), S2_OK);
    /* the same frame again is a duplicate */
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 1, got, sizeof(got), &glen, NULL), S2_DUPLICATE);
    /* tampered: fails authentication */
    k = zw_s2_encap(&c, 9, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f));
    f[k - 9] ^= 0x01;
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 1, got, sizeof(got), &glen, NULL), S2_AUTH_FAILED);
    /* a device that lost its SPAN (restart) can't decrypt: it answers with a Nonce Report and the
     * controller's next frame carries a new SPAN */
    zw_s2_reset_span(&n, 1);
    k = zw_s2_encap(&c, 9, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f));
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 1, got, sizeof(got), &glen, NULL), S2_NO_SPAN);
    uint8_t r[32];
    size_t rl = zw_s2_nonce_report(&n, 1, r, sizeof(r));
    CHECK(zw_s2_on_nonce_report(&c, 9, r, rl));
    k = zw_s2_encap(&c, 9, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f));
    CHECK_EQ(f[3], 0x01); /* SPAN extension */
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 1, got, sizeof(got), &glen, NULL), S2_OK);
}

TEST(s2_wrong_key_and_candidates)
{
    zw_s2_t c, n;
    pair(&c, &n, 1, 7, S2_KEY_ACCESS);
    uint8_t other[16] = {1, 2, 3};
    zw_s2_set_key(&n, S2_KEY_UNAUTH, other);
    zw_s2_set_key(&c, S2_KEY_UNAUTH, other);
    const uint8_t cmd[] = {0x62, 0x01, 0xFF};
    uint8_t f[128], got[128], r[32];
    size_t glen;
    /* the device tries its keys in order: unauth (wrong) then access (right) */
    size_t rl = zw_s2_nonce_report(&n, 1, r, sizeof(r));
    zw_s2_on_nonce_report(&c, 7, r, rl);
    int k = zw_s2_encap(&c, 7, S2_KEY_ACCESS, cmd, 3, f, sizeof(f));
    zw_s2_slot_t slots[] = {S2_KEY_UNAUTH, S2_KEY_ACCESS}, used;
    CHECK_EQ(zw_s2_decap(&n, 1, f, (size_t)k, slots, 2, got, sizeof(got), &glen, &used), S2_OK);
    CHECK_EQ(used, S2_KEY_ACCESS);
    /* switching key needs a new SPAN */
    CHECK_EQ(zw_s2_encap(&c, 7, S2_KEY_UNAUTH, cmd, 3, f, sizeof(f)), S2_NEED_NONCE);
    /* no key at all */
    CHECK_EQ(zw_s2_encap(&c, 7, S2_KEY_LR_AUTH, cmd, 3, f, sizeof(f)), S2_NO_KEY);
}

TEST(s2_long_range_ids)
{
    zw_s2_t c, n;
    pair(&c, &n, 1, 260, S2_KEY_LR_AUTH);
    const uint8_t cmd[] = {0x80, 0x02};
    uint8_t got[128];
    size_t glen;
    CHECK(deliver(&c, 1, &n, 260, S2_KEY_LR_AUTH, cmd, 2, got, &glen));
    CHECK(deliver(&n, 260, &c, 1, S2_KEY_LR_AUTH, cmd, 2, got, &glen));
    CHECK_EQ(zw_s2_slot_for(260, S2_CLASS_UNAUTH), S2_KEY_NONE);
    CHECK_EQ(zw_s2_slot_for(260, S2_CLASS_ACCESS), S2_KEY_LR_ACCESS);
    CHECK_EQ(zw_s2_highest_slot(5, S2_CLASS_UNAUTH | S2_CLASS_AUTH), S2_KEY_AUTH);
    CHECK_EQ(zw_s2_highest_slot(300, S2_CLASS_UNAUTH), S2_KEY_NONE);
}

TEST(s2_temp_key_both_sides)
{
    /* the controller and the joining device derive the same temporary key from ECDH */
    uint8_t a[32], b[32], pa[32], pb[32], sa[32], sb[32];
    for (int i = 0; i < 32; i++) a[i] = (uint8_t)(i * 3 + 1), b[i] = (uint8_t)(200 - i);
    zw_x25519_base(pa, a);
    zw_x25519_base(pb, b);
    zw_x25519(sa, a, pb);
    zw_x25519(sb, b, pa);
    CHECK_MEM(sa, sb, 32);
    zw_s2_t c, n;
    uint8_t e[32];
    seed(e, 3);
    zw_s2_init(&c, e);
    seed(e, 4);
    zw_s2_init(&n, e);
    zw_s2_set_network(&c, HOME, 1);
    zw_s2_set_network(&n, HOME, 12);
    zw_s2_set_temp(&c, 12, sa, pa, pb);
    zw_s2_set_temp(&n, 1, sb, pa, pb);
    CHECK_MEM(c.temp.ccm, n.temp.ccm, 16);
    const uint8_t kex[] = {CC_SECURITY_2, S2_KEX_SET, 0x01, 0x02, 0x01, 0x02};
    uint8_t got[128];
    size_t glen;
    CHECK(deliver(&n, 12, &c, 1, S2_KEY_TEMP, kex, sizeof(kex), got, &glen));
    CHECK_MEM(got, kex, sizeof(kex));
    /* another peer can't use this temporary key */
    uint8_t f[64];
    CHECK_EQ(zw_s2_encap(&c, 13, S2_KEY_TEMP, kex, sizeof(kex), f, sizeof(f)), S2_NO_KEY);
    zw_s2_clear_temp(&c);
    CHECK_EQ(zw_s2_encap(&c, 12, S2_KEY_TEMP, kex, sizeof(kex), f, sizeof(f)), S2_NO_KEY);
}

TEST(s2_dsk_and_qr)
{
    uint8_t dsk[16], nwi[4], auth[4];
    CHECK(zw_dsk_parse("51525-35455-41424-34445-31323-33435-21222-32425", dsk));
    char s[48];
    zw_dsk_to_str(dsk, s);
    CHECK_STR(s, "51525-35455-41424-34445-31323-33435-21222-32425");
    CHECK_EQ(zw_dsk_pin(dsk), 51525);
    CHECK(zw_dsk_parse("51525 35455 41424 34445 31323 33435 21222 32425", dsk));
    CHECK(zw_dsk_parse("5152535455414243444531323334352122232425", dsk));
    CHECK(!zw_dsk_parse("51525-35455", dsk));
    CHECK(!zw_dsk_parse("99999-35455-41424-34445-31323-33435-21222-32425", dsk)); /* > 65535 */
    CHECK(zw_dsk_parse("00001-00002-00003-00004-00005-00006-00007-00008", dsk));
    zw_dsk_nwi_home_id(dsk, nwi);
    zw_dsk_auth_home_id(dsk, auth);
    const uint8_t enwi[] = {0xC0, 0x05, 0x00, 0x06}, eauth[] = {0x00, 0x07, 0x00, 0x09};
    CHECK_MEM(nwi, enwi, 4);
    CHECK_MEM(auth, eauth, 4);

    zw_qr_info_t q;
    const char *why = NULL;
    CHECK(zw_qr_parse("900132782003515253545541424344453132333435212223242500100435301537022065520001000000300578", &q, &why));
    CHECK(q.smart_start);
    CHECK_EQ(q.classes, S2_CLASS_UNAUTH | S2_CLASS_AUTH);
    zw_dsk_to_str(q.dsk, s);
    CHECK_STR(s, "51525-35455-41424-34445-31323-33435-21222-32425");
    CHECK(q.have_product);
    CHECK_EQ(q.manufacturer_id, 0xFFF0);
    CHECK_EQ(q.product_type, 0x0064);
    CHECK_EQ(q.product_id, 0x0003);
    CHECK_EQ(q.generic, 0x11);
    CHECK_EQ(q.specific, 0x01);
    CHECK(zw_qr_parse("9001346230075152535455414243444531323334352122232425001016387007680220655210100000017002880642002122232425414243444511121314153132333435", &q, &why));
    CHECK_EQ(q.classes, 0x07);
    CHECK_EQ(q.manufacturer_id, 0xFFF1);
    /* version 0: S2 only, not SmartStart */
    CHECK(zw_qr_parse("900032782003515253545541424344453132333435212223242500100435301537022065520001000000300578", &q, &why));
    CHECK(!q.smart_start);
    /* one digit wrong: the checksum catches it */
    CHECK(!zw_qr_parse("900132782003515253545541424344453132333435212223242500100435301537022065520001000000300579", &q, &why));
    CHECK(why && strstr(why, "checksum"));
    CHECK(!zw_qr_parse("12345", &q, &why));
    CHECK(!zw_qr_parse("90013278200351525354554142434445313233343521222324250010043530153702206552000100000030057x", &q, &why));
}
