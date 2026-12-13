/*
 * IP cameras (Sercomm / VistaCam): a hub provider (cam_model.h) whose snapshots are fetched by
 * the "cam" task and kept in PSRAM, so the web server never waits on a camera.
 *
 * A camera nobody looks at is checked once a minute; one on an open dashboard every few
 * seconds; one in the live view as fast as it answers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

struct hub_provider;
struct cJSON;

/* Loads the saved cameras. Call before zw_driver_start (the provider is handed to it). */
const struct hub_provider *cam_init(void);
/* Is a camera at this address (or with this MAC, "" = unknown) already added? */
bool cam_knows(const char *ip, const char *mac);
/* Starts fetching (after Wi-Fi is up). */
esp_err_t cam_start(void);

/* /api/cams...: returns the HTTP status, *out malloc'd JSON. Called on the web server task. */
int cam_api(const char *method, const char *path, const char *body, char **out);

/* Latest snapshot of a camera: *jpg is malloc'd (caller frees), *frame counts the images taken.
 * live: the caller shows a live view (fetch as fast as the camera answers). Waits up to
 * wait_ms for the first image. false = no such camera, or no image yet. */
bool cam_snapshot(const char *id, bool live, uint32_t wait_ms, uint8_t **jpg, size_t *len, uint32_t *frame);

/* GET /api/cams/<id>/motion?key=...: a motion event from the camera (no web password: the key
 * is the secret). Returns the HTTP status. */
int cam_motion_event(const char *id, const char *key);

/* GET http://host/path from a camera, with basic auth when user is given. *out is malloc'd
 * text (caller frees). Returns "" or what went wrong. */
const char *cam_http_text(const char *host, const char *user, const char *pass, const char *path, char **out, size_t *len);
/* A camera just set up (camsetup.c) at ip: replaces replace_id, or the camera with this MAC,
 * or is added as a new one; with user "administrator" and no password. */
const char *cam_setup_place(const char *replace_id, const char *ip, const char *mac, const char *model, char *id_out,
                            size_t id_len);

/* For the full backup: the cameras with their logins, and restoring that (an entry without a
 * password keeps the stored one when the camera is the same). */
struct cJSON *cam_backup_json(void);
bool cam_restore_json(const struct cJSON *arr);
