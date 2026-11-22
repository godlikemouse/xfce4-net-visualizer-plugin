/*
 * xfce4-net-visual — a futuristic network monitor for the Xfce panel:
 * rotating wire-mesh globe, link state, ping and a traffic chart.
 */
#include <libxfce4panel/libxfce4panel.h>
#include <libxfce4ui/libxfce4ui.h>
#include <libxfce4util/libxfce4util.h>

#include "nv-config.h"
#include "nv-net.h"
#include "nv-render.h"

#include <math.h>

typedef struct {
  XfcePanelPlugin *plugin;
  GtkWidget *area;

  NvConfig *cfg;
  NvNet    *net;
  NvGlobeCam *cam;
  gint64    t0;
  gint64    last_sample;

  guint anim_id;
  guint sample_id;
  guint ping_id;
  guint geo_id;
  guint vpn_geo_id;    /* delayed re-lookup after the VPN changes */

  /* sticky natural size, so the strip doesn't wobble as numbers change */
  gint sticky_len;

  /* HUD popup */
  GtkWidget *hud;
  GtkWidget *hud_area;
  gint64     hud_hidden_at;

  /* properties dialog */
  GtkWidget *dialog;
  GtkWidget *dev_list;
  GtkWidget *dev_combo;
  GtkWidget *geo_box;
  GtkWidget *manual_box;
  GtkWidget *ping_box;
  GtkWidget *vpn_box;
  GtkWidget *focus_box;      /* settings that need "Focus on traffic" */
  GtkWidget *zoom_box;       /* settings that need "Zoom to fit" */
  GtkWidget *label_box;      /* settings that need "Label new places" */
  GtkWidget *vpn_button;
  GtkWidget *vpn_status;
  GtkWidget *geoip_status;
  GtkWidget *vpn_endpoint_status;
  GtkWidget *geoip_button;
  GCancellable *geoip_cancel;

  /* VPN */
  GtkWidget *vpn_item;       /* panel context-menu entry */
  gdouble    vpn_hit[4];     /* HUD switch rectangle */
  gint       last_vpn_up;    /* -1 unknown */
} NvPlugin;

static void apply_config (NvPlugin *np, gboolean devices_changed);

/* ------------------------------------------------------------------ */
/* helpers                                                             */

static gboolean
is_vertical (NvPlugin *np)
{
  return xfce_panel_plugin_get_mode (np->plugin) != XFCE_PANEL_PLUGIN_MODE_HORIZONTAL;
}

static void
render_ctx (NvPlugin *np, NvRender *r)
{
  r->cfg = np->cfg;
  r->net = np->net;
  r->time = (g_get_monotonic_time () - np->t0) / (gdouble) G_USEC_PER_SEC;
  r->hostname = g_get_host_name ();
  r->vpn_hit = NULL;
  r->cam = np->cam;
}

static void
settings_save (NvPlugin *np)
{
  gchar *file = xfce_panel_plugin_save_location (np->plugin, TRUE);
  if (file)
    nv_config_save (np->cfg, file);
  g_free (file);
}

/* ------------------------------------------------------------------ */
/* VPN                                                                 */

static gboolean
vpn_can_toggle (NvPlugin *np)
{
  const NvConfig *c = np->cfg;
  return nv_config_vpn_ready (c) && !np->net->vpn_busy
         && c->vpn_on_cmd && *c->vpn_on_cmd && c->vpn_off_cmd && *c->vpn_off_cmd;
}

static void
vpn_toggle (NvPlugin *np)
{
  gboolean on = np->net->vpn_up;
  if (!vpn_can_toggle (np))
    return;
  nv_net_vpn_run (np->net, on ? np->cfg->vpn_off_cmd : np->cfg->vpn_on_cmd, !on);
}

static void
vpn_ui_update (NvPlugin *np)
{
  const NvNet *n = np->net;
  const gchar *name = np->cfg->vpn_name && *np->cfg->vpn_name ? np->cfg->vpn_name : "VPN";
  gchar *label;

  if (np->vpn_item)
    {
      gtk_widget_set_visible (np->vpn_item, nv_config_vpn_ready (np->cfg));
      gtk_widget_set_sensitive (np->vpn_item, vpn_can_toggle (np));
      label = n->vpn_busy ? g_strdup_printf (n->vpn_busy_on ? _("Connecting %s…") : _("Disconnecting %s…"), name)
            : g_strdup_printf (n->vpn_up ? _("Disconnect %s") : _("Connect %s"), name);
      gtk_menu_item_set_label (GTK_MENU_ITEM (np->vpn_item), label);
      g_free (label);
    }

  if (np->dialog && np->vpn_status)
    {
      gchar *st;
      if (!np->cfg->vpn_enabled)
        st = g_strdup ("");
      else if (!np->cfg->vpn_device || !*np->cfg->vpn_device)
        st = g_strdup (_("Set a device to watch."));
      else if (n->vpn_busy)
        st = g_strdup (n->vpn_busy_on ? _("Connecting…") : _("Disconnecting…"));
      else if (n->vpn_error)
        st = g_strdup_printf (_("Command failed: %s"), n->vpn_error);
      else if (!n->vpn_present)
        st = g_strdup_printf (_("%s: not present (disconnected)"), np->cfg->vpn_device);
      else
        st = g_strdup_printf ("%s: %s%s%s", np->cfg->vpn_device,
                              n->vpn_up ? _("up (connected)") : _("down (disconnected)"),
                              n->vpn_ip ? "  " : "", n->vpn_ip ? n->vpn_ip : "");
      gtk_label_set_text (GTK_LABEL (np->vpn_status), st);
      g_free (st);
      gtk_button_set_label (GTK_BUTTON (np->vpn_button), n->vpn_up ? _("_Disconnect") : _("_Connect"));
      if (np->vpn_endpoint_status)
        {
          gdouble lat, lon;
          const gchar *place = NULL;
          gchar *t;
          gboolean end = nv_net_vpn_tunnel_end (n, &lat, &lon, &place);
          if (!n->vpn_up)
            t = g_strdup ("");
          else if (n->endpoint_busy)
            t = g_strdup (_("Server: asking…"));
          else if (n->vpn_endpoint_ip)
            t = g_strdup_printf (_("Server: %s · %s"), n->vpn_endpoint_ip,
                                 n->have_vpn_endpoint && place ? place : _("locating…"));
          else if (end)
            t = g_strdup_printf (_("Server: not given; VPN exit at %s%s%s"), place ? place : "?",
                                 n->endpoint_error ? " · " : "", n->endpoint_error ? n->endpoint_error : "");
          else
            t = g_strdup_printf (_("Server: unknown%s%s"), n->endpoint_error ? " · " : "",
                                 n->endpoint_error ? n->endpoint_error : "");
          gtk_label_set_text (GTK_LABEL (np->vpn_endpoint_status), t);
          g_free (t);
        }
      gtk_widget_set_sensitive (np->vpn_button, vpn_can_toggle (np));
    }
}

static void
vpn_menu_activate (GtkMenuItem *item, NvPlugin *np)
{
  vpn_toggle (np);
}

/* ------------------------------------------------------------------ */
/* size, tooltip, drawing                                              */

static void
update_size (NvPlugin *np)
{
  NvRender r;
  gint size = xfce_panel_plugin_get_size (np->plugin);
  gboolean vertical = is_vertical (np);
  /* across the panel the item can't be thicker than the panel itself */
  gint across = vertical ? np->cfg->item_width : np->cfg->item_height;
  gint along = vertical ? np->cfg->item_height : np->cfg->item_width;
  gint thickness = across > 0 ? MIN (across, size) : size;
  gint w, h, len;

  if (along > 0)
    len = along;
  else
    {
      render_ctx (np, &r);
      nv_render_panel_size (&r, thickness, vertical, &w, &h);
      np->sticky_len = MAX (np->sticky_len, vertical ? h : w);
      len = np->sticky_len;
    }
  if (vertical)
    gtk_widget_set_size_request (np->area, thickness, len);
  else
    gtk_widget_set_size_request (np->area, len, thickness);
}

