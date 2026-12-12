/* One-file backup: export, check, restore onto a "spare board" (empty flash registry). */
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "harness.h"
#include "testing.h"
#include "zw_defs.h"
#include "zw_fullbackup.h"

static harness_t H;

TEST(base64_round_trip)
{
    const char *vec[][2] = {{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foobar", "Zm9vYmFy"}};
    for (size_t i = 0; i < sizeof(vec) / sizeof(vec[0]); i++) {
        char *e = zw_base64_encode((const uint8_t *)vec[i][0], strlen(vec[i][0]));
        CHECK_STR(e, vec[i][1]);
        size_t n = 99;
        uint8_t *d = zw_base64_decode(e, &n);
        CHECK(d && n == strlen(vec[i][0]) && !memcmp(d, vec[i][0], n));
        free(d);
        free(e);
    }
    uint8_t bin[256];
    for (int i = 0; i < 256; i++) bin[i] = (uint8_t)(255 - i);
    for (size_t len = 0; len <= sizeof(bin); len += 37) {
        char *e = zw_base64_encode(bin, len);
        size_t n = 0;
        uint8_t *d = zw_base64_decode(e, &n);
        CHECK(d && n == len && !memcmp(d, bin, len));
        free(d);
        free(e);
    }
    size_t n;
    CHECK(zw_base64_decode("Zm9", &n) == NULL);   /* not a multiple of 4 */
    CHECK(zw_base64_decode("Zm9*", &n) == NULL);  /* bad character */
    CHECK(zw_base64_decode("Z===", &n) == NULL);  /* padding in the wrong place */
}

static cJSON *take_backup(harness_t *h)
{
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    h_run(h, 5000);
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_DONE);
    cJSON *doc = zw_fullbackup_export(&h->ctrl, h->ctrl.nvm.buf, h->ctrl.nvm.size);
    zw_ctrl_nvm_free(&h->ctrl);
    /* through text and back, as the file is */
    char *s = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    doc = cJSON_Parse(s);
    free(s);
    return doc;
}

static void wipe_flash(harness_t *h)
{
    h->n_store = 0;
    h->store_home = 0;
    h->n_rstore = 0;
    h->n_vstore = 0;
}

TEST(fullbackup_restores_records_names_and_rules)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    sim_node_t *sen = sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 15000);
    sim_wake_up(&h->sim, sen);
    h_run(h, 10000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", "Den");
    zw_ctrl_set_name(&h->ctrl, 3, "Back door", "Deck");
    zw_rule_t r = {.enabled = 1, .name = "door lamp", .t_node = 3, .t_cc = CC_SENSOR_BINARY, .t_op = ZW_OP_EQ,
                   .t_milli = 1000, .a_node = 2, .a_cc = CC_SWITCH_BINARY, .a_value = 1};
    CHECK(zw_rule_put(&h->ctrl, &r) != 0); /* the new rule id */
    zw_node_t *n3 = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n3 && n3->info.state == ZW_NODE_READY);
    uint8_t ccs3 = n3 ? n3->info.cc_count : 0;

    cJSON *doc = take_backup(h);
    CHECK(doc != NULL);
    CHECK_STR(cJSON_GetObjectItem(doc, "format")->valuestring, "espdomo-backup");
    CHECK_STR(cJSON_GetObjectItem(doc, "home_id")->valuestring, "1a2b3c4d");
    CHECK_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(doc, "nodes")), h->ctrl.node_count);

    /* check: decodes the stick image, refuses other formats and stick versions */
    uint8_t *nvm = NULL;
    size_t nvm_len = 0;
    uint32_t home = 0;
    CHECK(zw_fullbackup_check(&h->ctrl, doc, &nvm, &nvm_len, &home) == NULL);
    CHECK(nvm && nvm_len == h->sim.nvm_size && !memcmp(nvm, h->sim.nvm, nvm_len));
    CHECK_EQ(home, h->ctrl.info.home_id);
    {
        cJSON *bad = cJSON_Duplicate(doc, 1);
        cJSON_ReplaceItemInObject(cJSON_GetObjectItem(bad, "stick"), "version", cJSON_CreateString("Z-Wave 7.99"));
        uint8_t *x = NULL;
        size_t xl;
        uint32_t xh;
        const char *why = zw_fullbackup_check(&h->ctrl, bad, &x, &xl, &xh);
        CHECK(why && strstr(why, "7.99") && x == NULL);
        cJSON_ReplaceItemInObject(bad, "format", cJSON_CreateString("something"));
        CHECK(zw_fullbackup_check(&h->ctrl, bad, &x, &xl, &xh) != NULL);
        cJSON_Delete(bad);
        /* files from before the rename still restore */
        bad = cJSON_Duplicate(doc, 1);
        cJSON_ReplaceItemInObject(bad, "format", cJSON_CreateString("espzwave-backup"));
        CHECK(zw_fullbackup_check(&h->ctrl, bad, &x, &xl, &xh) == NULL);
        free(x);
        x = NULL;
        cJSON_Delete(bad);
        bad = cJSON_Duplicate(doc, 1);
        cJSON_ReplaceItemInObject(cJSON_GetObjectItem(bad, "stick"), "size", cJSON_CreateNumber(12));
        why = zw_fullbackup_check(&h->ctrl, bad, &x, &xl, &xh);
        CHECK(why && strstr(why, "size") && x == NULL);
        cJSON_Delete(bad);
    }

    /* a spare board: nothing in flash; restore the file onto the stick */
    wipe_flash(h);
    memset(h->sim.nvm, 0, sizeof(h->sim.nvm));
    h->pending_full = doc;
    h->full_loaded = -2;
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, nvm, nvm_len), ZW_OK);
    free(nvm);
    h_run(h, 15000);
    CHECK_EQ(h->ctrl.state, ZW_CTRL_READY);
    CHECK_EQ(h->full_loaded, 2);
    zw_node_t *a = zw_ctrl_node(&h->ctrl, 2), *b = zw_ctrl_node(&h->ctrl, 3);
    CHECK(a && b);
    if (a && b) {
        CHECK_STR(a->info.name, "Lamp");
        CHECK_STR(b->info.location, "Deck");
        CHECK(b->info.state == ZW_NODE_READY); /* the sleeping sensor needs no new interview */
        CHECK_EQ(b->info.cc_count, ccs3);
    }
    CHECK_EQ(h->ctrl.rule_count, 1);
    CHECK_STR(h->ctrl.rules[0].name, "door lamp");
    /* and it all went to flash */
    CHECK_EQ(h->store_home, h->ctrl.info.home_id);
    CHECK_EQ(h->n_store, 2);
    CHECK_EQ(h->n_rstore, 1);

    /* another network's file is not used by load_nodes */
    cJSON_ReplaceItemInObject(doc, "home_id", cJSON_CreateString("12345678"));
    CHECK_EQ(zw_fullbackup_load(&h->ctrl, doc, h->ctrl.info.home_id), -1);
    h->pending_full = NULL;
    cJSON_Delete(doc);
    h_deinit(h);
}

