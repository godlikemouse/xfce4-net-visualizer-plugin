/*
 * nv-demo — exercise the renderer outside the panel.
 *
 *   nv-demo --png DIR     render sample PNGs with synthetic data
 *   nv-demo               live window with real network data
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <gtk/gtk.h>
#include "nv-config.h"
#include "nv-net.h"
#include "nv-render.h"
#include "nv-conn.h"

static NvConfig *cfg;
static NvNet *net;
static gint64 t0;

static void
fake_data (void)
{
  GdkRGBA c;
  nv_config_palette (0, &c);
  g_ptr_array_add (cfg->devices, nv_device_new ("eno1", &c));
  nv_config_palette (1, &c);
  g_ptr_array_add (cfg->devices, nv_device_new ("wlp10s0", &c));
  nv_net_configure (net, cfg);

  for (gint i = 0; i < cfg->history; i++)
    for (guint k = 0; k < net->series->len; k++)
      {
        NvSeries *s = g_ptr_array_index (net->series, k);
        gdouble f = k == 0 ? 1.0 : 0.35;
        gfloat rx = f * (120000 + 90000 * sin (i * 0.37) + g_random_double () * 160000);
        gfloat tx = f * (20000 + 15000 * sin (i * 0.21 + 1) + g_random_double () * 30000);
        s->rx[s->head] = rx;
        s->tx[s->head] = tx;
        s->head = (s->head + 1) % s->cap;
        s->count = MIN (s->count + 1, s->cap);
        s->rx_rate = rx;
        s->tx_rate = tx;
        s->up = TRUE;
      }
  net->link_up = TRUE;
  net->ping_ok = TRUE;
  net->ping_done_once = TRUE;
  net->ping_ms = 14;
  net->public_ip = g_strdup ("203.0.113.42");
  net->local_ip = g_strdup ("192.168.4.243");
  net->local_iface = g_strdup ("eno1");
  net->have_home = TRUE;
  net->home_lat = 48.8498;
  net->home_lon = 2.5627;
  net->home_place = g_strdup ("Paris, FR");
  net->have_target = TRUE;
  net->target_lat = 37.77;
  net->target_lon = -122.42;
  net->target_place = g_strdup ("San Francisco, US");
  net->total_rx = 736000000;
  net->total_tx = 82300000;
}

static void
fake_point (gdouble lat, gdouble lon, const gchar *place, gdouble rate, gboolean vpn,
            gdouble active, gdouble burst)
{
  NvConnPoint *pt = g_new0 (NvConnPoint, 1);
  pt->lat = lat;
  pt->lon = lon;
  pt->place = g_strdup (place);
  pt->rate = rate;
  pt->via_vpn = vpn;
  pt->seen = -10;
  pt->active = active;
  pt->burst = burst;
  pt->sockets = 2;
  pt->label_at = -1000;
  pt->ip = g_strdup_printf ("198.51.100.%u", g_str_hash (place) % 250 + 1);
  {
    static const gchar *apps[] = { "firefox", "slack", "firefox, spotify", "steam", "chrome, slack +1" };
    pt->apps = g_strdup (apps[g_str_hash (place) % G_N_ELEMENTS (apps)]);
  }
  /* the spots table owns the points */
  g_hash_table_insert (net->conn->spots, g_strdup (place), pt);
  g_ptr_array_add (net->conn->points, pt);
}

static void
fake_traffic (gboolean vpn)
{
  nv_conn_reset (net->conn);
  fake_point (39.04, -77.49, "Ashburn, US", 1.4e6, vpn, 2.9, 2.6);
  fake_point (37.42, -122.08, "Mountain View, US", 220e3, vpn, 2.8, 2.2);
  fake_point (53.35, -6.26, "Dublin, IE", 64e3, vpn, 2.9, 2.9);
  fake_point (50.11, 8.68, "Frankfurt am Main, DE", 18e3, vpn, 2.0, -5);
  fake_point (52.37, 4.90, "Amsterdam, NL", 4e3, vpn, 1.0, -5);
  fake_point (35.68, 139.69, "Tokyo, JP", 900, vpn, -20, -30);
  fake_point (-23.55, -46.63, "São Paulo, BR", 30e3, vpn, 2.5, 2.0);
  fake_point (1.35, 103.82, "Singapore, SG", 0, vpn, -40, -50);
}