static void
update_tooltip (NvPlugin *np)
{
  NvRender r;
  GString *s = g_string_new (NULL);
  NvNet *n = np->net;

  render_ctx (np, &r);
  g_string_append_printf (s, "<b>%s</b>", nv_state_name (nv_render_state (&r)));
  if (np->cfg->ping_enabled)
    {
      if (n->ping_ok)
        g_string_append_printf (s, "   ping %s %.1f ms", np->cfg->ping_host, n->ping_ms);
      else
        g_string_append_printf (s, "   ping %s: no reply", np->cfg->ping_host);
    }
  if (n->local_ip)
    g_string_append_printf (s, "\nInternal IP: %s (%s)", n->local_ip, n->local_iface ? n->local_iface : "?");
  if (n->public_ip)
    g_string_append_printf (s, "\nExternal IP: %s", n->public_ip);
  if (n->home_place)
    g_string_append_printf (s, " (%s)", n->home_place);
  for (guint i = 0; i < n->series->len; i++)
    {
      NvSeries *se = g_ptr_array_index (n->series, i);
      gchar *up = nv_format_rate (se->tx_rate), *down = nv_format_rate (se->rx_rate);
      gchar *name = g_markup_escape_text (se->name ? se->name : _("all interfaces"), -1);
      g_string_append_printf (s, "\n%s: %s%s%s   ↑ %s   ↓ %s", name,
                              !se->present ? _("missing") : se->up ? _("up") : _("down"),
                              se->ipv4 ? "  " : "", se->ipv4 ? se->ipv4 : "", up, down);
      g_free (name);
      g_free (up);
      g_free (down);
    }
  {
    NvRender rr;
    gchar *v;
    render_ctx (np, &rr);
    v = nv_render_vpn_text (&rr);
    if (v)
      {
        gchar *e = g_markup_escape_text (v, -1);
        g_string_append_printf (s, "\n%s (%s)", e, np->cfg->vpn_device);
        if (n->vpn_error && !n->vpn_busy)
          {
            gchar *ee = g_markup_escape_text (n->vpn_error, -1);
            g_string_append_printf (s, " — %s", ee);
            g_free (ee);
          }
        g_free (e);
        g_free (v);
      }
  }
  {
    gdouble lat, lon;
    const gchar *place = NULL;
    if (nv_net_vpn_tunnel_end (n, &lat, &lon, &place))
      {
        gchar *e = g_markup_escape_text (place ? place : "?", -1);
        g_string_append_printf (s, "\n%s: %s%s%s%s", n->have_vpn_endpoint ? _("VPN server") : _("VPN exit"), e,
                                n->vpn_endpoint_ip ? " (" : "", n->vpn_endpoint_ip ? n->vpn_endpoint_ip : "",
                                n->vpn_endpoint_ip ? ")" : "");
        g_free (e);
      }
  }
  if (np->cfg->globe_traffic && n->conn)
    {
      gint shown = 0, live = 0;
      for (guint i = 0; i < n->conn->points->len; i++)
        if (((NvConnPoint *) g_ptr_array_index (n->conn->points, i))->sockets > 0)
          live++;
      if (!n->geoip)
        g_string_append_printf (s, "\n%s", _("Live traffic: no location database"));
      else
        g_string_append_printf (s, ngettext ("\nLive traffic: %d place, %d connections",
                                             "\nLive traffic: %d places, %d connections", live),
                                live, n->conn->n_sockets);
      for (guint i = 0; i < n->conn->points->len && shown < 4; i++)
        {
          NvConnPoint *pt = g_ptr_array_index (n->conn->points, i);
          gchar *rate, *e;
          if (pt->sockets == 0 || pt->rate < 1)
            break;
          rate = nv_format_rate (pt->rate);
          e = g_markup_escape_text (pt->place ? pt->place : "?", -1);
          {
            gchar *apps = pt->apps ? g_markup_escape_text (pt->apps, -1) : NULL;
            g_string_append_printf (s, "\n   %s  %s%s%s%s", e, rate, pt->via_vpn ? "  (VPN)" : "",
                                    apps ? "  · " : "", apps ? apps : "");
            g_free (apps);
          }
          g_free (rate);
          g_free (e);
          shown++;
        }
    }
  gtk_widget_set_tooltip_markup (np->area, s->str);
  g_string_free (s, TRUE);
}

static gboolean
area_draw (GtkWidget *w, cairo_t *cr, NvPlugin *np)
{
  NvRender r;
  render_ctx (np, &r);
  nv_render_panel (cr, &r, gtk_widget_get_allocated_width (w),
                   gtk_widget_get_allocated_height (w), is_vertical (np));
  return TRUE;
}

static gboolean
hud_draw (GtkWidget *w, cairo_t *cr, NvPlugin *np)
{
  NvRender r;
  render_ctx (np, &r);
  cairo_set_operator (cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba (cr, 0, 0, 0, 0);
  cairo_paint (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_OVER);
  r.vpn_hit = np->vpn_hit;
  nv_render_hud (cr, &r, gtk_widget_get_allocated_width (w), gtk_widget_get_allocated_height (w));
  return TRUE;
}

static gboolean
hud_visible (NvPlugin *np)
{
  return np->hud && gtk_widget_get_visible (np->hud);
}

static void
redraw (NvPlugin *np)
{
  gtk_widget_queue_draw (np->area);
  if (hud_visible (np))
    gtk_widget_queue_draw (np->hud_area);
}

/* ------------------------------------------------------------------ */
/* timers                                                              */

static gboolean
anim_tick (gpointer data)
{
  redraw (data);
  return G_SOURCE_CONTINUE;
}

static gboolean
vpn_geo_tick (gpointer data)
{
  NvPlugin *np = data;
  np->vpn_geo_id = 0;
  if (np->cfg->geo_enabled)
    nv_net_geolocate (np->net, np->cfg->ip_lookup_url, np->cfg->geo_lookup_url,
                      np->cfg->ping_enabled ? np->cfg->ping_host : NULL);
  return G_SOURCE_REMOVE;
}

/* the VPN came up or went down (@transition), or its state is first seen */
static void
vpn_changed (NvPlugin *np, gboolean transition)
{
  if (np->net->vpn_up)
    nv_net_vpn_endpoint (np->net, np->cfg->vpn_endpoint_cmd);
  if (!transition)
    return;
  /* routes changed: re-check latency now and the external address once
   * the tunnel carries traffic */
  if (np->cfg->ping_enabled)
    nv_net_ping (np->net, np->cfg->ping_host);
  g_clear_handle_id (&np->vpn_geo_id, g_source_remove);
  np->vpn_geo_id = g_timeout_add_seconds (4, vpn_geo_tick, np);
}

static gboolean
sample_tick (gpointer data)
{
  NvPlugin *np = data;
  gint64 now = g_get_monotonic_time ();
  gdouble dt = np->last_sample ? (now - np->last_sample) / (gdouble) G_USEC_PER_SEC
                               : np->cfg->sample_ms / 1000.0;
  np->last_sample = now;
  nv_net_sample (np->net, dt);
  if (nv_config_vpn_ready (np->cfg))
    {
      gint up = np->net->vpn_up ? 1 : 0;
      if (up != np->last_vpn_up)
        vpn_changed (np, np->last_vpn_up >= 0);
      np->last_vpn_up = up;
    }
  else
    np->last_vpn_up = -1;
  update_size (np);
  update_tooltip (np);
  vpn_ui_update (np);
  redraw (np);
  return G_SOURCE_CONTINUE;
}

static gboolean
ping_tick (gpointer data)
{
  NvPlugin *np = data;
  nv_net_ping (np->net, np->cfg->ping_host);
  return G_SOURCE_CONTINUE;
}

static gboolean
geo_tick (gpointer data)
{
  NvPlugin *np = data;
  if (np->net->vpn_up && nv_config_vpn_ready (np->cfg))
    nv_net_vpn_endpoint (np->net, np->cfg->vpn_endpoint_cmd);
  nv_net_geolocate (np->net, np->cfg->ip_lookup_url, np->cfg->geo_lookup_url,
                    np->cfg->ping_enabled ? np->cfg->ping_host : NULL);
  return G_SOURCE_CONTINUE;
}

static void lookup_status_update (NvPlugin *np);
static void geoip_status_update (NvPlugin *np);

static void
net_changed (gpointer data)
{
  NvPlugin *np = data;
  NvNet *n = np->net;
  NvConfig *c = np->cfg;

  /* remember where we are without the VPN, so a lookup through the
   * tunnel can't move "home" to the VPN exit */
  if (n->home_from_lookup)
    {
      n->home_from_lookup = FALSE;
      if (!c->home_cache_valid || fabs (c->home_cache_lat - n->home_lat) > 0.01
          || fabs (c->home_cache_lon - n->home_lon) > 0.01
          || g_strcmp0 (c->home_cache_place, n->home_place ? n->home_place : "") != 0)
        {
          c->home_cache_valid = TRUE;
          c->home_cache_lat = n->home_lat;
          c->home_cache_lon = n->home_lon;
          g_free (c->home_cache_place);
          c->home_cache_place = g_strdup (n->home_place ? n->home_place : "");
          settings_save (np);
        }
    }
  lookup_status_update (np);
  geoip_status_update (np);
  vpn_ui_update (np);
  update_tooltip (np);
  redraw (np);
}

static gboolean
wants_animation (NvPlugin *np)
{
  const NvConfig *c = np->cfg;
  /* the popup always shows the globe, even when the panel doesn't */
  return (c->show_globe || hud_visible (np))
         && (c->rotation_speed != 0.0 || c->globe_markers || c->globe_traffic || c->globe_tunnel);
}

static void
stop_timers (NvPlugin *np)
{
  g_clear_handle_id (&np->anim_id, g_source_remove);
  g_clear_handle_id (&np->sample_id, g_source_remove);
  g_clear_handle_id (&np->ping_id, g_source_remove);
  g_clear_handle_id (&np->geo_id, g_source_remove);
  g_clear_handle_id (&np->vpn_geo_id, g_source_remove);
}

static void
restart_animation (NvPlugin *np)
{
  g_clear_handle_id (&np->anim_id, g_source_remove);
  if (wants_animation (np))
    np->anim_id = g_timeout_add_full (G_PRIORITY_LOW, 1000 / np->cfg->fps, anim_tick, np, NULL);
}

static void
restart_timers (NvPlugin *np, gboolean network_changed)
{
  const NvConfig *c = np->cfg;

  g_clear_handle_id (&np->sample_id, g_source_remove);
  np->sample_id = g_timeout_add (c->sample_ms, sample_tick, np);
  restart_animation (np);

  if (network_changed)
    {
      g_clear_handle_id (&np->ping_id, g_source_remove);
      g_clear_handle_id (&np->geo_id, g_source_remove);
      if (c->ping_enabled)
        {
          np->ping_id = g_timeout_add_seconds (c->ping_interval, ping_tick, np);
          ping_tick (np);
        }
      else
        {
          np->net->ping_ok = FALSE;
          np->net->ping_done_once = FALSE;
        }
      if (c->geo_enabled)
        {
          np->geo_id = g_timeout_add_seconds (c->geo_interval * 60, geo_tick, np);
          geo_tick (np);
        }
      else
        {
          g_clear_pointer (&np->net->public_ip, g_free);
          g_clear_pointer (&np->net->home_place, g_free);
          g_clear_pointer (&np->net->geo_status, g_free);
          np->net->have_target = FALSE;
          if (!c->manual_location)
            np->net->have_home = FALSE;
          nv_net_set_home_cache (np->net, c->home_cache_valid, c->home_cache_lat,
                                 c->home_cache_lon, c->home_cache_place);
        }
      /* the endpoint command may have changed */
      if (np->net->vpn_up && nv_config_vpn_ready (c))
        {
          g_clear_pointer (&np->net->vpn_endpoint_ip, g_free);
          np->net->have_vpn_endpoint = FALSE;
          nv_net_vpn_endpoint (np->net, c->vpn_endpoint_cmd);
        }
    }
}

/* ------------------------------------------------------------------ */
/* HUD popup                                                           */

static void
hud_hide (NvPlugin *np)
{
  if (!hud_visible (np))
    return;
  gtk_widget_hide (np->hud);
  np->hud_hidden_at = g_get_monotonic_time ();
  xfce_panel_plugin_block_autohide (np->plugin, FALSE);
  restart_animation (np);
}

static gboolean
hud_focus_out (GtkWidget *w, GdkEventFocus *e, NvPlugin *np)
{
  hud_hide (np);
  return FALSE;
}

static gboolean
hud_key_press (GtkWidget *w, GdkEventKey *e, NvPlugin *np)
{
  if (e->keyval == GDK_KEY_Escape)
    {
      hud_hide (np);
      return TRUE;
    }
  return FALSE;
}

static gboolean
hud_button_press (GtkWidget *w, GdkEventButton *e, NvPlugin *np)
{
  gdouble *h = np->vpn_hit;
  if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
    return TRUE;
  if (h[2] > 0 && e->x >= h[0] && e->x <= h[0] + h[2] && e->y >= h[1] && e->y <= h[1] + h[3])
    {
      vpn_toggle (np);   /* the switch keeps the HUD open */
      gtk_widget_queue_draw (np->hud_area);
    }
  else
    hud_hide (np);
  return TRUE;
}

static void
hud_create (NvPlugin *np)
{
  GdkScreen *screen;
  GdkVisual *visual;

  np->hud = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_window_set_decorated (GTK_WINDOW (np->hud), FALSE);
  gtk_window_set_resizable (GTK_WINDOW (np->hud), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (np->hud), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (np->hud), TRUE);
  gtk_window_set_type_hint (GTK_WINDOW (np->hud), GDK_WINDOW_TYPE_HINT_UTILITY);
  gtk_window_set_keep_above (GTK_WINDOW (np->hud), TRUE);
  gtk_window_stick (GTK_WINDOW (np->hud));
  gtk_widget_set_app_paintable (np->hud, TRUE);

  screen = gtk_widget_get_screen (np->hud);
  visual = gdk_screen_get_rgba_visual (screen);
  if (visual && gdk_screen_is_composited (screen))
    gtk_widget_set_visual (np->hud, visual);

  np->hud_area = gtk_drawing_area_new ();
  gtk_widget_add_events (np->hud_area, GDK_BUTTON_PRESS_MASK);
  gtk_container_add (GTK_CONTAINER (np->hud), np->hud_area);
  g_signal_connect (np->hud_area, "draw", G_CALLBACK (hud_draw), np);
  g_signal_connect (np->hud_area, "button-press-event", G_CALLBACK (hud_button_press), np);
  g_signal_connect (np->hud, "focus-out-event", G_CALLBACK (hud_focus_out), np);
  g_signal_connect (np->hud, "key-press-event", G_CALLBACK (hud_key_press), np);
  g_signal_connect (np->hud, "delete-event", G_CALLBACK (gtk_widget_hide_on_delete), NULL);
  gtk_widget_show (np->hud_area);
}

static void
hud_show (NvPlugin *np)
{
  gint x, y;

  if (!np->hud)
    hud_create (np);
  gtk_widget_set_size_request (np->hud_area, np->cfg->hud_width, np->cfg->hud_height);
  gtk_window_resize (GTK_WINDOW (np->hud), np->cfg->hud_width, np->cfg->hud_height);
  gtk_window_set_screen (GTK_WINDOW (np->hud), gtk_widget_get_screen (np->area));
  gtk_widget_realize (np->hud);
  xfce_panel_plugin_position_widget (np->plugin, np->hud, np->area, &x, &y);
  gtk_window_move (GTK_WINDOW (np->hud), x, y);
  gtk_window_present_with_time (GTK_WINDOW (np->hud), gtk_get_current_event_time ());
  xfce_panel_plugin_block_autohide (np->plugin, TRUE);
  restart_animation (np);
}

static gboolean
area_button_press (GtkWidget *w, GdkEventButton *e, NvPlugin *np)
{
  if (e->type != GDK_BUTTON_PRESS)
    return FALSE;
  if (e->button == 2 && nv_config_vpn_ready (np->cfg))
    {
      vpn_toggle (np);
      return TRUE;
    }
  if (e->button != 1)
    return FALSE;
  if (np->cfg->click_action == NV_CLICK_VPN)
    {
      vpn_toggle (np);
      return TRUE;
    }
  if (np->cfg->click_action != NV_CLICK_HUD)
    return FALSE;
  if (hud_visible (np))
    hud_hide (np);
  else if (g_get_monotonic_time () - np->hud_hidden_at > 300 * 1000)
    hud_show (np);   /* else: the click that focused-out the HUD */
  return TRUE;
}

/* ------------------------------------------------------------------ */
/* properties dialog: generic bound widgets                            */

typedef enum { BIND_LIVE, BIND_NETWORK, BIND_DEVICES } BindKind;

static NvPlugin *
dlg_plugin (GtkWidget *w)
{
  return g_object_get_data (G_OBJECT (gtk_widget_get_toplevel (w)), "nv-plugin");
}

static void
bound_changed (GtkWidget *w, BindKind kind)
{
  NvPlugin *np = dlg_plugin (w);
  if (np)
    {
      if (kind == BIND_NETWORK)
        {
          g_object_set_data (G_OBJECT (np->dialog), "nv-network-dirty", GINT_TO_POINTER (1));
          apply_config (np, FALSE);
        }
      else
        apply_config (np, kind == BIND_DEVICES);
    }
}

static void
check_toggled (GtkToggleButton *b, gpointer kind)
{
  gboolean *field = g_object_get_data (G_OBJECT (b), "field");
  NvPlugin *np = dlg_plugin (GTK_WIDGET (b));
  *field = gtk_toggle_button_get_active (b);
  bound_changed (GTK_WIDGET (b), GPOINTER_TO_INT (kind));
  /* switching ping / lookup on or off takes effect right away; typed
   * values (host, intervals) wait for the dialog to close */
  if (np && GPOINTER_TO_INT (kind) == BIND_NETWORK)
    restart_timers (np, TRUE);
}

static GtkWidget *
check_new (const gchar *label, gboolean *field, BindKind kind)
{
  GtkWidget *b = gtk_check_button_new_with_mnemonic (label);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (b), *field);
  g_object_set_data (G_OBJECT (b), "field", field);
  g_signal_connect (b, "toggled", G_CALLBACK (check_toggled), GINT_TO_POINTER (kind));
  return b;
}

