/*
 * xfce4-net-visual — globe camera.
 *
 * Rotates the globe while nothing is happening.  When live traffic crosses
 * the focus threshold it eases to a stop over the busy area (centring its
 * longitude and latitude, never zooming).  Busy places close together are
 * framed as one area; with several areas it moves between them, busiest
 * first, staying a few seconds on each, and resumes rotating once the
 * traffic dies down.
 */
#pragma once

#include "nv-config.h"
#include "nv-net.h"

typedef struct _NvGlobeCam NvGlobeCam;

NvGlobeCam  *nv_globe_cam_new    (void);
void         nv_globe_cam_free   (NvGlobeCam *cam);
/* advance to @time (seconds, the renderer clock); repeated calls with the
 * same time are free, so the panel and the HUD can share one camera */
void         nv_globe_cam_update (NvGlobeCam *cam, const NvConfig *cfg, const NvNet *net,
                                  gdouble time);
gdouble      nv_globe_cam_lon    (const NvGlobeCam *cam);
gdouble      nv_globe_cam_tilt   (const NvGlobeCam *cam);
/* 1 = whole globe; > 1 magnified (only while focusing with zoom enabled) */
gdouble      nv_globe_cam_zoom   (const NvGlobeCam *cam);
/* label of the area in focus ("Ashburn, US +2"), or NULL while rotating;
 * @index / @count (optional) give its place in the cycle */
const gchar *nv_globe_cam_focus  (const NvGlobeCam *cam, gint *index, gint *count);