static void
download_done (const GError *err, gpointer loop)
{
  g_print ("download: %s\n", err ? err->message : "ok");
  g_main_loop_quit (loop);
}

static void
render_png (const gchar *dir, const gchar *name, gint w, gint h, gint mode, gdouble time)
{
  cairo_surface_t *s = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  cairo_t *cr = cairo_create (s);
  NvRender r = { cfg, net, time, "workstation" };
  gchar *path = g_build_filename (dir, name, NULL);

  if (mode == 0)
    nv_render_hud (cr, &r, w, h);
  else
    nv_render_panel (cr, &r, w, h, mode == 2);
  cairo_surface_write_to_png (s, path);
  g_print ("%s (%dx%d)\n", path, w, h);
  g_free (path);
  cairo_destroy (cr);
  cairo_surface_destroy (s);
}

static void
panel_png (const gchar *dir, const gchar *name, gint size, gboolean vertical)
{
  NvRender r = { cfg, net, 3.0, "workstation" };
  gint w, h;
  nv_render_panel_size (&r, size, vertical, &w, &h);
  if (!vertical && cfg->item_width > 0)
    w = cfg->item_width;
  render_png (dir, name, w, h, vertical ? 2 : 1, 3.0);
}

static gboolean
tick (gpointer area)
{
  gtk_widget_queue_draw (area);
  return G_SOURCE_CONTINUE;
}

static gboolean
sample (gpointer data)
{
  nv_net_sample (net, cfg->sample_ms / 1000.0);
  return G_SOURCE_CONTINUE;
}

static gboolean
ping (gpointer data)
{
  nv_net_ping (net, cfg->ping_host);
  return G_SOURCE_CONTINUE;
}

static gboolean
draw_cb (GtkWidget *w, cairo_t *cr, gpointer data)
{
  NvRender r = { cfg, net, (g_get_monotonic_time () - t0) / 1e6, g_get_host_name () };
  nv_render_hud (cr, &r, gtk_widget_get_allocated_width (w), gtk_widget_get_allocated_height (w));
  return TRUE;
}

