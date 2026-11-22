/*
 * xfce4-net-visual — settings model, stored with XfceRc.
 */
#include "nv-config.h"

#include <libxfce4util/libxfce4util.h>

static const gchar *palette[] = {
  "#cfe8ef", "#4fd1ff", "#ff9e4f", "#7dff9a", "#ff5f87", "#c39bff", "#ffe066",
};

const NvLookupPreset nv_ip_presets[] = {
  { "ipinfo.io",    "https://ipinfo.io/json",       "JSON, includes location" },
  { "ifconfig.me",  "https://ifconfig.me/ip",       "plain text, address only" },
  { "ifconfig.co",  "https://ifconfig.co/json",     "JSON, includes location" },
  { "ipify",        "https://api.ipify.org",        "plain text, IPv4 only" },
  { "icanhazip",    "https://ipv4.icanhazip.com",   "plain text, IPv4 only" },
  { "ipwho.is",     "https://ipwho.is/",            "JSON, includes location" },
  { "ipapi.co",     "https://ipapi.co/json/",       "JSON, includes location" },
  { "ip-api.com",   "http://ip-api.com/json/",      "JSON, includes location; unencrypted HTTP" },
  { NULL, NULL, NULL },
};

const NvLookupPreset nv_geo_presets[] = {
  { "ipinfo.io",    "https://ipinfo.io/{ip}/json",       NULL },
  { "ipwho.is",     "https://ipwho.is/{ip}",             NULL },
  { "ipapi.co",     "https://ipapi.co/{ip}/json/",       NULL },
  { "ifconfig.co",  "https://ifconfig.co/json?ip={ip}",  NULL },
  { "ip-api.com",   "http://ip-api.com/json/{ip}",       "unencrypted HTTP" },
  { NULL, NULL, NULL },
};

gint
nv_lookup_preset_find (const NvLookupPreset *presets, const gchar *url)
{
  for (gint i = 0; presets[i].name; i++)
    if (g_strcmp0 (presets[i].url, url) == 0)
      return i;
  return -1;
}

void
nv_config_palette (guint n, GdkRGBA *out)
{
  gdk_rgba_parse (out, palette[n % G_N_ELEMENTS (palette)]);
}

NvDevice *
nv_device_new (const gchar *name, const GdkRGBA *color)
{
  NvDevice *d = g_new0 (NvDevice, 1);
  d->name = g_strdup (name);
  d->color = *color;
  return d;
}

void
nv_device_free (NvDevice *d)
{
  if (!d)
    return;
  g_free (d->name);
  g_free (d);
}