static void
spin_changed (GtkSpinButton *s, gpointer kind)
{
  gpointer field = g_object_get_data (G_OBJECT (s), "field");
  if (g_object_get_data (G_OBJECT (s), "is-int"))
    *(gint *) field = gtk_spin_button_get_value_as_int (s);
  else
    *(gdouble *) field = gtk_spin_button_get_value (s);
  bound_changed (GTK_WIDGET (s), GPOINTER_TO_INT (kind));
}

static GtkWidget *
spin_new (gdouble min, gdouble max, gdouble step, gint digits, gpointer field, gboolean is_int,
          BindKind kind)
{
  GtkWidget *s = gtk_spin_button_new_with_range (min, max, step);
  gtk_spin_button_set_digits (GTK_SPIN_BUTTON (s), digits);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (s), is_int ? *(gint *) field : *(gdouble *) field);
  g_object_set_data (G_OBJECT (s), "field", field);
  if (is_int)
    g_object_set_data (G_OBJECT (s), "is-int", GINT_TO_POINTER (1));
  g_signal_connect (s, "value-changed", G_CALLBACK (spin_changed), GINT_TO_POINTER (kind));
  return s;
}

static void
color_set (GtkColorButton *b, gpointer kind)
{
  GdkRGBA *field = g_object_get_data (G_OBJECT (b), "field");
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (b), field);
  bound_changed (GTK_WIDGET (b), GPOINTER_TO_INT (kind));
}

static GtkWidget *
color_new (GdkRGBA *field, gboolean alpha, BindKind kind)
{
  GtkWidget *b = gtk_color_button_new_with_rgba (field);
  gtk_color_chooser_set_use_alpha (GTK_COLOR_CHOOSER (b), alpha);
  g_object_set_data (G_OBJECT (b), "field", field);
  g_signal_connect (b, "color-set", G_CALLBACK (color_set), GINT_TO_POINTER (kind));
  return b;
}

static void
entry_changed (GtkEntry *e, gpointer kind)
{
  gchar **field = g_object_get_data (G_OBJECT (e), "field");
  g_free (*field);
  *field = g_strstrip (g_strdup (gtk_entry_get_text (e)));
  bound_changed (GTK_WIDGET (e), GPOINTER_TO_INT (kind));
}

static GtkWidget *
entry_new (gchar **field, BindKind kind)
{
  GtkWidget *e = gtk_entry_new ();
  gtk_entry_set_text (GTK_ENTRY (e), *field ? *field : "");
  g_object_set_data (G_OBJECT (e), "field", field);
  g_signal_connect (e, "changed", G_CALLBACK (entry_changed), GINT_TO_POINTER (kind));
  return e;
}

static GtkWidget *
label_new (const gchar *text)
{
  GtkWidget *l = gtk_label_new_with_mnemonic (text);
  gtk_label_set_xalign (GTK_LABEL (l), 0.0);
  return l;
}

