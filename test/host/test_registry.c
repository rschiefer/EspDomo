/* hub_registry: the user's names, classes, areas and hidden flags. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hub_registry.h"
#include "testing.h"

static int saves;
static char saved[4096];
static void save_cb(void *ctx, const char *json)
{
    saves++;
    strncpy(saved, json, sizeof(saved) - 1);
}

static hub_result_t patch_e(hub_registry_t *r, const char *id, const char *json)
{
    cJSON *p = cJSON_Parse(json);
    hub_result_t res = hub_registry_update_entity(r, id, "dev1", p);
    cJSON_Delete(p);
    return res;
}

static hub_result_t patch_d(hub_registry_t *r, const char *id, const char *json)
{
    cJSON *p = cJSON_Parse(json);
    hub_result_t res = hub_registry_update_device(r, id, p);
    cJSON_Delete(p);
    return res;
}

TEST(registry_overrides_and_reset)
{
    hub_registry_t r;
    saves = 0;
    hub_registry_init(&r, save_cb, NULL);
    hub_device_t d = {.id = "dev1", .name = "Node 2", .area = "Main"};
    hub_entity_t e = {.unique_id = "dev1_door", .device_id = "dev1", .name = "Binary sensor", .domain = "binary_sensor"};

    /* nothing changed: the provider's values, its suggested area */
    CHECK_STR(hub_registry_entity_name(&r, &e), "Binary sensor");
    CHECK(hub_registry_entity_class(&r, &e) == NULL);
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "Main");
    CHECK(!hub_registry_entity_hidden(&r, &e));

    CHECK_EQ(patch_e(&r, "dev1_door", "{\"name\":\"Back door\",\"device_class\":\"door\",\"hidden\":true}"), HUB_OK);
    CHECK_STR(hub_registry_entity_name(&r, &e), "Back door");
    CHECK_STR(hub_registry_entity_class(&r, &e), "door");
    CHECK(hub_registry_entity_hidden(&r, &e));
    CHECK_EQ(saves, 1);
    CHECK(strstr(saved, "\"device\":\"dev1\"") != NULL);

    /* device area applies to its entities; an entity area wins; new areas are listed */
    CHECK_EQ(patch_d(&r, "dev1", "{\"name\":\"Deck sensor\",\"area\":\"Deck\"}"), HUB_OK);
    CHECK_STR(hub_registry_device_name(&r, &d), "Deck sensor");
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "Deck");
    CHECK(hub_registry_has_area(&r, "deck"));
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"area\":\"kitchen\"}"), HUB_OK);
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "kitchen");
    CHECK_EQ(hub_registry_area_count(&r), 2);

    /* bad input changes nothing */
    int before = saves;
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"name\":\"x\",\"colour\":\"red\"}"), HUB_ERR_INVALID);
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"device_class\":\"Door!\"}"), HUB_ERR_INVALID);
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"hidden\":\"yes\"}"), HUB_ERR_INVALID);
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"name\":\"0123456789012345678901234567890123456789012345678\"}"), HUB_ERR_INVALID);
    CHECK_EQ(patch_d(&r, "dev1", "{\"device_class\":\"door\"}"), HUB_ERR_INVALID); /* devices have no class */
    CHECK_EQ(patch_d(&r, "dev1", "{\"area\":\" Deck\"}"), HUB_ERR_INVALID);
    CHECK_EQ(saves, before);
    CHECK_STR(hub_registry_entity_name(&r, &e), "Back door");

    /* null / "" go back to the provider's value; with nothing left the entry goes */
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"name\":null,\"device_class\":\"\",\"hidden\":false,\"area\":null}"), HUB_OK);
    CHECK_STR(hub_registry_entity_name(&r, &e), "Binary sensor");
    CHECK(hub_registry_entity(&r, "dev1_door") == NULL);
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "Deck");

    /* export / load round trip */
    CHECK_EQ(patch_e(&r, "dev1_door", "{\"name\":\"Back door\"}"), HUB_OK);
    char *x = hub_registry_export(&r);
    hub_registry_t r2;
    hub_registry_init(&r2, NULL, NULL);
    CHECK(hub_registry_load(&r2, x));
    CHECK_STR(hub_registry_entity_name(&r2, &e), "Back door");
    CHECK_STR(hub_registry_device_name(&r2, &d), "Deck sensor");
    CHECK_EQ(hub_registry_area_count(&r2), 2);
    CHECK(!hub_registry_load(&r2, "{\"v\":2}"));
    CHECK(!hub_registry_load(&r2, "nope"));
    CHECK_STR(hub_registry_entity_name(&r2, &e), "Back door"); /* unchanged */
    /* junk inside a valid file is dropped, the rest kept */
    CHECK(hub_registry_load(&r2, "{\"v\":1,\"areas\":[\"A\",7,\"\"],\"entities\":{\"e1\":{\"name\":5,\"hidden\":true},"
                                 "\"e2\":{\"name\":7}},\"devices\":[1]}"));
    CHECK_EQ(hub_registry_area_count(&r2), 1);
    CHECK(hub_registry_entity(&r2, "e1") != NULL && hub_registry_entity(&r2, "e2") == NULL);
    free(x);
    hub_registry_free(&r2);

    /* the device leaves: its settings and its entities' go */
    hub_registry_forget_device(&r, "dev1");
    CHECK(hub_registry_device(&r, "dev1") == NULL && hub_registry_entity(&r, "dev1_door") == NULL);
    hub_registry_free(&r);
}

