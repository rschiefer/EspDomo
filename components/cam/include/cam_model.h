/*
 * IP cameras as a hub provider (hub_provider.h): the list of cameras the user added, what is
 * known about each, and how they show up as hub devices and entities.
 *
 * Plain C, no ESP-IDF: the part that talks to the cameras over HTTP lives in the firmware
 * (main/cam.c) and reports what it learns through cam_set_*. The caller guards a cam_list_t
 * with its own lock when more than one task uses it.
 *
 * Cameras speak the Sercomm / VistaCam HTTP API: a JPEG from /img/snapshot.cgi, model and
 * firmware from /util/query.cgi, with basic auth.
 *
 * Ids: device "cam_<n>", entity "cam_<n>_camera" (domain camera), and with motion on
 * "cam_<n>_motion" (binary_sensor, motion). n is given when the camera is added and never
 * reused while it exists.
 *
 * Motion: the camera calls GET <hub>/api/cams/<id>/motion?key=<key> on each motion event (its
 * HTTP_NOTIFY setting); the sensor turns off CAM_MOTION_HOLD_S after the last one.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_provider.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

#define CAM_MAX      8
#define CAM_HOST_LEN 64
#define CAM_USER_LEN 32
#define CAM_PASS_LEN 64
#define CAM_KEY_LEN  17
#define CAM_MOTION_HOLD_S 30

typedef struct {
    char id[16];  /* "cam_3" */
    char name[HUB_NAME_LEN];
    char host[CAM_HOST_LEN]; /* "192.168.1.10" or "192.168.1.10:8080" */
    char user[CAM_USER_LEN];
    char pass[CAM_PASS_LEN];
    bool motion_on;        /* the camera sends us its motion events */
    char key[CAM_KEY_LEN]; /* secret in the motion URL (cameras can't use the web password) */
    /* motion state */
    bool motion;
    int64_t motion_at; /* last motion event (seconds, any clock), 0 = none */
    /* learnt from the camera */
    bool online;
    bool checked; /* at least one attempt was made */
    uint8_t fails; /* failed attempts in a row (one miss isn't offline: see CAM_OFFLINE_FAILS) */
    char model[32];
    char firmware[32];
    char mac[18];
    int8_t signal;           /* its own Wi-Fi signal, 1..100 % (100 strongest), 0 = not reported */
    uint8_t channel;         /* the Wi-Fi channel it reports, 0 = not known */
    bool signal_unsupported; /* the camera has no status page for it */
    int64_t signal_at;       /* when it was read (seconds since epoch) */
    /* picture settings (the hub's, not the camera's): 0 = default */
    uint8_t size;    /* snapshot.cgi size: 4 = 1280x720, 3 = 640x480, 2 = 320x240 */
    uint8_t quality; /* snapshot.cgi quality: 1 = best .. 5 = lowest */
    char error[48]; /* last failure, "" = none */
    int64_t last_image; /* time of the last good snapshot (seconds since epoch, 0 = none) */
} cam_t;

typedef struct {
    int count;
    cam_t cams[CAM_MAX];
    int next_n; /* number for the next camera's id */
} cam_list_t;

void cam_list_init(cam_list_t *l);

/* Adds a camera, or changes one when body has an "id" that exists. body: {"id"?, "name", "host",
 * "user"?, "pass"?}. A missing "pass" when changing keeps the stored one. Returns NULL and sets
 * id_out, or an error message. */
const char *cam_put(cam_list_t *l, const struct cJSON *body, char *id_out, size_t id_len);
bool cam_delete(cam_list_t *l, const char *id);
cam_t *cam_find(cam_list_t *l, const char *id);

/* [{"id","name","host","user","online","model",...}], with "pass" only when secrets */
struct cJSON *cam_list_json(const cam_list_t *l, bool secrets);
/* Replaces the list from cam_list_json(..., true) output. keep: cameras whose id and host match
 * an entry without "pass" keep their stored password (a restore from a backup). */
bool cam_list_load(cam_list_t *l, const struct cJSON *arr, const cam_list_t *keep);

/* What the camera reported (from /util/query.cgi's key=value lines); returns true if the
 * device's details changed. */
bool cam_set_info(cam_t *c, const char *query_text);
/* From /adm/wireless_status.cgi ("signal_strength=NN", "channel=N"): only those two are kept (the
 * reply also has the network name and WPS PIN). True when the signal moved by 5 or more. */
bool cam_set_signal(cam_t *c, const char *text, int64_t now);
/* Online/offline after a snapshot attempt; returns true if online changed. */
/* An online camera is shown offline only after this many failed attempts in a row: cameras on
 * weak Wi-Fi miss one now and then (the hub then retries sooner, CAM_RETRY_MS). */
#define CAM_OFFLINE_FAILS 3
#define CAM_RETRY_MS 10000
bool cam_set_result(cam_t *c, bool ok, const char *error, int64_t now);

/* Motion events. cam_motion: an event with this key (false = wrong key or motion off);
 * *changed = the sensor turned on. cam_motion_expire: turns sensors off after the hold time;
 * returns how many changed and puts their camera ids in ids[]. */
bool cam_motion(cam_t *c, const char *key, int64_t now, bool *changed);
int cam_motion_expire(cam_list_t *l, int64_t now, char ids[][16], int max);
/* Turns motion on (with a new key when it has none) or off. Returns true if it changed. */
bool cam_set_motion(cam_t *c, bool on, const char *new_key);
/* The URL path the camera calls ("/api/cams/cam_1/motion?key=...") */
void cam_motion_path(const cam_t *c, char *out, size_t len);

/* The hub provider over a list. */
int cam_device_count(void *list);
int cam_device(void *list, int i, hub_device_t *dev, hub_entity_t *entities, int max);
bool cam_state(void *list, const char *unique_id, char *state, size_t len, struct cJSON *attrs);
hub_result_t cam_service(void *list, const char *unique_id, const char *service, const struct cJSON *data);
/* The camera an id (device or entity) belongs to, NULL = none */
cam_t *cam_of(cam_list_t *l, const char *unique_id);

/* Picture settings, with defaults applied: the largest, widest picture at the best quality. */
int cam_size(const cam_t *c);
int cam_quality(const cam_t *c);
/* The snapshot URL path. live: the chosen size and quality; otherwise (dashboard pictures,
 * refreshed every few seconds) the same view at low quality, about a third of the bytes. */
void cam_snapshot_path(const cam_t *c, bool live, char *out, size_t len);

/* The camera's own settings (its get_group.cgi / set_group.cgi groups), by API name:
 *   night (VIDEO dn_sch 0 auto, 2 day, 3 night), ir_level (SYSTEM irled_lum 0 auto, 1-5),
 *   light (VIDEO color 0-5), brightness/sharpness/contrast/saturation (VIDEO exposure etc. 1-7,
 *   4 = normal), flip, mirror, timestamp (VIDEO 0/1), power_line (VIDEO 50/60),
 *   status_light (SYSTEM led_mode 0/1).
 * cam_settings_groups: the groups to read. cam_settings_json: adds the values found in one
 * group's get_group text to o. cam_settings_query: the set_group.cgi query for one group from
 * a body of new values ("" when the body sets nothing in it); returns an error or NULL. */
extern const char *const CAM_SETTING_GROUPS[2];
void cam_settings_json(const char *group, const char *text, struct cJSON *o);
const char *cam_settings_query(const char *group, const struct cJSON *body, char *out, size_t len);

/* The "Authorization" header value for a camera ("Basic ..."), "" when it has no user. */
void cam_auth_header(const cam_t *c, char *out, size_t len);

#ifdef __cplusplus
}
#endif