NvConfig *
nv_config_new (void)
{
  NvConfig *c = g_new0 (NvConfig, 1);
  c->devices = g_ptr_array_new_with_free_func ((GDestroyNotify) nv_device_free);

  c->show_globe = TRUE;
  c->show_status = TRUE;
  c->show_local_ip = TRUE;
  c->show_public_ip = TRUE;
  c->show_ping = TRUE;
  c->show_rates = TRUE;
  c->show_chart = TRUE;
  c->show_upload = TRUE;
  c->show_download = TRUE;
  c->show_background = TRUE;
  c->show_grid = TRUE;
  c->show_frame = TRUE;

  c->globe_mesh = TRUE;
  c->globe_dots = TRUE;
  c->globe_coast = FALSE;
  c->globe_far_side = TRUE;
  c->globe_markers = TRUE;
  c->globe_arc = TRUE;
  c->globe_traffic = TRUE;
  c->globe_traffic_arcs = TRUE;
  c->traffic_points = 24;
  c->globe_tunnel = TRUE;
  c->globe_labels = TRUE;
  c->label_seconds = 5;
  c->globe_focus = TRUE;
  c->focus_threshold = 2.0;
  c->focus_dwell = 6;
  c->globe_zoom = TRUE;
  c->zoom_max = 4.0;
  c->rotation_speed = 6.0;
  c->tilt = 20.0;
  c->mesh_step = 20;
  c->dot_density = 3;

  c->chart_width = 120;
  c->history = 90;
  c->chart_fill = TRUE;
  c->chart_log = FALSE;

  gdk_rgba_parse (&c->fg, "#cfe8ef");
  gdk_rgba_parse (&c->accent, "#4fd1ff");
  gdk_rgba_parse (&c->bg, "rgba(11,16,20,0.92)");
  c->font = g_strdup ("Noto Sans");
  c->fps = 20;

  c->sample_ms = 1000;
  c->ping_enabled = TRUE;
  c->ping_host = g_strdup ("1.1.1.1");
  c->ping_interval = 5;
  c->geo_enabled = TRUE;
  c->geo_interval = 30;
  c->ip_lookup_url = g_strdup (nv_ip_presets[0].url);
  c->geo_lookup_url = g_strdup (nv_geo_presets[0].url);
  c->manual_location = FALSE;
  c->home_lat = 0.0;
  c->home_lon = 0.0;
  c->geoip_path = g_strdup ("");
  c->home_cache_place = g_strdup ("");

  c->vpn_enabled = FALSE;
  c->vpn_name = g_strdup ("VPN");
  c->vpn_device = g_strdup ("");
  c->vpn_on_cmd = g_strdup ("");
  c->vpn_off_cmd = g_strdup ("");
  c->vpn_endpoint_cmd = g_strdup ("");
  c->show_vpn = TRUE;

  c->click_action = NV_CLICK_HUD;
  c->hud_width = 320;
  c->hud_height = 700;
  return c;
}

gboolean
nv_config_vpn_ready (const NvConfig *c)
{
  return c->vpn_enabled && c->vpn_device && *c->vpn_device;
}

void
nv_config_free (NvConfig *c)
{
  if (!c)
    return;
  g_ptr_array_unref (c->devices);
  g_free (c->font);
  g_free (c->ping_host);
  g_free (c->vpn_name);
  g_free (c->vpn_device);
  g_free (c->vpn_on_cmd);
  g_free (c->vpn_off_cmd);
  g_free (c->vpn_endpoint_cmd);
  g_free (c->geoip_path);
  g_free (c->home_cache_place);
  g_free (c->ip_lookup_url);
  g_free (c->geo_lookup_url);
  g_free (c);
}

static void
read_color (XfceRc *rc, const gchar *key, GdkRGBA *c)
{
  const gchar *v = xfce_rc_read_entry (rc, key, NULL);
  GdkRGBA tmp;
  if (v && gdk_rgba_parse (&tmp, v))
    *c = tmp;
}

static void
write_color (XfceRc *rc, const gchar *key, const GdkRGBA *c)
{
  gchar *v = gdk_rgba_to_string (c);
  xfce_rc_write_entry (rc, key, v);
  g_free (v);
}

static gdouble
read_double (XfceRc *rc, const gchar *key, gdouble def)
{
  const gchar *v = xfce_rc_read_entry (rc, key, NULL);
  return v && *v ? g_ascii_strtod (v, NULL) : def;
}

static void
write_double (XfceRc *rc, const gchar *key, gdouble val)
{
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  xfce_rc_write_entry (rc, key, g_ascii_dtostr (buf, sizeof buf, val));
}

#define RB(k) c->k = xfce_rc_read_bool_entry (rc, #k, c->k)
#define RI(k) c->k = xfce_rc_read_int_entry (rc, #k, c->k)
#define RD(k) c->k = read_double (rc, #k, c->k)
#define RS(k) do { gchar *_s = g_strdup (xfce_rc_read_entry (rc, #k, c->k)); g_free (c->k); c->k = _s; } while (0)
#define WB(k) xfce_rc_write_bool_entry (rc, #k, c->k)
#define WI(k) xfce_rc_write_int_entry (rc, #k, c->k)
#define WD(k) write_double (rc, #k, c->k)
#define WS(k) xfce_rc_write_entry (rc, #k, c->k ? c->k : "")