/* a titled section containing a grid; returns the grid */
static GtkWidget *
section (GtkWidget *box, const gchar *title)
{
  GtkWidget *frame, *grid;
  gchar *markup = g_markup_printf_escaped ("<b>%s</b>", title);
  GtkWidget *lbl = gtk_label_new (NULL);

  gtk_label_set_markup (GTK_LABEL (lbl), markup);
  g_free (markup);
  frame = gtk_frame_new (NULL);
  gtk_frame_set_label_widget (GTK_FRAME (frame), lbl);
  gtk_frame_set_shadow_type (GTK_FRAME (frame), GTK_SHADOW_NONE);
  grid = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
  gtk_grid_set_column_spacing (GTK_GRID (grid), 12);
  gtk_widget_set_margin_start (grid, 12);
  gtk_widget_set_margin_top (grid, 6);
  gtk_container_add (GTK_CONTAINER (frame), grid);
  gtk_box_pack_start (GTK_BOX (box), frame, FALSE, FALSE, 0);
  return grid;
}

static void
grid_row (GtkWidget *grid, gint row, const gchar *label, GtkWidget *w)
{
  GtkWidget *l = label_new (label);
  gtk_label_set_mnemonic_widget (GTK_LABEL (l), w);
  gtk_grid_attach (GTK_GRID (grid), l, 0, row, 1, 1);
  gtk_widget_set_hexpand (w, FALSE);
  gtk_widget_set_halign (w, GTK_ALIGN_START);
  gtk_grid_attach (GTK_GRID (grid), w, 1, row, 1, 1);
}

static GtkWidget *
page_box (GtkWidget *notebook, const gchar *title)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 14);
  GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_container_set_border_width (GTK_CONTAINER (box), 12);
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height (GTK_SCROLLED_WINDOW (scroll), TRUE);
  gtk_container_add (GTK_CONTAINER (scroll), box);
  gtk_notebook_append_page (GTK_NOTEBOOK (notebook), scroll, gtk_label_new (title));
  return box;
}

/* ------------------------------------------------------------------ */
/* properties dialog: devices                                          */

static void devices_refresh (NvPlugin *np);

static gchar *
read_operstate_text (const gchar *iface)
{
  gchar *path = g_build_filename ("/sys/class/net", iface, "operstate", NULL);
  gchar *txt = NULL;
  if (!g_file_get_contents (path, &txt, NULL, NULL))
    txt = g_strdup (_("not present"));
  g_strstrip (txt);
  g_free (path);
  return txt;
}

static void
device_color_set (GtkColorButton *b, NvPlugin *np)
{
  NvDevice *d = g_object_get_data (G_OBJECT (b), "device");
  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (b), &d->color);
  apply_config (np, TRUE);
}

static void
device_move (NvPlugin *np, NvDevice *d, gint delta)
{
  GPtrArray *a = np->cfg->devices;
  guint i;
  if (!g_ptr_array_find (a, d, &i))
    return;
  if ((gint) i + delta < 0 || i + delta >= a->len)
    return;
  a->pdata[i] = a->pdata[i + delta];
  a->pdata[i + delta] = d;
  devices_refresh (np);
  apply_config (np, TRUE);
}

static void
device_up (GtkButton *b, NvPlugin *np)
{
  device_move (np, g_object_get_data (G_OBJECT (b), "device"), -1);
}

static void
device_down (GtkButton *b, NvPlugin *np)
{
  device_move (np, g_object_get_data (G_OBJECT (b), "device"), +1);
}

static void
device_remove (GtkButton *b, NvPlugin *np)
{
  g_ptr_array_remove (np->cfg->devices, g_object_get_data (G_OBJECT (b), "device"));
  devices_refresh (np);
  apply_config (np, TRUE);
}

static GtkWidget *
icon_button (const gchar *icon, const gchar *tip)
{
  GtkWidget *b = gtk_button_new_from_icon_name (icon, GTK_ICON_SIZE_BUTTON);
  gtk_button_set_relief (GTK_BUTTON (b), GTK_RELIEF_NONE);
  gtk_widget_set_tooltip_text (b, tip);
  return b;
}

static void
devices_refresh (NvPlugin *np)
{
  GList *children = gtk_container_get_children (GTK_CONTAINER (np->dev_list));
  for (GList *l = children; l; l = l->next)
    gtk_widget_destroy (l->data);
  g_list_free (children);

  if (np->cfg->devices->len == 0)
    {
      GtkWidget *l = gtk_label_new (_("No devices added — all physical interfaces are combined."));
      gtk_style_context_add_class (gtk_widget_get_style_context (l), "dim-label");
      gtk_widget_set_margin_top (l, 8);
      gtk_widget_set_margin_bottom (l, 8);
      gtk_list_box_insert (GTK_LIST_BOX (np->dev_list), l, -1);
    }

  for (guint i = 0; i < np->cfg->devices->len; i++)
    {
      NvDevice *d = g_ptr_array_index (np->cfg->devices, i);
      GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
      GtkWidget *color = gtk_color_button_new_with_rgba (&d->color);
      GtkWidget *name = label_new (d->name);
      GtkWidget *up = icon_button ("go-up-symbolic", _("Move up"));
      GtkWidget *down = icon_button ("go-down-symbolic", _("Move down"));
      GtkWidget *rm = icon_button ("list-remove-symbolic", _("Remove device"));
      gchar *state = read_operstate_text (d->name);

      gtk_container_set_border_width (GTK_CONTAINER (row), 4);
      gtk_widget_set_tooltip_text (color, _("Chart line colour"));
      gtk_widget_set_hexpand (name, TRUE);
      g_object_set_data (G_OBJECT (color), "device", d);
      g_object_set_data (G_OBJECT (up), "device", d);
      g_object_set_data (G_OBJECT (down), "device", d);
      g_object_set_data (G_OBJECT (rm), "device", d);
      gtk_widget_set_sensitive (up, i > 0);
      gtk_widget_set_sensitive (down, i + 1 < np->cfg->devices->len);
      g_signal_connect (color, "color-set", G_CALLBACK (device_color_set), np);
      g_signal_connect (up, "clicked", G_CALLBACK (device_up), np);
      g_signal_connect (down, "clicked", G_CALLBACK (device_down), np);
      g_signal_connect (rm, "clicked", G_CALLBACK (device_remove), np);

      gtk_box_pack_start (GTK_BOX (row), color, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (row), name, TRUE, TRUE, 0);
      {
        GtkWidget *st = gtk_label_new (state);
        gtk_style_context_add_class (gtk_widget_get_style_context (st), "dim-label");
        gtk_box_pack_start (GTK_BOX (row), st, FALSE, FALSE, 0);
      }
      gtk_box_pack_start (GTK_BOX (row), up, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (row), down, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (row), rm, FALSE, FALSE, 0);
      gtk_list_box_insert (GTK_LIST_BOX (np->dev_list), row, -1);
      g_free (state);
    }
  gtk_widget_show_all (np->dev_list);
}

static void
device_add (GtkWidget *w, NvPlugin *np)
{
  GtkWidget *entry = gtk_bin_get_child (GTK_BIN (np->dev_combo));
  gchar *name = g_strstrip (g_strdup (gtk_entry_get_text (GTK_ENTRY (entry))));
  GdkRGBA col;

  if (*name)
    {
      for (guint i = 0; i < np->cfg->devices->len; i++)
        if (g_strcmp0 (((NvDevice *) g_ptr_array_index (np->cfg->devices, i))->name, name) == 0)
          {
            g_free (name);
            return;   /* already present */
          }
      nv_config_palette (np->cfg->devices->len, &col);
      g_ptr_array_add (np->cfg->devices, nv_device_new (name, &col));
      gtk_entry_set_text (GTK_ENTRY (entry), "");
      devices_refresh (np);
      apply_config (np, TRUE);
    }
  g_free (name);
}

/* ------------------------------------------------------------------ */
/* properties dialog                                                   */

static void
font_set (GtkFontButton *b, NvPlugin *np)
{
  gchar *family = NULL;
  PangoFontFamily *fam = gtk_font_chooser_get_font_family (GTK_FONT_CHOOSER (b));
  if (fam)
    family = g_strdup (pango_font_family_get_name (fam));
  else
    {
      PangoFontDescription *fd = gtk_font_chooser_get_font_desc (GTK_FONT_CHOOSER (b));
      family = g_strdup (fd ? pango_font_description_get_family (fd) : "Sans");
      if (fd)
        pango_font_description_free (fd);
    }
  g_free (np->cfg->font);
  np->cfg->font = family;
  apply_config (np, FALSE);
}

static void
click_changed (GtkComboBox *c, NvPlugin *np)
{
  static const NvClickAction map[] = { NV_CLICK_HUD, NV_CLICK_VPN, NV_CLICK_NONE };
  gint i = gtk_combo_box_get_active (c);
  np->cfg->click_action = map[CLAMP (i, 0, 2)];
  apply_config (np, FALSE);
}

static void
sync_sensitivity (NvPlugin *np)
{
  if (!np->dialog)
    return;
  gtk_widget_set_sensitive (np->ping_box, np->cfg->ping_enabled);
  gtk_widget_set_sensitive (np->geo_box, np->cfg->geo_enabled);
  gtk_widget_set_sensitive (np->manual_box, np->cfg->manual_location);
  gtk_widget_set_sensitive (np->vpn_box, np->cfg->vpn_enabled);
  if (np->focus_box)
    gtk_widget_set_sensitive (np->focus_box, np->cfg->globe_focus && np->cfg->globe_traffic);
  if (np->zoom_box)
    gtk_widget_set_sensitive (np->zoom_box, np->cfg->globe_zoom);
  if (np->label_box)
    gtk_widget_set_sensitive (np->label_box, np->cfg->globe_labels && np->cfg->globe_traffic);
  lookup_status_update (np);
  vpn_ui_update (np);
}

