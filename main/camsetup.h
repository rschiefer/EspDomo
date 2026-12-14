/*
 * Setting up a camera over Wi-Fi from the hub alone (see camsetup.c): /api/cams/setup...
 *   GET                  the progress
 *   POST {"replace"?, "pass"?, "hold"?}  start: the hub opens a WPS hotspot
 *   POST /continue       go on from "hold" (or try setting the camera's Wi-Fi again)
 *   POST /cancel         stop and close the hotspot
 *   POST /raw {"path"}   GET a page of the camera while it is on the hotspot
 */
#pragma once

#include <stdbool.h>

/* a camera is being set up (the hotspot is open) */
bool camsetup_busy(void);
int camsetup_api(const char *method, const char *rest, const char *body, char **out);