gboolean
nv_config_load (NvConfig *c, const gchar *file)
{
  XfceRc *rc;
  gint n;

  if (!file || !g_file_test (file, G_FILE_TEST_EXISTS))
    return FALSE;
  rc = xfce_rc_simple_open (file, TRUE);
  if (!rc)
    return FALSE;

  RB (show_globe); RB (show_status); RB (show_local_ip); RB (show_public_ip); RB (show_ping);
  RB (show_rates); RB (show_chart); RB (show_upload); RB (show_download);
  RB (show_background); RB (show_grid); RB (show_frame);
  RB (globe_mesh); RB (globe_dots); RB (globe_coast); RB (globe_far_side);
  RB (globe_markers); RB (globe_arc);
  RB (globe_traffic); RB (globe_traffic_arcs); RI (traffic_points); RB (globe_tunnel);
  RB (globe_labels); RI (label_seconds);
  RB (globe_focus); RD (focus_threshold); RI (focus_dwell);
  RB (globe_zoom); RD (zoom_max);
  RD (rotation_speed); RD (tilt); RI (mesh_step); RI (dot_density);
  RI (item_width); RI (item_height);
  RI (chart_width); RI (history); RB (chart_fill); RB (chart_log);
  read_color (rc, "fg", &c->fg);
  read_color (rc, "accent", &c->accent);
  read_color (rc, "bg", &c->bg);
  RS (font); RI (fps);
  RI (sample_ms); RB (ping_enabled); RS (ping_host); RI (ping_interval);
  RB (geo_enabled); RI (geo_interval); RB (manual_location);
  RS (ip_lookup_url); RS (geo_lookup_url);
  RD (home_lat); RD (home_lon);
  RS (geoip_path);
  RB (home_cache_valid); RD (home_cache_lat); RD (home_cache_lon); RS (home_cache_place);
  RB (vpn_enabled); RS (vpn_name); RS (vpn_device); RS (vpn_on_cmd); RS (vpn_off_cmd);
  RS (vpn_endpoint_cmd);
  RB (show_vpn);
  c->click_action = xfce_rc_read_int_entry (rc, "click_action", c->click_action);
  if (c->click_action > NV_CLICK_VPN)
    c->click_action = NV_CLICK_HUD;
  RI (hud_width); RI (hud_height);

  g_ptr_array_set_size (c->devices, 0);
  n = xfce_rc_read_int_entry (rc, "device_count", 0);
  for (gint i = 0; i < n; i++)
    {
      gchar *kn = g_strdup_printf ("device%d_name", i);
      gchar *kc = g_strdup_printf ("device%d_color", i);
      const gchar *name = xfce_rc_read_entry (rc, kn, NULL);
      if (name && *name)
        {
          GdkRGBA col;
          nv_config_palette (i, &col);
          read_color (rc, kc, &col);
          g_ptr_array_add (c->devices, nv_device_new (name, &col));
        }
      g_free (kn);
      g_free (kc);
    }
  xfce_rc_close (rc);

  /* sanity */
  c->fps = CLAMP (c->fps, 1, 60);
  c->history = CLAMP (c->history, 10, 600);
  c->sample_ms = CLAMP (c->sample_ms, 250, 10000);
  c->ping_interval = CLAMP (c->ping_interval, 1, 3600);
  c->geo_interval = CLAMP (c->geo_interval, 1, 24 * 60);
  c->mesh_step = CLAMP (c->mesh_step, 5, 45);
  c->dot_density = CLAMP (c->dot_density, 1, 5);
  c->chart_width = CLAMP (c->chart_width, 20, 1000);
  c->item_width = CLAMP (c->item_width, 0, 4000);
  c->item_height = CLAMP (c->item_height, 0, 4000);
  c->hud_width = CLAMP (c->hud_width, 200, 1200);
  c->hud_height = CLAMP (c->hud_height, 300, 1600);
  c->traffic_points = CLAMP (c->traffic_points, 1, 200);
  c->focus_threshold = CLAMP (c->focus_threshold, 0, 100000);
  c->focus_dwell = CLAMP (c->focus_dwell, 1, 120);
  c->label_seconds = CLAMP (c->label_seconds, 1, 60);
  c->zoom_max = CLAMP (c->zoom_max, 1.0, 16.0);
  if (!c->font || !*c->font)
    {
      g_free (c->font);
      c->font = g_strdup ("Sans");
    }
  return TRUE;
}