static void
dialog_response (GtkWidget *dlg, gint response, NvPlugin *np)
{
  gboolean net_dirty = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (dlg), "nv-network-dirty"));
  np->dialog = NULL;
  np->vpn_status = np->vpn_button = NULL;
  np->geoip_status = np->geoip_button = NULL;
  np->vpn_endpoint_status = NULL;
  np->focus_box = np->zoom_box = np->label_box = NULL;
  gtk_widget_destroy (dlg);
  xfce_panel_plugin_unblock_menu (np->plugin);
  if (net_dirty)
    restart_timers (np, TRUE);   /* ping host / lookup changes take effect now */
  settings_save (np);
}

static void
build_appearance (NvPlugin *np, GtkWidget *nb)
{
  NvConfig *c = np->cfg;
  GtkWidget *box = page_box (nb, _("Appearance"));
  GtkWidget *g, *frame, *hb, *add, *flow;
  gchar **ifaces;
  gint row = 0;

  /* devices */
  g = section (box, _("Network devices"));
  frame = gtk_frame_new (NULL);
  np->dev_list = gtk_list_box_new ();
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (np->dev_list), GTK_SELECTION_NONE);
  gtk_container_add (GTK_CONTAINER (frame), np->dev_list);
  gtk_widget_set_hexpand (frame, TRUE);
  gtk_grid_attach (GTK_GRID (g), frame, 0, row++, 2, 1);

  hb = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  np->dev_combo = gtk_combo_box_text_new_with_entry ();
  ifaces = nv_net_list_interfaces ();
  for (gchar **i = ifaces; *i; i++)
    gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (np->dev_combo), *i);
  g_strfreev (ifaces);
  gtk_entry_set_placeholder_text (GTK_ENTRY (gtk_bin_get_child (GTK_BIN (np->dev_combo))),
                                  _("Interface name"));
  g_signal_connect (gtk_bin_get_child (GTK_BIN (np->dev_combo)), "activate",
                    G_CALLBACK (device_add), np);
  add = gtk_button_new_with_mnemonic (_("_Add"));
  gtk_button_set_image (GTK_BUTTON (add), gtk_image_new_from_icon_name ("list-add-symbolic", GTK_ICON_SIZE_BUTTON));
  g_signal_connect (add, "clicked", G_CALLBACK (device_add), np);
  gtk_box_pack_start (GTK_BOX (hb), np->dev_combo, TRUE, TRUE, 0);
  gtk_box_pack_start (GTK_BOX (hb), add, FALSE, FALSE, 0);
  gtk_grid_attach (GTK_GRID (g), hb, 0, row++, 2, 1);
  devices_refresh (np);

  /* visibility */
  g = section (box, _("Show in panel"));
  flow = gtk_grid_new ();
  gtk_grid_set_column_spacing (GTK_GRID (flow), 24);
  gtk_grid_set_row_spacing (GTK_GRID (flow), 4);
  {
    struct { const gchar *label; gboolean *field; } items[] = {
      { _("Rotating _globe"),         &c->show_globe },
      { _("Traffic _chart"),          &c->show_chart },
      { _("Connection _state"),       &c->show_status },
      { _("_Upload (chart & rate)"),  &c->show_upload },
      { _("_Ping time"),              &c->show_ping },
      { _("_Download (chart & rate)"), &c->show_download },
      { _("_Internal IP address"),    &c->show_local_ip },
      { _("E_xternal IP address"),    &c->show_public_ip },
      { _("Current _rates"),          &c->show_rates },
      { _("_Background"),             &c->show_background },
      { _("Dot g_rid"),               &c->show_grid },
      { _("HUD corner _frame"),       &c->show_frame },
      { _("_VPN state"),              &c->show_vpn },
    };
    for (guint i = 0; i < G_N_ELEMENTS (items); i++)
      gtk_grid_attach (GTK_GRID (flow), check_new (items[i].label, items[i].field, BIND_LIVE),
                       i % 2, i / 2, 1, 1);
  }
  gtk_grid_attach (GTK_GRID (g), flow, 0, 0, 2, 1);
  {
    GtkWidget *hint = label_new (_("The popup HUD shown on click always includes every element; only the background, dot grid and frame settings apply to it."));
    gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
    gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
    gtk_grid_attach (GTK_GRID (g), hint, 0, 1, 2, 1);
  }

  /* size */
  g = section (box, _("Size"));
  row = 0;
  {
    GtkWidget *sw = spin_new (0, 4000, 10, 0, &c->item_width, TRUE, BIND_LIVE);
    GtkWidget *sh = spin_new (0, 4000, 2, 0, &c->item_height, TRUE, BIND_LIVE);
    GtkWidget *hint;
    gtk_widget_set_tooltip_text (sw, _("0 = automatic"));
    gtk_widget_set_tooltip_text (sh, _("0 = automatic"));
    grid_row (g, row++, _("_Width (px):"), sw);
    grid_row (g, row++, _("_Height (px):"), sh);
    grid_row (g, row++, _("_Chart length when automatic (px):"),
              spin_new (20, 1000, 10, 0, &c->chart_width, TRUE, BIND_LIVE));
    hint = label_new (_("0 means automatic. Along the panel, the traffic chart stretches or "
                        "shrinks to fill a fixed size; across the panel, the size is limited "
                        "to the panel's thickness."));
    gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (hint), 50);
    gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
    gtk_grid_attach (GTK_GRID (g), hint, 0, row++, 2, 1);
  }

  /* colours */
  g = section (box, _("Colours & font"));
  row = 0;
  grid_row (g, row++, _("_Foreground:"), color_new (&c->fg, FALSE, BIND_DEVICES));
  grid_row (g, row++, _("_Accent:"), color_new (&c->accent, FALSE, BIND_LIVE));
  grid_row (g, row++, _("Back_ground:"), color_new (&c->bg, TRUE, BIND_LIVE));
  {
    GtkWidget *fb = gtk_font_button_new ();
    gtk_font_chooser_set_level (GTK_FONT_CHOOSER (fb), GTK_FONT_CHOOSER_LEVEL_FAMILY);
    gtk_font_chooser_set_font (GTK_FONT_CHOOSER (fb), c->font);
    g_signal_connect (fb, "font-set", G_CALLBACK (font_set), np);
    grid_row (g, row++, _("F_ont:"), fb);
  }
}

static void
build_globe (NvPlugin *np, GtkWidget *nb)
{
  NvConfig *c = np->cfg;
  GtkWidget *box = page_box (nb, _("Globe"));
  GtkWidget *g;
  gint row = 0;

  g = section (box, _("Layers"));
  gtk_grid_attach (GTK_GRID (g), check_new (_("Wire _mesh (latitude / longitude)"), &c->globe_mesh, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Dotted land masses"), &c->globe_dots, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Coastline outlines"), &c->globe_coast, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("Show _far side (x-ray)"), &c->globe_far_side, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Endpoint markers (you and the ping target)"), &c->globe_markers, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("Animated _link arc between endpoints"), &c->globe_arc, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("Live _traffic: connections as points on the map"), &c->globe_traffic, BIND_DEVICES), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("Traffic _arcs to the busiest places"), &c->globe_traffic_arcs, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("_VPN tunnel to its server (while connected)"), &c->globe_tunnel, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("La_bel new places with their location and address"),
                                            &c->globe_labels, BIND_LIVE), 0, row++, 2, 1);
  np->label_box = gtk_grid_new ();
  gtk_grid_set_column_spacing (GTK_GRID (np->label_box), 12);
  gtk_widget_set_margin_start (np->label_box, 24);
  grid_row (np->label_box, 0, _("Show _labels for (s):"),
            spin_new (1, 60, 1, 0, &c->label_seconds, TRUE, BIND_LIVE));
  {
    GtkWidget *hint = label_new (_("When a place first appears, or becomes busy again after 30 s of "
                                   "quiet, its location and address are shown, then fade out. "
                                   "Places with steady traffic aren't relabelled. Shown in the popup."));
    gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (hint), 50);
    gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
    gtk_grid_attach (GTK_GRID (np->label_box), hint, 0, 1, 2, 1);
  }
  gtk_grid_attach (GTK_GRID (g), np->label_box, 0, row++, 2, 1);

  g = section (box, _("Motion"));
  row = 0;
  grid_row (g, row++, _("_Rotation speed (°/s):"), spin_new (-90, 90, 1, 1, &c->rotation_speed, FALSE, BIND_LIVE));
  grid_row (g, row++, _("_Tilt (°):"), spin_new (-80, 80, 1, 0, &c->tilt, FALSE, BIND_LIVE));
  gtk_grid_attach (GTK_GRID (g), check_new (_("F_ocus on traffic: stop and turn to busy places"),
                                            &c->globe_focus, BIND_LIVE), 0, row++, 2, 1);
  np->focus_box = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (np->focus_box), 6);
  gtk_grid_set_column_spacing (GTK_GRID (np->focus_box), 12);
  gtk_widget_set_margin_start (np->focus_box, 24);
  gtk_grid_attach (GTK_GRID (g), np->focus_box, 0, row++, 2, 1);
  {
    gint frow = 0;
    GtkWidget *hint;
    grid_row (np->focus_box, frow++, _("Focus at (KB/s):"),
              spin_new (0, 100000, 1, 1, &c->focus_threshold, FALSE, BIND_LIVE));
    grid_row (np->focus_box, frow++, _("Stay on each area (s):"),
              spin_new (1, 120, 1, 0, &c->focus_dwell, TRUE, BIND_LIVE));
    gtk_grid_attach (GTK_GRID (np->focus_box),
                     check_new (_("_Zoom to fit the traffic"), &c->globe_zoom, BIND_LIVE), 0, frow++, 2, 1);
    np->zoom_box = gtk_grid_new ();
    gtk_grid_set_column_spacing (GTK_GRID (np->zoom_box), 12);
    gtk_widget_set_margin_start (np->zoom_box, 24);
    grid_row (np->zoom_box, 0, _("Ma_ximum zoom (×):"),
              spin_new (1, 16, 0.5, 1, &c->zoom_max, FALSE, BIND_LIVE));
    gtk_grid_attach (GTK_GRID (np->focus_box), np->zoom_box, 0, frow++, 2, 1);
    hint = label_new (_("While a place moves more than the focus rate, the globe stops rotating "
                        "and turns to it; places close together are shown as one area, and with "
                        "several areas it moves between them, busiest first. With zoom, it also "
                        "magnifies the area until its places fill the view, zooming out while "
                        "it travels to the next one. Needs live traffic (Layers)."));
    gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (hint), 54);
    gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
    gtk_grid_attach (GTK_GRID (np->focus_box), hint, 0, frow++, 2, 1);
  }
  grid_row (g, row++, _("Animation _frame rate:"), spin_new (1, 60, 1, 0, &c->fps, TRUE, BIND_LIVE));

  g = section (box, _("Detail"));
  row = 0;
  grid_row (g, row++, _("Mesh _spacing (°):"), spin_new (5, 45, 5, 0, &c->mesh_step, TRUE, BIND_LIVE));
  grid_row (g, row++, _("Dot _density:"), spin_new (1, 5, 1, 0, &c->dot_density, TRUE, BIND_LIVE));
  grid_row (g, row++, _("Most traffic _points:"), spin_new (1, 200, 1, 0, &c->traffic_points, TRUE, BIND_LIVE));
}

