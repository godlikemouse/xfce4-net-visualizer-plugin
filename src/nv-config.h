/*
 * xfce4-net-visual — settings model.
 */
#pragma once

#include <gtk/gtk.h>

typedef struct {
  gchar   *name;     /* interface name, e.g. "eno1" */
  GdkRGBA  color;    /* chart line colour */
} NvDevice;

typedef enum {
  NV_CLICK_HUD,      /* click opens the full HUD popup */
  NV_CLICK_NONE,
  NV_CLICK_VPN,      /* click toggles the configured VPN */
} NvClickAction;

typedef struct {
  /* devices; empty = automatic (all non-loopback interfaces, aggregated) */
  GPtrArray *devices;          /* NvDevice* */

  /* panel elements */
  gboolean show_globe;
  gboolean show_status;        /* state word (ONLINE / OFFLINE) */
  gboolean show_local_ip;      /* internal (LAN) address */
  gboolean show_public_ip;     /* external address from the lookup */
  gboolean show_ping;
  gboolean show_rates;         /* current up/down rate text */
  gboolean show_chart;
  gboolean show_upload;        /* upper half of the chart */
  gboolean show_download;      /* lower half of the chart */
  gboolean show_background;
  gboolean show_grid;          /* faint dot grid behind everything */
  gboolean show_frame;         /* thin HUD corner brackets */

  /* globe */
  gboolean globe_mesh;         /* lat/lon wire mesh */
  gboolean globe_dots;         /* dotted land masses */
  gboolean globe_coast;        /* coastline outlines */
  gboolean globe_far_side;     /* faint far hemisphere (x-ray) */
  gboolean globe_markers;      /* home + target endpoints */
  gboolean globe_arc;          /* animated link arc home -> target */
  gboolean globe_traffic;      /* live connections as points on the map */
  gboolean globe_traffic_arcs; /* arcs from you to the busiest of them */
  gint     traffic_points;     /* most points drawn */
  gboolean globe_tunnel;       /* VPN tunnel to its endpoint */
  gboolean globe_labels;       /* label new places with location and address */
  gint     label_seconds;      /* how long a label stays before fading */
  gboolean globe_focus;        /* stop rotating and turn to busy places */
  gdouble  focus_threshold;    /* KB/s a place needs to draw the camera */
  gint     focus_dwell;        /* seconds on each busy area */
  gboolean globe_zoom;         /* while focusing, zoom in to fit the area */
  gdouble  zoom_max;           /* most magnification */
  gdouble  rotation_speed;     /* degrees per second, 0 = static */
  gdouble  tilt;               /* degrees the north pole leans toward viewer */
  gint     mesh_step;          /* degrees between mesh lines */
  gint     dot_density;        /* 1 (sparse) .. 5 (dense) */

  /* size of the panel item, 0 = automatic */
  gint     item_width;
  gint     item_height;

  /* chart */
  gint     chart_width;        /* px along the panel when the length is automatic */
  gint     history;            /* samples kept */
  gboolean chart_fill;
  gboolean chart_log;          /* logarithmic scale */

  /* look */
  GdkRGBA  fg;
  GdkRGBA  accent;
  GdkRGBA  bg;
  gchar   *font;               /* Pango family name */
  gint     fps;

  /* network */
  gint     sample_ms;
  gboolean ping_enabled;
  gchar   *ping_host;
  gint     ping_interval;      /* seconds */
  gboolean geo_enabled;        /* look up public IP / location online */
  gint     geo_interval;       /* minutes */
  gchar   *ip_lookup_url;      /* returns the public IP (JSON or plain text) */
  gchar   *geo_lookup_url;     /* location template with {ip}; "" = none */
  gboolean manual_location;
  gdouble  home_lat;
  gdouble  home_lon;
  gchar   *geoip_path;         /* offline .mmdb, "" = search */
  /* last location found with the VPN off, so the VPN exit isn't taken
   * for home */
  gboolean home_cache_valid;
  gdouble  home_cache_lat;
  gdouble  home_cache_lon;
  gchar   *home_cache_place;

  /* VPN */
  gboolean vpn_enabled;        /* VPN control configured */
  gchar   *vpn_name;           /* label, e.g. "Office" */
  gchar   *vpn_device;         /* interface whose up flag means connected */
  gchar   *vpn_on_cmd;         /* run with /bin/sh -c */
  gchar   *vpn_off_cmd;
  gchar   *vpn_endpoint_cmd;   /* optional: prints the server address */
  gboolean show_vpn;           /* VPN state line in the panel */

  /* behaviour */
  NvClickAction click_action;
  gint     hud_width;
  gint     hud_height;
} NvConfig;

typedef struct {
  const gchar *name;
  const gchar *url;
  const gchar *note;
} NvLookupPreset;

/* NULL-name terminated */
extern const NvLookupPreset nv_ip_presets[];
extern const NvLookupPreset nv_geo_presets[];

/* index of the preset whose url equals @url, or -1 (custom) */
gint      nv_lookup_preset_find (const NvLookupPreset *presets, const gchar *url);

NvConfig *nv_config_new      (void);
/* VPN control is enabled and has a device to watch */
gboolean  nv_config_vpn_ready (const NvConfig *cfg);
void      nv_config_free     (NvConfig *cfg);
gboolean  nv_config_load     (NvConfig *cfg, const gchar *file);
gboolean  nv_config_save     (const NvConfig *cfg, const gchar *file);

NvDevice *nv_device_new      (const gchar *name, const GdkRGBA *color);
void      nv_device_free     (NvDevice *dev);

/* a pleasant default colour for the n-th device */
void      nv_config_palette  (guint n, GdkRGBA *out);