gboolean
nv_config_save (const NvConfig *c, const gchar *file)
{
  XfceRc *rc;

  if (!file)
    return FALSE;
  rc = xfce_rc_simple_open (file, FALSE);
  if (!rc)
    return FALSE;

  WB (show_globe); WB (show_status); WB (show_local_ip); WB (show_public_ip); WB (show_ping);
  WB (show_rates); WB (show_chart); WB (show_upload); WB (show_download);
  WB (show_background); WB (show_grid); WB (show_frame);
  WB (globe_mesh); WB (globe_dots); WB (globe_coast); WB (globe_far_side);
  WB (globe_markers); WB (globe_arc);
  WB (globe_traffic); WB (globe_traffic_arcs); WI (traffic_points); WB (globe_tunnel);
  WB (globe_labels); WI (label_seconds);
  WB (globe_focus); WD (focus_threshold); WI (focus_dwell);
  WB (globe_zoom); WD (zoom_max);
  WD (rotation_speed); WD (tilt); WI (mesh_step); WI (dot_density);
  WI (item_width); WI (item_height);
  WI (chart_width); WI (history); WB (chart_fill); WB (chart_log);
  write_color (rc, "fg", &c->fg);
  write_color (rc, "accent", &c->accent);
  write_color (rc, "bg", &c->bg);
  WS (font); WI (fps);
  WI (sample_ms); WB (ping_enabled); WS (ping_host); WI (ping_interval);
  WB (geo_enabled); WI (geo_interval); WB (manual_location);
  WS (ip_lookup_url); WS (geo_lookup_url);
  WD (home_lat); WD (home_lon);
  WS (geoip_path);
  WB (home_cache_valid); WD (home_cache_lat); WD (home_cache_lon); WS (home_cache_place);
  WB (vpn_enabled); WS (vpn_name); WS (vpn_device); WS (vpn_on_cmd); WS (vpn_off_cmd);
  WS (vpn_endpoint_cmd);
  WB (show_vpn);
  xfce_rc_write_int_entry (rc, "click_action", c->click_action);
  WI (hud_width); WI (hud_height);

  /* drop stale device entries from a previously longer list */
  for (gint i = c->devices->len; i < 64; i++)
    {
      gchar *kn = g_strdup_printf ("device%d_name", i);
      gchar *kc = g_strdup_printf ("device%d_color", i);
      gboolean had = xfce_rc_has_entry (rc, kn);
      xfce_rc_delete_entry (rc, kn, FALSE);
      xfce_rc_delete_entry (rc, kc, FALSE);
      g_free (kn);
      g_free (kc);
      if (!had)
        break;
    }
  xfce_rc_write_int_entry (rc, "device_count", c->devices->len);
  for (guint i = 0; i < c->devices->len; i++)
    {
      NvDevice *d = g_ptr_array_index (c->devices, i);
      gchar *kn = g_strdup_printf ("device%u_name", i);
      gchar *kc = g_strdup_printf ("device%u_color", i);
      xfce_rc_write_entry (rc, kn, d->name);
      write_color (rc, kc, &d->color);
      g_free (kn);
      g_free (kc);
    }
  xfce_rc_close (rc);
  return TRUE;
}