TEST(fullbackup_other_layout_keeps_names)
{
    h_init(&H);
    harness_t *h = &H;
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    h_run(h, 8000);
    zw_ctrl_set_name(&h->ctrl, 2, "Lamp", "Den");
    cJSON *doc = take_backup(h);
    cJSON_ReplaceItemInObject(cJSON_GetObjectItem(doc, "node_info"), "version", cJSON_CreateNumber(1));
    uint8_t *nvm = NULL;
    size_t nvm_len = 0;
    uint32_t home;
    CHECK(zw_fullbackup_check(&h->ctrl, doc, &nvm, &nvm_len, &home) == NULL);
    wipe_flash(h);
    h->pending_full = doc;
    CHECK_EQ(zw_ctrl_nvm_restore(&h->ctrl, nvm, nvm_len), ZW_OK);
    free(nvm);
    h_run(h, 20000);
    CHECK_EQ(h->full_loaded, 1);
    zw_node_t *a = zw_ctrl_node(&h->ctrl, 2);
    CHECK(a != NULL);
    if (a) {
        CHECK_STR(a->info.name, "Lamp");
        CHECK(a->info.state == ZW_NODE_READY); /* interviewed again */
    }
    CHECK(h_has_text(h, "names only"));
    h->pending_full = NULL;
    cJSON_Delete(doc);
    h_deinit(h);
}