/* address / location service pickers: a preset combo plus a URL entry
 * that is only editable for "Custom" */

typedef struct {
  NvPlugin             *np;
  gchar               **field;
  const NvLookupPreset *presets;
  gboolean              has_none;   /* first combo row means "no service" */
  GtkWidget            *combo;
  GtkWidget            *entry;
  GtkWidget            *note;
  gboolean              syncing;
} LookupPicker;

static gint
picker_n_presets (LookupPicker *lp)
{
  gint n = 0;
  while (lp->presets[n].name)
    n++;
  return n;
}

static void
picker_sync (LookupPicker *lp)
{
  gint active = gtk_combo_box_get_active (GTK_COMBO_BOX (lp->combo));
  gint first = lp->has_none ? 1 : 0;
  gint n = picker_n_presets (lp);
  const gchar *note = NULL;
  gboolean custom = active == first + n;
  gboolean none = lp->has_none && active == 0;

  lp->syncing = TRUE;
  if (none)
    gtk_entry_set_text (GTK_ENTRY (lp->entry), "");
  else if (!custom)
    {
      gtk_entry_set_text (GTK_ENTRY (lp->entry), lp->presets[active - first].url);
      note = lp->presets[active - first].note;
    }
  else
    note = lp->has_none ? _("{ip} is replaced with the address to locate.")
                        : _("Must return the address as plain text or JSON.");
  lp->syncing = FALSE;

  gtk_widget_set_sensitive (lp->entry, custom);
  gtk_widget_set_visible (lp->entry, !none);
  gtk_label_set_text (GTK_LABEL (lp->note), note ? note : "");
  gtk_widget_set_visible (lp->note, note != NULL);
}

static void
picker_store (LookupPicker *lp, const gchar *url)
{
  if (g_strcmp0 (*lp->field, url) == 0)
    return;
  g_free (*lp->field);
  *lp->field = g_strstrip (g_strdup (url));
  g_object_set_data (G_OBJECT (lp->np->dialog), "nv-network-dirty", GINT_TO_POINTER (1));
}

static void
picker_combo_changed (GtkComboBox *c, LookupPicker *lp)
{
  picker_sync (lp);   /* fills the entry with the preset URL ("" for None) */
  picker_store (lp, gtk_entry_get_text (GTK_ENTRY (lp->entry)));
}

static void
picker_entry_changed (GtkEntry *e, LookupPicker *lp)
{
  if (!lp->syncing)
    picker_store (lp, gtk_entry_get_text (e));
}

static gint
picker_attach (LookupPicker *lp, GtkWidget *grid, gint row, const gchar *label)
{
  gint first = lp->has_none ? 1 : 0;
  gint n = picker_n_presets (lp);
  gint idx;

  lp->combo = gtk_combo_box_text_new ();
  if (lp->has_none)
    gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (lp->combo), _("None"));
  for (gint i = 0; i < n; i++)
    gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (lp->combo), lp->presets[i].name);
  gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (lp->combo), _("Custom URL…"));

  lp->entry = gtk_entry_new ();
  gtk_entry_set_width_chars (GTK_ENTRY (lp->entry), 34);
  gtk_entry_set_text (GTK_ENTRY (lp->entry), *lp->field ? *lp->field : "");
  gtk_widget_set_no_show_all (lp->entry, TRUE);
  lp->note = label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (lp->note), "dim-label");
  gtk_widget_set_no_show_all (lp->note, TRUE);

  if (lp->has_none && (!*lp->field || !**lp->field))
    idx = 0;
  else
    {
      gint p = nv_lookup_preset_find (lp->presets, *lp->field);
      idx = p >= 0 ? first + p : first + n;
    }
  gtk_combo_box_set_active (GTK_COMBO_BOX (lp->combo), idx);

  grid_row (grid, row++, label, lp->combo);
  gtk_grid_attach (GTK_GRID (grid), lp->entry, 1, row++, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), lp->note, 1, row++, 1, 1);
  picker_sync (lp);
  gtk_widget_show (lp->entry);
  picker_sync (lp);

  g_signal_connect (lp->combo, "changed", G_CALLBACK (picker_combo_changed), lp);
  g_signal_connect (lp->entry, "changed", G_CALLBACK (picker_entry_changed), lp);
  return row;
}

static void
lookup_status_update (NvPlugin *np)
{
  GtkWidget *l = np->dialog ? g_object_get_data (G_OBJECT (np->dialog), "nv-geo-status") : NULL;
  if (!l)
    return;
  if (!np->cfg->geo_enabled)
    gtk_label_set_text (GTK_LABEL (l), "");
  else if (np->net->geo_busy)
    gtk_label_set_text (GTK_LABEL (l), _("Looking up…"));
  else
    gtk_label_set_text (GTK_LABEL (l), np->net->geo_status ? np->net->geo_status : _("Not looked up yet"));
}

static void
lookup_now (GtkButton *b, NvPlugin *np)
{
  g_object_set_data (G_OBJECT (np->dialog), "nv-network-dirty", NULL);
  restart_timers (np, TRUE);
  lookup_status_update (np);
}

static void
build_lookup_rows (NvPlugin *np, GtkWidget *grid)
{
  NvConfig *c = np->cfg;
  LookupPicker *ip = g_new0 (LookupPicker, 1);
  LookupPicker *geo = g_new0 (LookupPicker, 1);
  GtkWidget *hb, *btn, *status, *hint;
  gint row = 0;

  ip->np = geo->np = np;
  ip->field = &c->ip_lookup_url;
  ip->presets = nv_ip_presets;
  geo->field = &c->geo_lookup_url;
  geo->presets = nv_geo_presets;
  geo->has_none = TRUE;
  g_object_set_data_full (G_OBJECT (grid), "ip-picker", ip, g_free);
  g_object_set_data_full (G_OBJECT (grid), "geo-picker", geo, g_free);

  row = picker_attach (ip, grid, row, _("Address _service:"));
  row = picker_attach (geo, grid, row, _("Location ser_vice:"));
  hint = label_new (_("The location service is used when the address service returns no "
                      "location, and to place the ping target on the globe."));
  gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (hint), 50);
  gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
  gtk_grid_attach (GTK_GRID (grid), hint, 0, row++, 2, 1);

  grid_row (grid, row++, _("Refresh every (min):"), spin_new (1, 1440, 1, 0, &c->geo_interval, TRUE, BIND_NETWORK));

  hb = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  btn = gtk_button_new_with_mnemonic (_("Look up _now"));
  status = label_new ("");
  gtk_label_set_ellipsize (GTK_LABEL (status), PANGO_ELLIPSIZE_END);
  gtk_label_set_selectable (GTK_LABEL (status), TRUE);
  g_signal_connect (btn, "clicked", G_CALLBACK (lookup_now), np);
  gtk_box_pack_start (GTK_BOX (hb), btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (hb), status, TRUE, TRUE, 0);
  gtk_grid_attach (GTK_GRID (grid), hb, 0, row++, 2, 1);
  g_object_set_data (G_OBJECT (np->dialog), "nv-geo-status", status);
  lookup_status_update (np);
}

static void
geoip_status_update (NvPlugin *np)
{
  gchar *t;
  const gchar *dl_err;
  if (!np->geoip_status)
    return;
  if (np->geoip_cancel)
    t = g_strdup (_("Downloading DB-IP City Lite (about 60 MB)…"));
  else if (np->net->geoip)
    t = g_strdup_printf (_("Using %s\n%s"), nv_geoip_description (np->net->geoip),
                         nv_geoip_path (np->net->geoip));
  else
    t = g_strdup_printf (_("Not available: %s"), np->net->geoip_error ? np->net->geoip_error : "?");
  dl_err = g_object_get_data (G_OBJECT (np->geoip_status), "dl-error");
  if (dl_err)
    {
      gchar *u = g_strdup_printf (_("%s\nDownload failed: %s"), t, dl_err);
      g_free (t);
      t = u;
    }
  gtk_label_set_text (GTK_LABEL (np->geoip_status), t);
  g_free (t);
  if (np->geoip_button)
    gtk_widget_set_sensitive (np->geoip_button, np->geoip_cancel == NULL);
}