TEST(registry_areas)
{
    hub_registry_t r;
    hub_registry_init(&r, NULL, NULL);
    hub_device_t d = {.id = "dev1", .name = "Lamp", .area = "living room"};
    hub_entity_t e = {.unique_id = "dev1_l", .device_id = "dev1", .name = "Light", .domain = "light"};
    CHECK_EQ(hub_registry_add_area(&r, "Living Room"), HUB_OK);
    CHECK_EQ(hub_registry_add_area(&r, "living room"), HUB_OK); /* same area */
    CHECK_EQ(hub_registry_area_count(&r), 1);
    CHECK_EQ(hub_registry_add_area(&r, ""), HUB_ERR_INVALID);
    CHECK_EQ(hub_registry_add_area(&r, "a\nb"), HUB_ERR_INVALID);
    /* a provider's suggestion is matched to the area's own spelling */
    CHECK_STR(hub_registry_device_area(&r, &d), "Living Room");

    CHECK_EQ(patch_e(&r, "dev1_l", "{\"area\":\"Den\"}"), HUB_OK);
    CHECK_EQ(hub_registry_rename_area(&r, "den", "Study"), HUB_OK);
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "Study");
    CHECK(!hub_registry_has_area(&r, "Den"));
    /* renaming onto an existing area merges them */
    CHECK_EQ(hub_registry_rename_area(&r, "Study", "Living Room"), HUB_OK);
    CHECK_EQ(hub_registry_area_count(&r), 1);
    CHECK_STR(hub_registry_entity_area(&r, &e, &d), "Living Room");
    CHECK_EQ(hub_registry_rename_area(&r, "Nowhere", "X"), HUB_ERR_NOT_FOUND);
    /* deleting an area clears it from settings (and drops entries left empty) */
    CHECK_EQ(hub_registry_delete_area(&r, "living room"), HUB_OK);
    CHECK(hub_registry_entity(&r, "dev1_l") == NULL);
    CHECK_STR(hub_registry_device_area(&r, &d), "living room"); /* back to the suggestion */
    CHECK_EQ(hub_registry_delete_area(&r, "living room"), HUB_ERR_NOT_FOUND);
    for (int i = 0; i < HUB_MAX_AREAS; i++) {
        char n[24];
        snprintf(n, sizeof(n), "Room %d", i);
        CHECK_EQ(hub_registry_add_area(&r, n), HUB_OK);
    }
    CHECK_EQ(hub_registry_add_area(&r, "One more"), HUB_ERR_BUSY);
    CHECK_EQ(patch_e(&r, "dev1_l", "{\"area\":\"One more\"}"), HUB_ERR_BUSY);
    hub_registry_free(&r);
}

TEST(registry_favorites_and_area_order)
{
    hub_registry_t r;
    hub_registry_init(&r, NULL, NULL);
    hub_entity_t e = {.unique_id = "dev1_l", .device_id = "dev1", .name = "Lamp"};
    CHECK(!hub_registry_entity_favorite(&r, &e));
    CHECK_EQ(patch_e(&r, "dev1_l", "{\"favorite\":true}"), HUB_OK);
    CHECK(hub_registry_entity_favorite(&r, &e));
    CHECK_EQ(patch_e(&r, "dev1_l", "{\"favorite\":\"yes\"}"), HUB_ERR_INVALID);
    /* kept through export / load */
    char *s = hub_registry_export(&r);
    hub_registry_t r2;
    hub_registry_init(&r2, NULL, NULL);
    CHECK(hub_registry_load(&r2, s));
    CHECK(hub_registry_entity_favorite(&r2, &e));
    free(s);
    hub_registry_free(&r2);
    CHECK_EQ(patch_e(&r, "dev1_l", "{\"favorite\":null}"), HUB_OK);
    CHECK(!hub_registry_entity_favorite(&r, &e));
    CHECK(hub_registry_entity(&r, "dev1_l") == NULL); /* nothing left */
    /* area order */
    hub_registry_add_area(&r, "Kitchen");
    hub_registry_add_area(&r, "Hall");
    hub_registry_add_area(&r, "Den");
    cJSON *o = cJSON_Parse("[\"den\",\"Kitchen\",\"Nowhere\",\"Den\"]");
    CHECK_EQ(hub_registry_order_areas(&r, o), HUB_OK);
    cJSON_Delete(o);
    CHECK_EQ(hub_registry_area_count(&r), 3);
    CHECK_STR(hub_registry_area(&r, 0), "Den");
    CHECK_STR(hub_registry_area(&r, 1), "Kitchen");
    CHECK_STR(hub_registry_area(&r, 2), "Hall");
    o = cJSON_Parse("{}");
    CHECK_EQ(hub_registry_order_areas(&r, o), HUB_ERR_INVALID);
    cJSON_Delete(o);
    hub_registry_free(&r);
}