int
main (int argc, char **argv)
{
  cfg = nv_config_new ();
  net = nv_net_new ();

  if (argc >= 3 && g_str_equal (argv[1], "--png"))
    {
      const gchar *dir = argv[2];
      fake_data ();
      render_png (dir, "hud.png", 320, 700, 0, 3.0);
      panel_png (dir, "panel-h28.png", 28, FALSE);
      panel_png (dir, "panel-h36.png", 36, FALSE);
      panel_png (dir, "panel-h48.png", 48, FALSE);
      panel_png (dir, "panel-v64.png", 64, TRUE);
      panel_png (dir, "panel-v128.png", 128, TRUE);
      cfg->vpn_enabled = TRUE;
      g_free (cfg->vpn_name); cfg->vpn_name = g_strdup ("Office");
      g_free (cfg->vpn_device); cfg->vpn_device = g_strdup ("wg0");
      g_free (cfg->vpn_on_cmd); cfg->vpn_on_cmd = g_strdup ("pkexec wg-quick up wg0");
      g_free (cfg->vpn_off_cmd); cfg->vpn_off_cmd = g_strdup ("pkexec wg-quick down wg0");
      g_free (net->vpn_device); net->vpn_device = g_strdup ("wg0");
      net->vpn_present = net->vpn_up = TRUE;
      net->vpn_ip = g_strdup ("10.8.0.2");
      render_png (dir, "hud-vpn-on.png", 320, 760, 0, 3.0);
      panel_png (dir, "panel-h48-vpn.png", 48, FALSE);
      net->vpn_up = FALSE;
      net->vpn_error = g_strdup ("exit 126: Request dismissed");
      render_png (dir, "hud-vpn-err.png", 320, 760, 0, 3.0);
      g_clear_pointer (&net->vpn_error, g_free);
      cfg->vpn_enabled = FALSE;
      cfg->item_width = 420;
      panel_png (dir, "panel-h48-w420.png", 48, FALSE);
      cfg->item_width = 0;
      /* panel toggles off: the popup must still show everything */
      cfg->show_globe = cfg->show_chart = cfg->show_upload = FALSE;
      cfg->show_local_ip = cfg->show_public_ip = FALSE;
      render_png (dir, "hud-panel-off.png", 320, 700, 0, 3.0);
      panel_png (dir, "panel-h48-off.png", 48, FALSE);
      cfg->show_globe = cfg->show_chart = cfg->show_upload = TRUE;
      cfg->show_local_ip = cfg->show_public_ip = TRUE;
      /* live traffic, direct */
      fake_traffic (FALSE);
      render_png (dir, "hud-traffic.png", 320, 700, 0, 3.0);
      /* VPN up: tunnel Paris -> New York, traffic leaves from there */
      cfg->vpn_enabled = TRUE;
      g_free (cfg->vpn_name); cfg->vpn_name = g_strdup ("NordLayer");
      g_free (cfg->vpn_device); cfg->vpn_device = g_strdup ("nlx0");
      g_free (net->vpn_device); net->vpn_device = g_strdup ("nlx0");
      net->vpn_present = net->vpn_up = TRUE;
      g_free (net->vpn_ip); net->vpn_ip = g_strdup ("10.6.12.2");
      net->vpn_endpoint_ip = g_strdup ("198.51.100.7");
      net->have_vpn_endpoint = TRUE;
      net->vpn_endpoint_lat = 40.71;
      net->vpn_endpoint_lon = -74.01;
      net->vpn_endpoint_place = g_strdup ("New York, US");
      net->tunnel_seen_at = 2.0;   /* just connected: its label is showing */
      fake_traffic (TRUE);
      cfg->rotation_speed = -12;   /* at t=3 the view is centred mid-Atlantic */
      render_png (dir, "hud-tunnel.png", 320, 760, 0, 3.0);
      render_png (dir, "hud-tunnel-big.png", 640, 1100, 0, 3.0);
      panel_png (dir, "panel-h48-tunnel.png", 48, FALSE);
      render_png (dir, "panel-v46-tunnel.png", 46, 300, 2, 3.0);
      cfg->rotation_speed = 6;
      net->vpn_up = FALSE;
      cfg->vpn_enabled = FALSE;
      nv_conn_reset (net->conn);
      cfg->globe_coast = TRUE;
      cfg->globe_dots = FALSE;
      render_png (dir, "hud-coast.png", 320, 700, 0, 7.0);
      return 0;
    }

  if (argc >= 3 && g_str_equal (argv[1], "--strips"))
    {
      /* fixed-length items: deskbar 46 px wide, horizontal 46 px high */
      static const gint vlen[] = { 430, 320, 240, 180, 130, 90, 60 };
      static const gint hlen[] = { 520, 380, 260, 180, 120, 70 };
      fake_data ();
      cfg->vpn_enabled = TRUE;
      g_free (cfg->vpn_name); cfg->vpn_name = g_strdup ("NordLayer");
      g_free (cfg->vpn_device); cfg->vpn_device = g_strdup ("nlx0");
      g_free (net->vpn_device); net->vpn_device = g_strdup ("nlx0");
      net->vpn_present = net->vpn_up = TRUE;
      net->vpn_ip = g_strdup ("10.8.0.2");
      for (guint i = 0; i < G_N_ELEMENTS (vlen); i++)
        {
          gchar *n = g_strdup_printf ("v46x%d.png", vlen[i]);
          render_png (argv[2], n, 46, vlen[i], 2, 3.0);
          g_free (n);
        }
      for (guint i = 0; i < G_N_ELEMENTS (hlen); i++)
        {
          gchar *n = g_strdup_printf ("h%dx46.png", hlen[i]);
          render_png (argv[2], n, hlen[i], 46, 1, 3.0);
          g_free (n);
        }
      return 0;
    }

  if (argc >= 3 && g_str_equal (argv[1], "--labels"))
    {
      /* nv-demo --labels DIR : new places appear at t=1 (four at once in
       * Europe, to test stacking); frames across the label's life */
      static const gdouble at[] = { 1.1, 1.5, 3.0, 6.3, 6.7, 7.2 };
      NvRender r = { cfg, net, 0, "workstation", NULL, NULL };
      fake_data ();
      fake_traffic (FALSE);
      fake_point (51.51, -0.13, "London, GB", 50e3, FALSE, 1.0, 1.0);
      for (guint i = 0; i < net->conn->points->len; i++)
        {
          NvConnPoint *p = g_ptr_array_index (net->conn->points, i);
          if (g_str_has_prefix (p->place, "Dublin") || g_str_has_prefix (p->place, "Frankfurt")
              || g_str_has_prefix (p->place, "Amsterdam") || g_str_has_prefix (p->place, "London"))
            p->label_at = 1.0;
          else
            p->label_at = -1000;      /* steady traffic: no label */
          p->active = 6.0;
        }
      cfg->rotation_speed = 0;
      for (guint i = 0; i < G_N_ELEMENTS (at); i++)
        {
          cairo_surface_t *sf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 320, 700);
          cairo_t *cr = cairo_create (sf);
          gchar *path = g_strdup_printf ("%s/labels-%.1f.png", argv[2], at[i]);
          r.time = at[i];
          nv_render_hud (cr, &r, 320, 700);
          cairo_surface_write_to_png (sf, path);
          g_free (path);
          cairo_destroy (cr);
          cairo_surface_destroy (sf);
        }
      return 0;
    }

  if (argc >= 3 && g_str_equal (argv[1], "--focus"))
    {
      /* nv-demo --focus DIR : scripted traffic, the camera stepped at 20 fps */
      NvGlobeCam *cam = nv_globe_cam_new ();
      NvRender r = { cfg, net, 0, "workstation", NULL, cam };
      static const gdouble shots[] = { 4, 5.5, 6, 6.5, 7, 9, 12, 12.5, 13, 13.5, 14, 14.5,
                                       15, 16, 18, 26, 30, 31, 32, 34 };
      FILE *csv = fopen (g_build_filename (argv[2], "cam.csv", NULL), "w");
      guint shot = 0;
      fake_data ();
      net->home_lat = 41.88;
      net->home_lon = -87.63;
      g_free (net->home_place);
      net->home_place = g_strdup ("Chicago, US");
      fake_traffic (FALSE);
      for (guint i = 0; i < net->conn->points->len; i++)
        ((NvConnPoint *) g_ptr_array_index (net->conn->points, i))->rate = 0;   /* quiet */
      for (gint f = 0; f <= 40 * 20; f++)
        {
          gdouble t = f / 20.0;
          r.time = t;
          if (f == 5 * 20 || f == 26 * 20)
            for (guint i = 0; i < net->conn->points->len; i++)
              {
                NvConnPoint *p = g_ptr_array_index (net->conn->points, i);
                gboolean busy = f == 5 * 20;
                if (g_str_has_prefix (p->place, "Ashburn")) p->rate = busy ? 900e3 : 0;
                else if (g_str_has_prefix (p->place, "Mountain")) p->rate = busy ? 300e3 : 0;
                else if (g_str_has_prefix (p->place, "Tokyo")) p->rate = busy ? 120e3 : 0;
                else if (g_str_has_prefix (p->place, "Frankfurt")) p->rate = busy ? 40e3 : 0;
                else p->rate = 0;
                if (busy && p->rate > 0)
                  p->active = p->burst = t;
              }
          for (guint i = 0; i < net->conn->points->len; i++)
            {
              NvConnPoint *p = g_ptr_array_index (net->conn->points, i);
              if (p->rate > 0)
                p->active = t;
            }
          nv_globe_cam_update (cam, cfg, net, t);
          fprintf (csv, "%.2f,%.3f,%.3f,%.4f\n", t, nv_globe_cam_lon (cam), nv_globe_cam_tilt (cam),
                   nv_globe_cam_zoom (cam));
          if (f % 20 == 0)
            {
              gint idx, cnt;
              const gchar *fo = nv_globe_cam_focus (cam, &idx, &cnt);
              g_print ("t=%4.1f lon=%7.1f tilt=%5.1f zoom=%4.2f  %s%s\n", t, nv_globe_cam_lon (cam),
                       nv_globe_cam_tilt (cam), nv_globe_cam_zoom (cam), fo ? fo : "(rotating)",
                       fo && cnt > 1 ? g_strdup_printf ("  [%d/%d]", idx + 1, cnt) : "");
            }
          if (shot < G_N_ELEMENTS (shots) && fabs (t - shots[shot]) < 1e-6)
            {
              cairo_surface_t *sf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 320, 700);
              cairo_t *cr = cairo_create (sf);
              gchar *path = g_strdup_printf ("%s/focus-%04.1f.png", argv[2], t);
              {
                gint64 t0 = g_get_monotonic_time ();
                for (gint k = 0; k < 10; k++)
                  nv_render_hud (cr, &r, 320, 700);
                g_print ("  render t=%4.1f zoom=%.2f: %.1f ms/frame\n", t, nv_globe_cam_zoom (cam),
                         (g_get_monotonic_time () - t0) / 10000.0);
              }
              cairo_surface_write_to_png (sf, path);
              g_free (path);
              cairo_destroy (cr);
              cairo_surface_destroy (sf);
              shot++;
            }
        }
      fclose (csv);
      nv_globe_cam_free (cam);
      return 0;
    }

  if (argc >= 2 && g_str_equal (argv[1], "--download"))
    {
      /* nv-demo --download : fetch DB-IP City Lite to nv_geoip_user_path() */
      GMainLoop *loop = g_main_loop_new (NULL, FALSE);
      gchar *dest = nv_geoip_user_path ();
      g_print ("downloading to %s\n", dest);
      nv_geoip_download (nv_net_soup (net), NULL, download_done, loop);
      g_main_loop_run (loop);
      nv_net_reload_geoip (net, "");
      g_print ("auto-found: %s (%s)\n", nv_geoip_path (net->geoip), nv_geoip_description (net->geoip));
      g_free (dest);
      return 0;
    }

  if (argc >= 4 && g_str_equal (argv[1], "--live-png"))
    {
      /* nv-demo --live-png DIR DB : real connections, offline locations only */
      NvRender r = { cfg, net, 0, "workstation" };
      g_free (cfg->geoip_path);
      cfg->geoip_path = g_strdup (argv[3]);
      cfg->manual_location = TRUE;      /* a home so arcs have a start */
      cfg->home_lat = 41.88;
      cfg->home_lon = -87.63;
      cfg->rotation_speed = 0;
      nv_net_configure (net, cfg);
      net->time_base = g_get_monotonic_time ();
      for (gint i = 0; i < 4; i++)
        {
          nv_net_sample (net, 1.5);
          g_usleep (1500000);
        }
      nv_net_sample (net, 1.5);
      r.time = (g_get_monotonic_time () - net->time_base) / 1e6;
      {
        cairo_surface_t *sf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 640, 1100);
        cairo_t *cr = cairo_create (sf);
        gchar *path = g_build_filename (argv[2], "live.png", NULL);
        nv_render_hud (cr, &r, 640, 1100);
        cairo_surface_write_to_png (sf, path);
        g_print ("%s  points=%u sockets=%d\n", path, net->conn->points->len, net->conn->n_sockets);
        g_free (path);
        cairo_destroy (cr);
        cairo_surface_destroy (sf);
      }
      return 0;
    }

  if (argc >= 5 && g_str_equal (argv[1], "--geochain"))
    {
      /* nv-demo --geochain IP_URL DB VPN(0|1) : one lookup, no network sampling */
      GMainLoop *loop = g_main_loop_new (NULL, FALSE);
      nv_net_reload_geoip (net, argv[3]);
      net->online_geo = FALSE;          /* offline locations only */
      net->vpn_up = atoi (argv[4]) != 0;
      net->changed = (NvNetChanged) (void (*)(void)) g_main_loop_quit;
      net->changed_data = loop;
      nv_net_geolocate (net, argv[2], "", NULL);
      while (net->geo_busy)
        g_main_loop_run (loop);
      g_print ("vpn=%d public=%s status=%s\n  home=%d %.2f,%.2f %s (from_lookup=%d)\n  exit=%d %.2f,%.2f %s\n",
               net->vpn_up, net->public_ip, net->geo_status, net->have_home, net->home_lat,
               net->home_lon, net->home_place, net->home_from_lookup, net->have_vpn_exit,
               net->vpn_exit_lat, net->vpn_exit_lon, net->vpn_exit_place);
      return 0;
    }

  if (argc >= 3 && g_str_equal (argv[1], "--endpoint"))
    {
      /* nv-demo --endpoint 'cmd' [db.mmdb] : parse a server address command */
      GMainLoop *loop = g_main_loop_new (NULL, FALSE);
      if (argc >= 4)
        nv_net_reload_geoip (net, argv[3]);
      net->vpn_up = TRUE;               /* pretend: no sampling here */
      net->changed = (NvNetChanged) (void (*)(void)) g_main_loop_quit;
      net->changed_data = loop;
      nv_net_vpn_endpoint (net, argv[2]);
      while (net->endpoint_busy)
        g_main_loop_run (loop);
      g_print ("ip=%s located=%d place=%s lat=%.2f lon=%.2f error=%s\n", net->vpn_endpoint_ip,
               net->have_vpn_endpoint, net->vpn_endpoint_place, net->vpn_endpoint_lat,
               net->vpn_endpoint_lon, net->endpoint_error);
      return 0;
    }

  if (argc >= 2 && g_str_equal (argv[1], "--conn"))
    {
      /* nv-demo --conn [db.mmdb] [dev,dev] : live connections for ~6 s */
      GError *err = NULL;
      NvGeoIP *db = nv_geoip_open (argc >= 3 ? argv[2] : NULL, &err);
      gchar **devs = argc >= 4 ? g_strsplit (argv[3], ",", -1) : NULL;
      NvConn *c = nv_conn_new ();
      g_print ("db: %s (%s)\n", db ? nv_geoip_path (db) : "none",
               db ? nv_geoip_description (db) : err->message);
      for (gint t = 0; t < 4; t++)
        {
          gint64 t0 = g_get_monotonic_time ();
          nv_conn_sample (c, db, (const gchar *const *) devs, "nlx0", t * 2.0, 2.0);
          g_print ("sample %d: %.2f ms, ok=%d err=%s sockets=%d unlocated=%d points=%u\n", t,
                   (g_get_monotonic_time () - t0) / 1000.0, c->ok, c->error,
                   c->n_sockets, c->n_unlocated, c->points->len);
          if (t < 3)
            g_usleep (2000000);
        }
      for (guint i = 0; i < MIN (12, c->points->len); i++)
        {
          NvConnPoint *p = g_ptr_array_index (c->points, i);
          gchar *rate = nv_format_rate (p->rate);
          g_print ("  %-24s %-10s socks=%-2d vpn=%d  apps=%s\n", p->place,
                   rate, p->sockets, p->via_vpn, p->apps);
          g_free (rate);
        }
      nv_conn_free (c);
      nv_geoip_close (db);
      g_strfreev (devs);
      return 0;
    }

  if (argc >= 2 && g_str_equal (argv[1], "--vpn-probe"))
    {
      static const gchar *devs[] = { "docker0", "wlp10s0", "bogus0" };
      static const gchar *cmds[] = { "true", "echo 'Error: interface busy' >&2; exit 3", "printf 'line1\\nfinal reason\\n'; exit 1" };
      GMainLoop *loop = g_main_loop_new (NULL, FALSE);
      cfg->vpn_enabled = TRUE;
      for (guint i = 0; i < G_N_ELEMENTS (devs); i++)
        {
          g_free (cfg->vpn_device);
          cfg->vpn_device = g_strdup (devs[i]);
          nv_net_configure (net, cfg);
          nv_net_sample (net, 1);
          g_print ("device %-8s present=%d up=%d ip=%s\n", devs[i], net->vpn_present, net->vpn_up, net->vpn_ip);
        }
      net->changed = (NvNetChanged) (void (*)(void)) g_main_loop_quit;
      net->changed_data = loop;
      for (guint i = 0; i < G_N_ELEMENTS (cmds); i++)
        {
          nv_net_vpn_run (net, cmds[i], TRUE);
          g_print ("cmd %u started busy=%d\n", i, net->vpn_busy);
          while (net->vpn_busy)
            g_main_loop_run (loop);
          g_print ("cmd %u done error=%s\n", i, net->vpn_error);
        }
      return 0;
    }

  if (argc >= 2 && g_str_equal (argv[1], "--probe"))
    {
      GMainLoop *loop = g_main_loop_new (NULL, FALSE);
      for (gint i = 2; i < argc; i++)
        {
          GdkRGBA c;
          nv_config_palette (i, &c);
          g_ptr_array_add (cfg->devices, nv_device_new (argv[i], &c));
        }
      nv_net_configure (net, cfg);
      nv_net_sample (net, 1);
      nv_net_ping (net, cfg->ping_host);
      g_timeout_add_seconds (2, (GSourceFunc) (void (*)(void)) g_main_loop_quit, loop);
      g_main_loop_run (loop);
      nv_net_sample (net, 2);
      g_print ("link_up=%d local_ip=%s ping_ok=%d ping_ms=%.2f\n", net->link_up,
               net->local_ip, net->ping_ok, net->ping_ms);
      for (guint k = 0; k < net->series->len; k++)
        {
          NvSeries *s = g_ptr_array_index (net->series, k);
          gchar *a = nv_format_rate (s->rx_rate), *b = nv_format_rate (s->tx_rate);
          g_print ("  %s present=%d up=%d ip=%s rx=%s tx=%s samples=%d\n", s->name ? s->name : "(auto)",
                   s->present, s->up, s->ipv4, a, b, s->count);
          g_free (a); g_free (b);
        }
      {
        gchar **ifs = nv_net_list_interfaces ();
        gchar *j = g_strjoinv (",", ifs);
        g_print ("interfaces: %s\n", j);
        g_free (j); g_strfreev (ifs);
      }
      nv_net_free (net);
      return 0;
    }

  gtk_init (&argc, &argv);
  t0 = g_get_monotonic_time ();
  nv_net_configure (net, cfg);
  nv_net_sample (net, 1);
  nv_net_ping (net, cfg->ping_host);
  if (argc >= 2 && g_str_equal (argv[1], "--geo"))
    nv_net_geolocate (net, cfg->ip_lookup_url, cfg->geo_lookup_url, cfg->ping_host);

  {
    GtkWidget *win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    GtkWidget *area = gtk_drawing_area_new ();
    gtk_window_set_default_size (GTK_WINDOW (win), cfg->hud_width, cfg->hud_height);
    gtk_window_set_title (GTK_WINDOW (win), "nv-demo");
    gtk_container_add (GTK_CONTAINER (win), area);
    g_signal_connect (area, "draw", G_CALLBACK (draw_cb), NULL);
    g_signal_connect (win, "destroy", G_CALLBACK (gtk_main_quit), NULL);
    g_timeout_add (1000 / cfg->fps, tick, area);
    g_timeout_add (cfg->sample_ms, sample, NULL);
    g_timeout_add_seconds (cfg->ping_interval, ping, NULL);
    gtk_widget_show_all (win);
    gtk_main ();
  }
  return 0;
}