static void
geoip_download_done (const GError *err, gpointer data)
{
  NvPlugin *np = data;

  if (err && g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;   /* plugin is going away */
  g_clear_object (&np->geoip_cancel);
  if (np->geoip_status)
    g_object_set_data_full (G_OBJECT (np->geoip_status), "dl-error",
                            err ? g_strdup (err->message) : NULL, g_free);
  if (!err)
    {
      /* the downloaded copy is found by the automatic search */
      g_free (np->cfg->geoip_path);
      np->cfg->geoip_path = g_strdup ("");
      if (np->dialog)
        {
          GtkWidget *e = g_object_get_data (G_OBJECT (np->dialog), "nv-geoip-entry");
          if (e)
            gtk_entry_set_text (GTK_ENTRY (e), "");
        }
      nv_net_reload_geoip (np->net, "");
      settings_save (np);
    }
  geoip_status_update (np);
  update_tooltip (np);
  redraw (np);
}

static void
geoip_download (GtkButton *b, NvPlugin *np)
{
  if (np->geoip_cancel)
    return;
  np->geoip_cancel = g_cancellable_new ();
  nv_geoip_download (nv_net_soup (np->net), np->geoip_cancel, geoip_download_done, np);
  geoip_status_update (np);
}

static void
build_geoip (NvPlugin *np, GtkWidget *box)
{
  NvConfig *c = np->cfg;
  GtkWidget *g = section (box, _("Live traffic locations (offline)"));
  GtkWidget *e, *hint, *credit;
  gint row = 0;

  e = entry_new (&c->geoip_path, BIND_DEVICES);
  gtk_entry_set_placeholder_text (GTK_ENTRY (e), _("automatic"));
  gtk_widget_set_hexpand (e, TRUE);
  g_object_set_data (G_OBJECT (np->dialog), "nv-geoip-entry", e);
  grid_row (g, row++, _("_Database (.mmdb):"), e);

  np->geoip_status = label_new ("");
  gtk_label_set_line_wrap (GTK_LABEL (np->geoip_status), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (np->geoip_status), 54);
  gtk_label_set_selectable (GTK_LABEL (np->geoip_status), TRUE);
  gtk_grid_attach (GTK_GRID (g), np->geoip_status, 0, row++, 2, 1);

  np->geoip_button = gtk_button_new_with_mnemonic (_("Do_wnload DB-IP City Lite (about 60 MB)"));
  gtk_widget_set_halign (np->geoip_button, GTK_ALIGN_START);
  g_signal_connect (np->geoip_button, "clicked", G_CALLBACK (geoip_download), np);
  gtk_grid_attach (GTK_GRID (g), np->geoip_button, 0, row++, 2, 1);

  hint = label_new (_("Live traffic points are placed with this local database only: the "
                      "addresses you connect to are never sent to a lookup service. Any "
                      "city-level MaxMind DB works (DB-IP City Lite, GeoLite2-City); leave the "
                      "path empty to search ~/.local/share/xfce4-net-visual and /usr/share/GeoIP. "
                      "With a database, your own location and the ping target are looked up "
                      "offline too."));
  gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (hint), 54);
  gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
  gtk_grid_attach (GTK_GRID (g), hint, 0, row++, 2, 1);

  credit = label_new (NULL);
  gtk_label_set_markup (GTK_LABEL (credit),
                        "<small><a href=\"https://db-ip.com\">IP Geolocation by DB-IP</a> (CC BY 4.0)</small>");
  gtk_grid_attach (GTK_GRID (g), credit, 0, row++, 2, 1);
  geoip_status_update (np);
}

static void
build_network (NvPlugin *np, GtkWidget *nb)
{
  NvConfig *c = np->cfg;
  GtkWidget *box = page_box (nb, _("Network"));
  GtkWidget *g, *w;
  gint row = 0;

  g = section (box, _("Traffic chart"));
  grid_row (g, row++, _("Sample _interval (ms):"), spin_new (250, 10000, 250, 0, &c->sample_ms, TRUE, BIND_LIVE));
  grid_row (g, row++, _("_History (samples):"), spin_new (10, 600, 10, 0, &c->history, TRUE, BIND_DEVICES));
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Filled area under lines"), &c->chart_fill, BIND_LIVE), 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Logarithmic scale"), &c->chart_log, BIND_LIVE), 0, row++, 2, 1);

  g = section (box, _("Latency"));
  row = 0;
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Ping a host to check connectivity"), &c->ping_enabled, BIND_NETWORK), 0, row++, 2, 1);
  np->ping_box = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (np->ping_box), 6);
  gtk_grid_set_column_spacing (GTK_GRID (np->ping_box), 12);
  w = entry_new (&c->ping_host, BIND_NETWORK);
  gtk_entry_set_width_chars (GTK_ENTRY (w), 24);
  grid_row (np->ping_box, 0, _("_Host:"), w);
  grid_row (np->ping_box, 1, _("Ping _every (s):"), spin_new (1, 3600, 1, 0, &c->ping_interval, TRUE, BIND_NETWORK));
  gtk_grid_attach (GTK_GRID (g), np->ping_box, 0, row++, 2, 1);

  g = section (box, _("External address & location"));
  row = 0;
  gtk_grid_attach (GTK_GRID (g), check_new (_("Look up public _address and location online"), &c->geo_enabled, BIND_NETWORK), 0, row++, 2, 1);
  np->geo_box = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (np->geo_box), 6);
  gtk_grid_set_column_spacing (GTK_GRID (np->geo_box), 12);
  build_lookup_rows (np, np->geo_box);
  gtk_grid_attach (GTK_GRID (g), np->geo_box, 0, row++, 2, 1);
  gtk_grid_attach (GTK_GRID (g), check_new (_("Use a _manual home location"), &c->manual_location, BIND_NETWORK), 0, row++, 2, 1);
  np->manual_box = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (np->manual_box), 6);
  gtk_grid_set_column_spacing (GTK_GRID (np->manual_box), 12);
  grid_row (np->manual_box, 0, _("Latitude:"), spin_new (-90, 90, 0.1, 4, &c->home_lat, FALSE, BIND_DEVICES));
  grid_row (np->manual_box, 1, _("Longitude:"), spin_new (-180, 180, 0.1, 4, &c->home_lon, FALSE, BIND_DEVICES));
  gtk_grid_attach (GTK_GRID (g), np->manual_box, 0, row++, 2, 1);

  build_geoip (np, box);

  g = section (box, _("Popup HUD"));
  row = 0;
  w = gtk_combo_box_text_new ();
  gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (w), _("Open the HUD popup"));
  gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (w), _("Toggle the VPN"));
  gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (w), _("Do nothing"));
  gtk_combo_box_set_active (GTK_COMBO_BOX (w), c->click_action == NV_CLICK_HUD ? 0
                                               : c->click_action == NV_CLICK_VPN ? 1 : 2);
  g_signal_connect (w, "changed", G_CALLBACK (click_changed), np);
  grid_row (g, row++, _("_Left click:"), w);
  grid_row (g, row++, _("HUD _width (px):"), spin_new (200, 1200, 10, 0, &c->hud_width, TRUE, BIND_LIVE));
  grid_row (g, row++, _("HUD hei_ght (px):"), spin_new (300, 1600, 10, 0, &c->hud_height, TRUE, BIND_LIVE));
}

static void
vpn_button_clicked (GtkButton *b, NvPlugin *np)
{
  vpn_toggle (np);
}

static GtkWidget *
cmd_entry_new (gchar **field, const gchar *placeholder)
{
  GtkWidget *e = entry_new (field, BIND_LIVE);
  gtk_entry_set_width_chars (GTK_ENTRY (e), 38);
  gtk_entry_set_placeholder_text (GTK_ENTRY (e), placeholder);
  gtk_widget_set_hexpand (e, TRUE);
  return e;
}

