/*
 * xfce4-net-visual — cairo rendering of the globe, chart and HUD.
 * Independent of the panel so it can be exercised from the demo.
 */
#pragma once

#include <cairo.h>
#include "nv-config.h"
#include "nv-net.h"
#include "nv-cam.h"

typedef struct {
  const NvConfig *cfg;
  const NvNet    *net;
  gdouble         time;      /* seconds; drives rotation and pulses */
  const gchar    *hostname;  /* shown in the HUD header */
  gdouble        *vpn_hit;   /* out, optional: x,y,w,h of the HUD VPN switch (w=0: none) */
  NvGlobeCam     *cam;       /* optional: traffic-following camera; NULL = plain rotation */
} NvRender;

typedef enum {
  NV_STATE_ONLINE,
  NV_STATE_DEGRADED,
  NV_STATE_OFFLINE,
} NvState;

NvState nv_render_state      (const NvRender *r);
const gchar *nv_state_name   (NvState st);

/* natural size of the panel strip; @size is the panel thickness */
void nv_render_panel_size    (const NvRender *r, gint size, gboolean vertical,
                              gint *width, gint *height);
void nv_render_panel         (cairo_t *cr, const NvRender *r, gint width, gint height,
                              gboolean vertical);
void nv_render_hud           (cairo_t *cr, const NvRender *r, gint width, gint height);

void nv_render_globe         (cairo_t *cr, const NvRender *r,
                              gdouble cx, gdouble cy, gdouble radius);
void nv_render_chart         (cairo_t *cr, const NvRender *r,
                              gdouble x, gdouble y, gdouble w, gdouble h);

/* "VPN ON", "OFFICE OFF", "VPN …" — NULL if VPN control isn't configured */
gchar  *nv_render_vpn_text   (const NvRender *r);

/* globe centre longitude at r->time (the camera's, when there is one) */
gdouble nv_render_center_lon (const NvRender *r);