static void
build_vpn (NvPlugin *np, GtkWidget *nb)
{
  NvConfig *c = np->cfg;
  GtkWidget *box = page_box (nb, _("VPN"));
  GtkWidget *g, *combo, *entry, *hb, *hint, *ex;
  gchar **ifaces;
  gint row = 0;

  g = section (box, _("VPN"));
  gtk_grid_attach (GTK_GRID (g), check_new (_("_Enable VPN control"), &c->vpn_enabled, BIND_DEVICES), 0, row++, 2, 1);

  np->vpn_box = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (np->vpn_box), 6);
  gtk_grid_set_column_spacing (GTK_GRID (np->vpn_box), 12);
  gtk_grid_attach (GTK_GRID (g), np->vpn_box, 0, row++, 2, 1);
  row = 0;

  entry = entry_new (&c->vpn_name, BIND_LIVE);
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), "VPN");
  grid_row (np->vpn_box, row++, _("_Name:"), entry);

  /* device: pick a current interface or type one that only exists while connected */
  combo = gtk_combo_box_text_new_with_entry ();
  ifaces = nv_net_list_interfaces ();
  for (gchar **i = ifaces; *i; i++)
    gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (combo), *i);
  g_strfreev (ifaces);
  entry = gtk_bin_get_child (GTK_BIN (combo));
  gtk_entry_set_text (GTK_ENTRY (entry), c->vpn_device ? c->vpn_device : "");
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), "wg0, tun0, …");
  g_object_set_data (G_OBJECT (entry), "field", &c->vpn_device);
  g_signal_connect (entry, "changed", G_CALLBACK (entry_changed), GINT_TO_POINTER (BIND_DEVICES));
  grid_row (np->vpn_box, row++, _("_Device:"), combo);

  grid_row (np->vpn_box, row++, _("C_onnect command:"),
            cmd_entry_new (&c->vpn_on_cmd, "pkexec wg-quick up wg0"));
  grid_row (np->vpn_box, row++, _("Dis_connect command:"),
            cmd_entry_new (&c->vpn_off_cmd, "pkexec wg-quick down wg0"));
  entry = entry_new (&c->vpn_endpoint_cmd, BIND_NETWORK);
  gtk_entry_set_width_chars (GTK_ENTRY (entry), 38);
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), _("optional, e.g. nordlayer status"));
  gtk_widget_set_hexpand (entry, TRUE);
  grid_row (np->vpn_box, row++, _("_Server address command:"), entry);
  np->vpn_endpoint_status = label_new ("");
  gtk_label_set_ellipsize (GTK_LABEL (np->vpn_endpoint_status), PANGO_ELLIPSIZE_END);
  gtk_label_set_selectable (GTK_LABEL (np->vpn_endpoint_status), TRUE);
  gtk_style_context_add_class (gtk_widget_get_style_context (np->vpn_endpoint_status), "dim-label");
  gtk_grid_attach (GTK_GRID (np->vpn_box), np->vpn_endpoint_status, 0, row++, 2, 1);

  hint = label_new (_("The globe draws a tunnel from you to the VPN server. Its address is "
                      "taken from the server address command's output (the first public IP, "
                      "preferring a line that says server, endpoint or peer), e.g. "
                      "\"nordlayer status\", or \"pkexec wg show wg0 endpoints\". Without one, "
                      "the VPN exit found by the external address lookup is used. "
                      "The VPN counts as connected while the device exists and is up. Commands "
                      "run with /bin/sh and no terminal, so sudo can't ask for a password: use "
                      "pkexec, nmcli, or a systemd unit (polkit asks instead). A command should "
                      "return once the tunnel is started, not keep running."));
  gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (hint), 54);
  gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
  gtk_grid_attach (GTK_GRID (np->vpn_box), hint, 0, row++, 2, 1);

  hb = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  np->vpn_button = gtk_button_new_with_mnemonic (_("_Connect"));
  g_signal_connect (np->vpn_button, "clicked", G_CALLBACK (vpn_button_clicked), np);
  np->vpn_status = label_new ("");
  gtk_label_set_ellipsize (GTK_LABEL (np->vpn_status), PANGO_ELLIPSIZE_END);
  gtk_label_set_selectable (GTK_LABEL (np->vpn_status), TRUE);
  gtk_box_pack_start (GTK_BOX (hb), np->vpn_button, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (hb), np->vpn_status, TRUE, TRUE, 0);
  gtk_grid_attach (GTK_GRID (np->vpn_box), hb, 0, row++, 2, 1);

  g = section (box, _("Examples"));
  ex = label_new (NULL);
  gtk_label_set_markup (GTK_LABEL (ex),
    "<b>WireGuard</b> (device <tt>wg0</tt>)\n"
    "  <tt>pkexec wg-quick up wg0</tt>\n  <tt>pkexec wg-quick down wg0</tt>\n"
    "<b>WireGuard via systemd</b> (device <tt>wg0</tt>)\n"
    "  <tt>systemctl start wg-quick@wg0</tt>\n  <tt>systemctl stop wg-quick@wg0</tt>\n"
    "<b>NetworkManager</b> (device <tt>tun0</tt>, or the WireGuard name)\n"
    "  <tt>nmcli connection up id Office</tt>\n  <tt>nmcli connection down id Office</tt>\n"
    "<b>OpenVPN</b> (device <tt>tun0</tt>)\n"
    "  <tt>systemctl start openvpn-client@office</tt>\n  <tt>systemctl stop openvpn-client@office</tt>");
  gtk_label_set_selectable (GTK_LABEL (ex), TRUE);
  gtk_grid_attach (GTK_GRID (g), ex, 0, 0, 2, 1);

  hint = label_new (_("Toggle from the popup HUD's switch, the panel's right-click menu, a "
                      "middle click on the plugin, or set left click to toggle (Network tab)."));
  gtk_label_set_line_wrap (GTK_LABEL (hint), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (hint), 54);
  gtk_style_context_add_class (gtk_widget_get_style_context (hint), "dim-label");
  gtk_box_pack_start (GTK_BOX (box), hint, FALSE, FALSE, 0);
}

static void
configure_cb (XfcePanelPlugin *plugin, NvPlugin *np)
{
  GtkWidget *nb, *content;

  if (np->dialog)
    {
      gtk_window_present (GTK_WINDOW (np->dialog));
      return;
    }
  xfce_panel_plugin_block_menu (plugin);

  np->dialog = xfce_titled_dialog_new_with_mixed_buttons (
      _("Net Visual"), GTK_WINDOW (gtk_widget_get_toplevel (GTK_WIDGET (plugin))),
      GTK_DIALOG_DESTROY_WITH_PARENT, "window-close-symbolic", _("_Close"), GTK_RESPONSE_OK, NULL);
  gtk_window_set_icon_name (GTK_WINDOW (np->dialog), "network-workgroup");
  gtk_window_set_default_size (GTK_WINDOW (np->dialog), 520, 640);
  g_object_set_data (G_OBJECT (np->dialog), "nv-plugin", np);

  nb = gtk_notebook_new ();
  content = gtk_dialog_get_content_area (GTK_DIALOG (np->dialog));
  gtk_box_pack_start (GTK_BOX (content), nb, TRUE, TRUE, 0);

  build_appearance (np, nb);
  build_globe (np, nb);
  build_network (np, nb);
  build_vpn (np, nb);

  g_signal_connect (np->dialog, "response", G_CALLBACK (dialog_response), np);
  gtk_widget_show_all (np->dialog);
  sync_sensitivity (np);
}

/* ------------------------------------------------------------------ */
/* apply / lifecycle                                                   */

static void
apply_config (NvPlugin *np, gboolean devices_changed)
{
  if (devices_changed)
    nv_net_configure (np->net, np->cfg);
  else
    nv_net_set_manual_home (np->net, np->cfg->manual_location, np->cfg->home_lat, np->cfg->home_lon);
  restart_timers (np, FALSE);
  np->sticky_len = 0;
  update_size (np);
  update_tooltip (np);
  sync_sensitivity (np);
  vpn_ui_update (np);
  if (hud_visible (np))
    gtk_widget_set_size_request (np->hud_area, np->cfg->hud_width, np->cfg->hud_height);
  redraw (np);
}

static gboolean
size_changed_cb (XfcePanelPlugin *plugin, gint size, NvPlugin *np)
{
  np->sticky_len = 0;
  update_size (np);
  return TRUE;
}

static void
mode_changed_cb (XfcePanelPlugin *plugin, XfcePanelPluginMode mode, NvPlugin *np)
{
  size_changed_cb (plugin, xfce_panel_plugin_get_size (plugin), np);
}

static void
save_cb (XfcePanelPlugin *plugin, NvPlugin *np)
{
  settings_save (np);
}

static void
about_cb (XfcePanelPlugin *plugin, NvPlugin *np)
{
  const gchar *authors[] = { "GodLikeMouse (Jason Graves)", "https://www.godlikemouse.com", NULL };
  gtk_show_about_dialog (NULL,
                         "program-name", "Net Visual",
                         "logo-icon-name", "network-workgroup",
                         "version", NV_VERSION,
                         "comments", _("A configurable network monitor with robust features.\n"
                                       "Land data: Natural Earth (public domain)."),
                         "license-type", GTK_LICENSE_GPL_2_0,
                         "authors", authors,
                         NULL);
}

static void
free_cb (XfcePanelPlugin *plugin, NvPlugin *np)
{
  stop_timers (np);
  if (np->geoip_cancel)
    {
      g_cancellable_cancel (np->geoip_cancel);
      g_clear_object (&np->geoip_cancel);
    }
  if (np->dialog)
    gtk_widget_destroy (np->dialog);
  if (np->hud)
    gtk_widget_destroy (np->hud);
  nv_net_free (np->net);
  nv_globe_cam_free (np->cam);
  nv_config_free (np->cfg);
  g_free (np);
}

static void
construct (XfcePanelPlugin *plugin)
{
  NvPlugin *np = g_new0 (NvPlugin, 1);
  gchar *file;

  xfce_textdomain (GETTEXT_PACKAGE, NULL, "UTF-8");

  np->plugin = plugin;
  np->t0 = g_get_monotonic_time ();
  np->cfg = nv_config_new ();
  file = xfce_panel_plugin_lookup_rc_file (plugin);
  if (file)
    nv_config_load (np->cfg, file);
  g_free (file);

  np->net = nv_net_new ();
  np->net->changed = net_changed;
  np->net->changed_data = np;
  np->net->time_base = np->t0;
  np->cam = nv_globe_cam_new ();
  nv_net_configure (np->net, np->cfg);
  nv_net_sample (np->net, np->cfg->sample_ms / 1000.0);
  np->last_sample = g_get_monotonic_time ();

  np->area = gtk_drawing_area_new ();
  gtk_widget_add_events (np->area, GDK_BUTTON_PRESS_MASK);
  gtk_widget_set_halign (np->area, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (np->area, GTK_ALIGN_CENTER);
  g_signal_connect (np->area, "draw", G_CALLBACK (area_draw), np);
  g_signal_connect (np->area, "button-press-event", G_CALLBACK (area_button_press), np);
  gtk_container_add (GTK_CONTAINER (plugin), np->area);
  xfce_panel_plugin_add_action_widget (plugin, np->area);
  xfce_panel_plugin_set_small (plugin, FALSE);
  gtk_widget_show_all (GTK_WIDGET (plugin));

  g_signal_connect (plugin, "free-data", G_CALLBACK (free_cb), np);
  g_signal_connect (plugin, "save", G_CALLBACK (save_cb), np);
  g_signal_connect (plugin, "size-changed", G_CALLBACK (size_changed_cb), np);
  g_signal_connect (plugin, "mode-changed", G_CALLBACK (mode_changed_cb), np);
  g_signal_connect (plugin, "configure-plugin", G_CALLBACK (configure_cb), np);
  g_signal_connect (plugin, "about", G_CALLBACK (about_cb), np);
  xfce_panel_plugin_menu_show_configure (plugin);
  xfce_panel_plugin_menu_show_about (plugin);

  np->last_vpn_up = -1;
  np->vpn_item = gtk_menu_item_new_with_label (_("Connect VPN"));
  g_signal_connect (np->vpn_item, "activate", G_CALLBACK (vpn_menu_activate), np);
  xfce_panel_plugin_menu_insert_item (plugin, GTK_MENU_ITEM (np->vpn_item));
  vpn_ui_update (np);

  update_size (np);
  update_tooltip (np);
  restart_timers (np, TRUE);
}

XFCE_PANEL_PLUGIN_REGISTER (construct);
