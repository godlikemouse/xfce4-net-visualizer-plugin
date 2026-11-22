/*
 * xfce4-net-visual — network sampling, ping and geolocation.
 */
#include "nv-net.h"

#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <string.h>
#include <math.h>
#include <libsoup/soup.h>
#include <json-glib/json-glib.h>

#include <glib/gi18n-lib.h>

/* ------------------------------------------------------------------ */
/* series                                                              */

static NvSeries *
series_new (const gchar *name, const GdkRGBA *color, gint cap)
{
  NvSeries *s = g_new0 (NvSeries, 1);
  s->name = g_strdup (name);
  s->color = *color;
  s->cap = cap;
  s->rx = g_new0 (gfloat, cap);
  s->tx = g_new0 (gfloat, cap);
  return s;
}

static void
series_free (NvSeries *s)
{
  g_free (s->name);
  g_free (s->rx);
  g_free (s->tx);
  g_free (s->ipv4);
  g_free (s->ipv4_dev);
  g_free (s);
}

static void
series_resize (NvSeries *s, gint cap)
{
  gfloat *rx, *tx;
  gint keep;

  if (cap == s->cap)
    return;
  rx = g_new0 (gfloat, cap);
  tx = g_new0 (gfloat, cap);
  keep = MIN (s->count, cap);
  for (gint i = 0; i < keep; i++)
    {
      rx[i] = nv_series_get (s, s->count - keep + i, FALSE);
      tx[i] = nv_series_get (s, s->count - keep + i, TRUE);
    }
  g_free (s->rx);
  g_free (s->tx);
  s->rx = rx;
  s->tx = tx;
  s->cap = cap;
  s->count = keep;
  s->head = keep % cap;
}

static void
series_push (NvSeries *s, gfloat rx, gfloat tx)
{
  s->rx[s->head] = rx;
  s->tx[s->head] = tx;
  s->head = (s->head + 1) % s->cap;
  if (s->count < s->cap)
    s->count++;
}

gfloat
nv_series_get (const NvSeries *s, gint i, gboolean upload)
{
  gint start = (s->head - s->count + s->cap) % s->cap;
  gint idx = (start + i) % s->cap;
  return upload ? s->tx[idx] : s->rx[idx];
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */

NvNet *
nv_net_new (void)
{
  NvNet *net = g_new0 (NvNet, 1);
  net->series = g_ptr_array_new_with_free_func ((GDestroyNotify) series_free);
  net->history = 90;
  net->cancel = g_cancellable_new ();
  net->ping_ms = -1;
  net->conn = nv_conn_new ();
  net->tunnel_seen_at = -1000;
  net->time_base = g_get_monotonic_time ();
  return net;
}

void
nv_net_free (NvNet *net)
{
  if (!net)
    return;
  /* pending callbacks see the cancellation and never touch @net */
  g_cancellable_cancel (net->cancel);
  g_object_unref (net->cancel);
  if (net->soup)
    g_object_unref (net->soup);
  g_ptr_array_unref (net->series);
  g_free (net->local_ip);
  g_free (net->local_iface);
  g_free (net->public_ip);
  g_free (net->home_place);
  g_free (net->target_place);
  g_free (net->geo_status);
  g_free (net->vpn_device);
  g_free (net->vpn_ip);
  g_free (net->vpn_error);
  g_free (net->vpn_exit_place);
  g_free (net->vpn_endpoint_ip);
  g_free (net->vpn_endpoint_place);
  g_free (net->endpoint_error);
  nv_geoip_close (net->geoip);
  g_free (net->geoip_cfg);
  g_free (net->geoip_error);
  g_free (net->geo_url);
  nv_conn_free (net->conn);
  g_strfreev (net->conn_devices);
  g_free (net);
}

gpointer
nv_net_soup (NvNet *net)
{
  if (!net->soup)
    net->soup = soup_session_new_with_options ("user-agent", "curl/8 (xfce4-net-visual/" NV_VERSION ")",
                                               "timeout", 15, NULL);
  return net->soup;
}

static gdouble
net_clock (const NvNet *net)
{
  return (g_get_monotonic_time () - net->time_base) / (gdouble) G_USEC_PER_SEC;
}

static void
emit_changed (NvNet *net)
{
  if (net->changed)
    net->changed (net->changed_data);
}

static void
vpn_forget_tunnel (NvNet *net)
{
  net->have_vpn_exit = FALSE;
  g_clear_pointer (&net->vpn_exit_place, g_free);
  net->have_vpn_endpoint = FALSE;
  g_clear_pointer (&net->vpn_endpoint_ip, g_free);
  g_clear_pointer (&net->vpn_endpoint_place, g_free);
  g_clear_pointer (&net->endpoint_error, g_free);
  net->endpoint_pending = FALSE;
  net->tunnel_seen_at = -1000;
}

void
nv_net_configure (NvNet *net, const NvConfig *cfg)
{
  GPtrArray *old = net->series;
  GPtrArray *fresh = g_ptr_array_new_with_free_func ((GDestroyNotify) series_free);

  net->history = cfg->history;

  if (g_strcmp0 (net->vpn_device, nv_config_vpn_ready (cfg) ? cfg->vpn_device : NULL) != 0)
    {
      g_free (net->vpn_device);
      net->vpn_device = nv_config_vpn_ready (cfg) ? g_strdup (cfg->vpn_device) : NULL;
      net->vpn_present = net->vpn_up = FALSE;
      g_clear_pointer (&net->vpn_ip, g_free);
      g_clear_pointer (&net->vpn_error, g_free);
      vpn_forget_tunnel (net);
    }

  if (g_strcmp0 (net->geoip_cfg, cfg->geoip_path ? cfg->geoip_path : "") != 0 || !net->geoip)
    nv_net_reload_geoip (net, cfg->geoip_path ? cfg->geoip_path : "");
  net->online_geo = cfg->geo_enabled;
  g_free (net->geo_url);
  net->geo_url = g_strdup (cfg->geo_lookup_url);

  /* live connections: the chart's devices, or everything */
  {
    GStrvBuilder *b = g_strv_builder_new ();
    gchar **devs;
    for (guint i = 0; i < cfg->devices->len; i++)
      g_strv_builder_add (b, ((NvDevice *) g_ptr_array_index (cfg->devices, i))->name);
    devs = g_strv_builder_end (b);
    g_strv_builder_unref (b);
    if (!g_strv_equal ((const gchar *const *) devs, (const gchar *const *) (net->conn_devices ? net->conn_devices : (gchar *[]) { NULL })))
      nv_conn_reset (net->conn);
    g_strfreev (net->conn_devices);
    net->conn_devices = devs;
  }
  if (net->conn_enabled && !cfg->globe_traffic)
    nv_conn_reset (net->conn);
  net->conn_enabled = cfg->globe_traffic;

  if (cfg->devices->len == 0)
    {
      NvSeries *s = NULL;
      for (guint j = 0; j < old->len; j++)
        if (((NvSeries *) g_ptr_array_index (old, j))->name == NULL)
          s = g_ptr_array_steal_index (old, j);
      if (!s)
        s = series_new (NULL, &cfg->fg, cfg->history);
      s->color = cfg->fg;
      g_ptr_array_add (fresh, s);
    }
  else
    {
      for (guint i = 0; i < cfg->devices->len; i++)
        {
          NvDevice *d = g_ptr_array_index (cfg->devices, i);
          NvSeries *s = NULL;
          /* keep the history of devices that stay in the list */
          for (guint j = 0; j < old->len; j++)
            {
              NvSeries *o = g_ptr_array_index (old, j);
              if (o->name && g_strcmp0 (o->name, d->name) == 0)
                {
                  s = g_ptr_array_steal_index (old, j);
                  break;
                }
            }
          if (!s)
            s = series_new (d->name, &d->color, cfg->history);
          s->color = d->color;
          g_ptr_array_add (fresh, s);
        }
    }

  for (guint i = 0; i < fresh->len; i++)
    series_resize (g_ptr_array_index (fresh, i), cfg->history);

  g_ptr_array_unref (old);
  net->series = fresh;

  nv_net_set_manual_home (net, cfg->manual_location, cfg->home_lat, cfg->home_lon);
  nv_net_set_home_cache (net, cfg->home_cache_valid, cfg->home_cache_lat, cfg->home_cache_lon,
                         cfg->home_cache_place);
}

void
nv_net_set_home_cache (NvNet *net, gboolean valid, gdouble lat, gdouble lon, const gchar *place)
{
  if (!valid || net->manual_home || net->have_home)
    return;
  net->have_home = TRUE;
  net->home_lat = lat;
  net->home_lon = lon;
  if (place && *place && !net->home_place)
    net->home_place = g_strdup (place);
}

void
nv_net_reload_geoip (NvNet *net, const gchar *path)
{
  GError *err = NULL;
  nv_geoip_close (net->geoip);
  net->geoip = nv_geoip_open (path, &err);
  g_free (net->geoip_cfg);
  net->geoip_cfg = g_strdup (path ? path : "");
  g_free (net->geoip_error);
  net->geoip_error = err ? g_strdup (err->message) : NULL;
  g_clear_error (&err);
  /* re-locate everything with the new data */
  nv_conn_reset (net->conn);
}

gboolean
nv_net_vpn_tunnel_end (const NvNet *net, gdouble *lat, gdouble *lon, const gchar **place)
{
  if (!net->vpn_up)
    return FALSE;
  if (net->have_vpn_endpoint)
    {
      *lat = net->vpn_endpoint_lat;
      *lon = net->vpn_endpoint_lon;
      if (place)
        *place = net->vpn_endpoint_place;
      return TRUE;
    }
  if (net->have_vpn_exit)
    {
      *lat = net->vpn_exit_lat;
      *lon = net->vpn_exit_lon;
      if (place)
        *place = net->vpn_exit_place;
      return TRUE;
    }
  return FALSE;
}

void
nv_net_set_manual_home (NvNet *net, gboolean manual, gdouble lat, gdouble lon)
{
  gboolean was = net->manual_home;

  net->manual_home = manual;
  if (was && !manual)
    net->have_home = FALSE;   /* re-filled by the next lookup */
  if (manual)
    {
      net->have_home = TRUE;
      net->home_lat = lat;
      net->home_lon = lon;
    }
}

/* ------------------------------------------------------------------ */
/* sampling                                                            */

static gchar *
read_sys (const gchar *iface, const gchar *attr)
{
  gchar *path = g_build_filename ("/sys/class/net", iface, attr, NULL);
  gchar *txt = NULL;
  if (g_file_get_contents (path, &txt, NULL, NULL))
    g_strstrip (txt);
  g_free (path);
  return txt;
}

static gboolean
iface_is_up (const gchar *iface)
{
  gchar *state = read_sys (iface, "operstate");
  gboolean up = FALSE;

  if (state && g_strcmp0 (state, "up") == 0)
    up = TRUE;
  else if (state && g_strcmp0 (state, "unknown") == 0)
    {
      /* tun / wireguard / ppp report "unknown"; trust IFF_UP + carrier */
      gchar *carrier = read_sys (iface, "carrier");
      up = carrier && g_strcmp0 (carrier, "1") == 0;
      g_free (carrier);
    }
  g_free (state);
  return up;
}

/* interfaces counted by the automatic aggregate: physical NICs, plus
 * tunnels when there are no physical ones (avoids double counting
 * bridges / veth pairs / docker). */
static gboolean
iface_is_physical (const gchar *iface)
{
  gchar *path = g_build_filename ("/sys/class/net", iface, "device", NULL);
  gboolean phys = g_file_test (path, G_FILE_TEST_EXISTS);
  g_free (path);
  return phys;
}

typedef struct {
  gchar   *name;
  guint64  rx, tx;
} DevStat;

static GArray *
read_proc_net_dev (void)
{
  GArray *arr = g_array_new (FALSE, TRUE, sizeof (DevStat));
  gchar *txt = NULL;
  gchar **lines;

  if (!g_file_get_contents ("/proc/net/dev", &txt, NULL, NULL))
    return arr;
  lines = g_strsplit (txt, "\n", -1);
  for (gchar **l = lines; *l; l++)
    {
      gchar *colon = strchr (*l, ':');
      DevStat st = { 0 };
      guint64 v[16] = { 0 };
      if (!colon)
        continue;
      *colon = '\0';
      if (sscanf (colon + 1,
                  "%" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT
                  " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT
                  " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT,
                  &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) < 9)
        continue;
      st.name = g_strdup (g_strstrip (*l));
      st.rx = v[0];
      st.tx = v[8];
      g_array_append_val (arr, st);
    }
  g_strfreev (lines);
  g_free (txt);
  return arr;
}

static GHashTable *
read_ipv4_addrs (void)
{
  GHashTable *map = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  struct ifaddrs *ifa, *p;

  if (getifaddrs (&ifa) != 0)
    return map;
  for (p = ifa; p; p = p->ifa_next)
    {
      char buf[INET_ADDRSTRLEN];
      if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET)
        continue;
      if (g_hash_table_contains (map, p->ifa_name))
        continue;
      if (inet_ntop (AF_INET, &((struct sockaddr_in *) p->ifa_addr)->sin_addr, buf, sizeof buf))
        g_hash_table_insert (map, g_strdup (p->ifa_name), g_strdup (buf));
    }
  freeifaddrs (ifa);
  return map;
}

static void
series_update (NvNet *net, NvSeries *s, guint64 rx, guint64 tx, gdouble dt)
{
  gdouble drx = 0, dtx = 0;

  if (s->have_last && dt > 0)
    {
      /* counter reset (interface re-created) -> treat as zero */
      if (rx >= s->last_rx)
        drx = (gdouble) (rx - s->last_rx);
      if (tx >= s->last_tx)
        dtx = (gdouble) (tx - s->last_tx);
      net->total_rx += (guint64) drx;
      net->total_tx += (guint64) dtx;
      s->rx_rate = drx / dt;
      s->tx_rate = dtx / dt;
      series_push (s, (gfloat) s->rx_rate, (gfloat) s->tx_rate);
    }
  s->last_rx = rx;
  s->last_tx = tx;
  s->have_last = TRUE;
}

void
nv_net_sample (NvNet *net, gdouble dt)
{
  GArray *stats = read_proc_net_dev ();
  GHashTable *addrs = read_ipv4_addrs ();
  gboolean any_physical = FALSE;
  gboolean any_up = FALSE;

  for (guint i = 0; i < stats->len; i++)
    if (iface_is_physical (g_array_index (stats, DevStat, i).name))
      any_physical = TRUE;

  g_clear_pointer (&net->local_ip, g_free);
  g_clear_pointer (&net->local_iface, g_free);

  for (guint k = 0; k < net->series->len; k++)
    {
      NvSeries *s = g_ptr_array_index (net->series, k);
      guint64 rx = 0, tx = 0;

      s->present = FALSE;
      s->up = FALSE;
      g_clear_pointer (&s->ipv4, g_free);
      g_clear_pointer (&s->ipv4_dev, g_free);

      for (guint i = 0; i < stats->len; i++)
        {
          DevStat *st = &g_array_index (stats, DevStat, i);
          gboolean take;

          if (s->name)
            take = g_strcmp0 (st->name, s->name) == 0;
          else
            take = g_strcmp0 (st->name, "lo") != 0
                   && (!any_physical || iface_is_physical (st->name));
          if (!take)
            continue;

          s->present = TRUE;
          rx += st->rx;
          tx += st->tx;
          if (iface_is_up (st->name))
            {
              s->up = TRUE;
              if (!s->ipv4 && g_hash_table_contains (addrs, st->name))
                {
                  s->ipv4 = g_strdup (g_hash_table_lookup (addrs, st->name));
                  s->ipv4_dev = g_strdup (st->name);
                }
            }
        }

      if (s->present)
        series_update (net, s, rx, tx, dt);
      else
        {
          s->have_last = FALSE;
          s->rx_rate = s->tx_rate = 0;
          series_push (s, 0, 0);
        }

      if (s->up)
        any_up = TRUE;
      if (!net->local_ip && s->ipv4)
        {
          net->local_ip = g_strdup (s->ipv4);
          net->local_iface = g_strdup (s->ipv4_dev);
        }
    }

  net->link_up = any_up;

  /* VPN: connected = the interface exists and is administratively up.
   * operstate is unreliable for tunnels (wireguard reports "unknown"). */
  g_clear_pointer (&net->vpn_ip, g_free);
  net->vpn_present = net->vpn_up = FALSE;
  if (net->vpn_device && *net->vpn_device)
    {
      gchar *flags = read_sys (net->vpn_device, "flags");
      if (flags)
        {
          net->vpn_present = TRUE;
          net->vpn_up = (g_ascii_strtoull (flags, NULL, 16) & IFF_UP) != 0;
          if (net->vpn_up && g_hash_table_contains (addrs, net->vpn_device))
            net->vpn_ip = g_strdup (g_hash_table_lookup (addrs, net->vpn_device));
        }
      g_free (flags);
    }

  if (!net->vpn_up && (net->have_vpn_exit || net->vpn_endpoint_ip))
    vpn_forget_tunnel (net);

  if (net->conn_enabled)
    nv_conn_sample (net->conn, net->geoip, (const gchar *const *) net->conn_devices,
                    net->vpn_up ? net->vpn_device : NULL,
                    (g_get_monotonic_time () - net->time_base) / (gdouble) G_USEC_PER_SEC, dt);

  for (guint i = 0; i < stats->len; i++)
    g_free (g_array_index (stats, DevStat, i).name);
  g_array_unref (stats);
  g_hash_table_unref (addrs);
}

gchar **
nv_net_list_interfaces (void)
{
  GPtrArray *names = g_ptr_array_new ();
  GDir *dir = g_dir_open ("/sys/class/net", 0, NULL);
  const gchar *n;

  if (dir)
    {
      while ((n = g_dir_read_name (dir)))
        g_ptr_array_add (names, g_strdup (n));
      g_dir_close (dir);
    }
  for (guint i = 1; i < names->len; i++)
    for (guint j = i; j > 0 && g_strcmp0 (names->pdata[j - 1], names->pdata[j]) > 0; j--)
      {
        gpointer t = names->pdata[j];
        names->pdata[j] = names->pdata[j - 1];
        names->pdata[j - 1] = t;
      }
  g_ptr_array_add (names, NULL);
  return (gchar **) g_ptr_array_free (names, FALSE);
}

/* ------------------------------------------------------------------ */
/* VPN commands                                                        */

static void
vpn_done (GObject *src, GAsyncResult *res, gpointer data)
{
  NvNet *net = data;
  GSubprocess *proc = G_SUBPROCESS (src);
  gchar *out = NULL, *err_txt = NULL;
  GError *err = NULL;

  g_subprocess_communicate_utf8_finish (proc, res, &out, &err_txt, &err);
  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_error_free (err);
      g_free (out);
      g_free (err_txt);
      return;   /* @net may be gone */
    }

  net->vpn_busy = FALSE;
  g_clear_pointer (&net->vpn_error, g_free);
  if (err)
    net->vpn_error = g_strdup (err->message);
  else if (!g_subprocess_get_successful (proc))
    {
      /* keep the last non-empty line of stderr (or stdout) as the reason */
      const gchar *src_txt = err_txt && *g_strstrip (err_txt) ? err_txt : out ? g_strstrip (out) : "";
      const gchar *last = strrchr (src_txt, '\n');
      gint code = g_subprocess_get_if_exited (proc) ? g_subprocess_get_exit_status (proc) : -1;
      last = last ? last + 1 : src_txt;
      net->vpn_error = *last ? g_strdup_printf (_("exit %d: %s"), code, last)
                             : g_strdup_printf (_("exit status %d"), code);
    }
  g_clear_error (&err);
  g_free (out);
  g_free (err_txt);
  emit_changed (net);
}

void
nv_net_vpn_run (NvNet *net, const gchar *cmd, gboolean turning_on)
{
  GSubprocess *proc;
  GError *err = NULL;

  if (net->vpn_busy || !cmd || !*cmd)
    return;
  /* no terminal: stdin is /dev/null, so sudo can't prompt. Use pkexec,
   * nmcli or a polkit-enabled systemctl unit for privileged commands. */
  proc = g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
                           &err, "/bin/sh", "-c", cmd, NULL);
  g_clear_pointer (&net->vpn_error, g_free);
  if (!proc)
    {
      net->vpn_error = g_strdup (err->message);
      g_error_free (err);
      emit_changed (net);
      return;
    }
  net->vpn_busy = TRUE;
  net->vpn_busy_on = turning_on;
  g_subprocess_communicate_utf8_async (proc, NULL, net->cancel, vpn_done, net);
  g_object_unref (proc);
  emit_changed (net);
}

static gboolean locate_offline (NvNet *net, const gchar *ip, gdouble *lat, gdouble *lon, gchar **place);
static void set_endpoint_loc (NvNet *net, gdouble lat, gdouble lon, const gchar *place);
static void start_endpoint_job (NvNet *net);

/* VPN endpoint: the first public address in the command's output, preferring
 * lines that name it ("Server address: …", "endpoint: …", wg's "peer … ip:port") */

static gchar *
public_addr_token (const gchar *tok)
{
  gchar *t = g_strdup (tok), *res = NULL;
  GInetAddress *a;
  gchar *p;

  if (t[0] == '[' && (p = strchr (t, ']')))
    {
      *p = '\0';
      memmove (t, t + 1, strlen (t));
    }
  else if (strchr (t, '.') && (p = strchr (t, ':')) && !strchr (p + 1, ':'))
    *p = '\0';                       /* a.b.c.d:port */
  a = g_inet_address_new_from_string (t);
  if (a && !g_inet_address_get_is_loopback (a) && !g_inet_address_get_is_site_local (a)
      && !g_inet_address_get_is_link_local (a) && !g_inet_address_get_is_any (a)
      && !g_inet_address_get_is_multicast (a))
    {
      const guint8 *b = g_inet_address_to_bytes (a);
      gboolean cgnat = g_inet_address_get_family (a) == G_SOCKET_FAMILY_IPV4
                       && b[0] == 100 && (b[1] & 0xc0) == 64;
      gboolean ula = g_inet_address_get_family (a) == G_SOCKET_FAMILY_IPV6 && (b[0] & 0xfe) == 0xfc;
      if (!cgnat && !ula)
        res = g_inet_address_to_string (a);
    }
  if (a)
    g_object_unref (a);
  g_free (t);
  return res;
}

static gchar *
endpoint_from_output (const gchar *out)
{
  static const gchar *keys[] = { "server", "endpoint", "peer", "gateway", "remote", "host" };
  gchar **lines = g_strsplit (out, "\n", -1);
  gchar *best = NULL, *first = NULL;

  for (gchar **l = lines; *l && !best; l++)
    {
      gchar *lower = g_ascii_strdown (*l, -1);
      gboolean keyed = FALSE;
      gchar **toks;
      for (guint k = 0; k < G_N_ELEMENTS (keys); k++)
        if (strstr (lower, keys[k]))
          keyed = TRUE;
      g_free (lower);
      toks = g_regex_split_simple ("[\\s,;()=\"'<>]+", *l, 0, 0);
      for (gchar **t = toks; *t && !best; t++)
        {
          gchar *ip;
          if (!**t)
            continue;
          ip = public_addr_token (*t);
          if (!ip)
            {
              /* "address:203.0.113.5" */
              const gchar *c = strrchr (*t, ':');
              if (c && strchr (c, '.'))
                ip = public_addr_token (c + 1);
            }
          if (!ip)
            continue;
          if (keyed)
            best = ip;
          else if (!first)
            first = ip;
          else
            g_free (ip);
        }
      g_strfreev (toks);
    }
  g_strfreev (lines);
  if (best)
    {
      g_free (first);
      return best;
    }
  return first;
}

static void
endpoint_done (GObject *src, GAsyncResult *res, gpointer data)
{
  NvNet *net = data;
  GSubprocess *proc = G_SUBPROCESS (src);
  gchar *out = NULL, *err_txt = NULL, *ip;
  GError *err = NULL;

  g_subprocess_communicate_utf8_finish (proc, res, &out, &err_txt, &err);
  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_error_free (err);
      g_free (out);
      g_free (err_txt);
      return;   /* @net may be gone */
    }
  net->endpoint_busy = FALSE;
  g_clear_pointer (&net->endpoint_error, g_free);
  ip = out ? endpoint_from_output (out) : NULL;
  if (!ip && err_txt)
    ip = endpoint_from_output (err_txt);
  if (err)
    net->endpoint_error = g_strdup (err->message);
  else if (!ip && !g_subprocess_get_successful (proc))
    net->endpoint_error = g_strdup_printf (_("server address command: exit status %d"),
                                           g_subprocess_get_if_exited (proc)
                                           ? g_subprocess_get_exit_status (proc) : -1);
  else if (!ip)
    net->endpoint_error = g_strdup (_("no server address in the command output"));

  if (ip && g_strcmp0 (ip, net->vpn_endpoint_ip) != 0)
    {
      gdouble lat, lon;
      gchar *place = NULL;
      g_free (net->vpn_endpoint_ip);
      net->vpn_endpoint_ip = ip;
      net->have_vpn_endpoint = FALSE;
      if (locate_offline (net, ip, &lat, &lon, &place))
        set_endpoint_loc (net, lat, lon, place);
      else if (net->online_geo && net->geo_url && *net->geo_url)
        start_endpoint_job (net);
      g_free (place);
    }
  else
    g_free (ip);
  g_clear_error (&err);
  g_free (out);
  g_free (err_txt);
  emit_changed (net);
}

void
nv_net_vpn_endpoint (NvNet *net, const gchar *cmd)
{
  GSubprocess *proc;
  GError *err = NULL;

  if (net->endpoint_busy || !cmd || !*cmd || !net->vpn_up)
    return;
  proc = g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
                           &err, "/bin/sh", "-c", cmd, NULL);
  if (!proc)
    {
      g_free (net->endpoint_error);
      net->endpoint_error = g_strdup (err->message);
      g_error_free (err);
      return;
    }
  net->endpoint_busy = TRUE;
  g_subprocess_communicate_utf8_async (proc, NULL, net->cancel, endpoint_done, net);
  g_object_unref (proc);
}

/* ------------------------------------------------------------------ */
/* ping                                                                */

static void
ping_done (GObject *src, GAsyncResult *res, gpointer data)
{
  NvNet *net = data;
  gchar *out = NULL;
  GError *err = NULL;
  gboolean ok;

  ok = g_subprocess_communicate_utf8_finish (G_SUBPROCESS (src), res, &out, NULL, &err);
  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_error_free (err);
      g_free (out);
      return;   /* @net may be gone */
    }

  net->ping_busy = FALSE;
  net->ping_done_once = TRUE;
  if (ok && out && g_subprocess_get_successful (G_SUBPROCESS (src)))
    {
      const gchar *t = strstr (out, "time=");
      if (!t)
        t = strstr (out, "time<");
      if (t)
        {
          net->ping_ms = g_ascii_strtod (t + 5, NULL);
          net->ping_ok = TRUE;
          net->ping_failures = 0;
        }
      else
        ok = FALSE;
    }
  else
    ok = FALSE;

  if (!ok)
    {
      net->ping_failures++;
      if (net->ping_failures >= 2)
        {
          net->ping_ok = FALSE;
          net->ping_ms = -1;
        }
    }
  g_clear_error (&err);
  g_free (out);
  emit_changed (net);
}

void
nv_net_ping (NvNet *net, const gchar *host)
{
  GSubprocess *proc;
  GError *err = NULL;

  if (net->ping_busy || !host || !*host)
    return;
  proc = g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                           &err, "ping", "-n", "-c", "1", "-W", "2", "--", host, NULL);
  if (!proc)
    {
      g_warning ("ping: %s", err->message);
      g_error_free (err);
      return;
    }
  net->ping_busy = TRUE;
  g_subprocess_communicate_utf8_async (proc, NULL, net->cancel, ping_done, net);
  g_object_unref (proc);
}

/* ------------------------------------------------------------------ */
/* external address / location lookup                                  */

/*
 * A lookup runs as a chain of stages:
 *   1. GET ip_url        -> public IP (JSON or plain text); may carry a location
 *   2. GET geo_url(ip)   -> home location, if stage 1 had none
 *   3. resolve target, GET geo_url(target ip) -> target location
 * Responses are parsed generically, so any service using the common field
 * names (ip/query, lat/latitude/loc, city, country/country_code) works.
 */

typedef enum { STAGE_IP, STAGE_HOME, STAGE_ENDPOINT, STAGE_TARGET } Stage;

typedef struct {
  NvNet  *net;
  Stage   stage;
  gboolean via_vpn;        /* VPN was up when the job started */
  gboolean endpoint_only;  /* just locate the VPN server */
  gchar  *ip_url;
  gchar  *geo_url;
  gchar  *target_host;
  SoupMessage *msg;
} GeoJob;

typedef struct {
  gchar   *ip;
  gboolean have_loc;
  gdouble  lat, lon;
  gchar   *place;
} GeoResult;

static void geo_job_get (GeoJob *job, Stage stage, const gchar *url);

static void
geo_job_free (GeoJob *job)
{
  g_free (job->ip_url);
  g_free (job->geo_url);
  g_free (job->target_host);
  g_clear_object (&job->msg);
  g_free (job);
}

static void
geo_result_clear (GeoResult *r)
{
  g_free (r->ip);
  g_free (r->place);
}

static void
set_status (NvNet *net, gchar *status)
{
  g_free (net->geo_status);
  net->geo_status = status;
}

static gchar *
geo_url_for (const gchar *tmpl, const gchar *ip)
{
  gchar **parts;
  gchar *url;

  if (!tmpl || !*tmpl || !strstr (tmpl, "{ip}"))
    return NULL;
  parts = g_strsplit (tmpl, "{ip}", -1);
  url = g_strjoinv (ip, parts);
  g_strfreev (parts);
  return url;
}

static const gchar *
str_member (JsonObject *o, const gchar *const *keys)
{
  for (; *keys; keys++)
    if (json_object_has_member (o, *keys))
      {
        JsonNode *n = json_object_get_member (o, *keys);
        if (JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) == G_TYPE_STRING)
          {
            const gchar *s = json_node_get_string (n);
            if (s && *s)
              return s;
          }
      }
  return NULL;
}

static gboolean
num_member (JsonObject *o, const gchar *const *keys, gdouble *out)
{
  for (; *keys; keys++)
    if (json_object_has_member (o, *keys))
      {
        JsonNode *n = json_object_get_member (o, *keys);
        if (!JSON_NODE_HOLDS_VALUE (n))
          continue;
        if (json_node_get_value_type (n) == G_TYPE_STRING)
          {
            const gchar *s = json_node_get_string (n);
            gchar *end = NULL;
            if (!s || !*s)
              continue;
            *out = g_ascii_strtod (s, &end);
            if (end != s)
              return TRUE;
          }
        else
          {
            *out = json_node_get_double (n);
            return TRUE;
          }
      }
  return FALSE;
}

static void
parse_json_object (JsonObject *o, GeoResult *res)
{
  static const gchar *const ip_keys[] = { "ip", "query", "ip_addr", "ipAddress", "address", NULL };
  static const gchar *const lat_keys[] = { "lat", "latitude", NULL };
  static const gchar *const lon_keys[] = { "lon", "lng", "longitude", NULL };
  static const gchar *const city_keys[] = { "city", "cityName", NULL };
  static const gchar *const country_keys[] = { "country_code", "countryCode", "country_iso",
                                               "country", "countryName", NULL };
  const gchar *ip = str_member (o, ip_keys);
  const gchar *loc = json_object_has_member (o, "loc") ? str_member (o, (const gchar *const[]) { "loc", NULL }) : NULL;
  const gchar *city = str_member (o, city_keys);
  const gchar *country = str_member (o, country_keys);

  if (ip && !res->ip)
    res->ip = g_strdup (ip);

  if (loc && strchr (loc, ','))
    {
      res->lat = g_ascii_strtod (loc, NULL);
      res->lon = g_ascii_strtod (strchr (loc, ',') + 1, NULL);
      res->have_loc = TRUE;
    }
  else if (num_member (o, lat_keys, &res->lat) && num_member (o, lon_keys, &res->lon))
    res->have_loc = TRUE;

  /* reject the 0,0 "null island" some services return for unknown IPs */
  if (res->have_loc && res->lat == 0.0 && res->lon == 0.0)
    res->have_loc = FALSE;

  if (!res->place && (city || country))
    res->place = city && country ? g_strdup_printf ("%s, %s", city, country)
                                 : g_strdup (city ? city : country);

  /* some services nest coordinates, e.g. { "location": { "latitude": .. } } */
  if (!res->have_loc)
    {
      static const gchar *const nests[] = { "location", "geo", "data", NULL };
      for (const gchar *const *k = nests; *k && !res->have_loc; k++)
        if (json_object_has_member (o, *k)
            && JSON_NODE_HOLDS_OBJECT (json_object_get_member (o, *k)))
          parse_json_object (json_object_get_object_member (o, *k), res);
    }
}

static gboolean
parse_response (const gchar *txt, gsize len, GeoResult *res, gchar **error)
{
  gchar *trim = g_strstrip (g_strndup (txt, len));
  gboolean ok = FALSE;

  if (*trim == '{')
    {
      JsonParser *p = json_parser_new ();
      if (json_parser_load_from_data (p, trim, -1, NULL)
          && JSON_NODE_HOLDS_OBJECT (json_parser_get_root (p)))
        {
          parse_json_object (json_node_get_object (json_parser_get_root (p)), res);
          ok = res->ip || res->have_loc;
          if (!ok)
            *error = g_strdup (_("no IP or location in the response"));
        }
      else
        *error = g_strdup (_("invalid JSON"));
      g_object_unref (p);
    }
  else
    {
      /* plain text: the first token must be an IP address */
      gchar *nl = strpbrk (trim, " \t\r\n");
      GInetAddress *addr;
      if (nl)
        *nl = '\0';
      addr = g_inet_address_new_from_string (trim);
      if (addr)
        {
          res->ip = g_strdup (trim);
          ok = TRUE;
          g_object_unref (addr);
        }
      else
        *error = g_strdup (_("response is not an IP address"));
    }
  g_free (trim);
  return ok;
}

static void start_endpoint_job (NvNet *net);

static void
geo_finish (GeoJob *job)
{
  NvNet *net = job->net;
  net->geo_busy = FALSE;
  geo_job_free (job);
  if (net->endpoint_pending)
    start_endpoint_job (net);
  emit_changed (net);
}

/* where the public address puts us: home, or the VPN exit */
static void
apply_self (GeoJob *job, gdouble lat, gdouble lon, const gchar *place)
{
  NvNet *net = job->net;
  const gchar *ip = net->public_ip ? net->public_ip : "?";

  if (job->via_vpn)
    {
      if (!net->have_vpn_exit && !net->have_vpn_endpoint)
        net->tunnel_seen_at = net_clock (net);
      net->have_vpn_exit = TRUE;
      net->vpn_exit_lat = lat;
      net->vpn_exit_lon = lon;
      g_free (net->vpn_exit_place);
      net->vpn_exit_place = g_strdup (place);
      set_status (net, g_strdup_printf (_("%s · %s (VPN exit)"), ip, place ? place : _("location found")));
      return;
    }
  if (!net->manual_home)
    {
      net->have_home = TRUE;
      net->home_lat = lat;
      net->home_lon = lon;
      net->home_from_lookup = TRUE;
    }
  g_free (net->home_place);
  net->home_place = g_strdup (place);
  set_status (net, g_strdup_printf ("%s · %s", ip, place ? place : _("location found")));
}

static gboolean
locate_offline (NvNet *net, const gchar *ip, gdouble *lat, gdouble *lon, gchar **place)
{
  return net->geoip && ip && nv_geoip_lookup_str (net->geoip, ip, lat, lon, place);
}

static void
set_endpoint_loc (NvNet *net, gdouble lat, gdouble lon, const gchar *place)
{
  /* a new server (or the first one) gets labelled on the globe */
  if (!net->have_vpn_endpoint || fabs (lat - net->vpn_endpoint_lat) > 0.01
      || fabs (lon - net->vpn_endpoint_lon) > 0.01)
    net->tunnel_seen_at = net_clock (net);
  net->have_vpn_endpoint = TRUE;
  net->vpn_endpoint_lat = lat;
  net->vpn_endpoint_lon = lon;
  g_free (net->vpn_endpoint_place);
  net->vpn_endpoint_place = g_strdup (place);
  net->endpoint_pending = FALSE;
}

static void start_target (GeoJob *job);

/* locate the VPN server (offline, else online), then go on */
static void
start_endpoint (GeoJob *job)
{
  NvNet *net = job->net;
  gdouble lat, lon;
  gchar *place = NULL, *url;

  if (!net->vpn_up || !net->vpn_endpoint_ip || net->have_vpn_endpoint)
    goto next;
  if (locate_offline (net, net->vpn_endpoint_ip, &lat, &lon, &place))
    {
      set_endpoint_loc (net, lat, lon, place);
      g_free (place);
      goto next;
    }
  url = net->online_geo ? geo_url_for (job->geo_url, net->vpn_endpoint_ip) : NULL;
  if (url)
    {
      geo_job_get (job, STAGE_ENDPOINT, url);
      g_free (url);
      return;
    }
next:
  if (job->endpoint_only)
    geo_finish (job);
  else
    start_target (job);
}

static void
start_endpoint_job (NvNet *net)
{
  GeoJob *job;
  if (net->geo_busy)
    {
      net->endpoint_pending = TRUE;
      return;
    }
  net->endpoint_pending = FALSE;
  net->geo_busy = TRUE;
  job = g_new0 (GeoJob, 1);
  job->net = net;
  job->via_vpn = net->vpn_up;
  job->endpoint_only = TRUE;
  job->geo_url = g_strdup (net->geo_url);
  start_endpoint (job);
}

static void
resolve_done (GObject *src, GAsyncResult *res, gpointer data)
{
  GeoJob *job = data;
  GError *err = NULL;
  GList *addrs = g_resolver_lookup_by_name_finish (G_RESOLVER (src), res, &err);
  gchar *ip = NULL, *url;

  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_error_free (err);
      geo_job_free (job);   /* @net may be gone */
      return;
    }
  for (GList *l = addrs; l && !ip; l = l->next)
    if (!g_inet_address_get_is_loopback (l->data)
        && !g_inet_address_get_is_site_local (l->data)
        && !g_inet_address_get_is_link_local (l->data))
      ip = g_inet_address_to_string (l->data);
  g_resolver_free_addresses (addrs);
  g_clear_error (&err);

  {
    gdouble lat, lon;
    gchar *place = NULL;
    if (locate_offline (job->net, ip, &lat, &lon, &place))
      {
        NvNet *net = job->net;
        net->have_target = TRUE;
        net->target_lat = lat;
        net->target_lon = lon;
        g_free (net->target_place);
        net->target_place = place;
        g_free (ip);
        geo_finish (job);
        return;
      }
  }
  url = ip && job->net->online_geo ? geo_url_for (job->geo_url, ip) : NULL;
  if (url)
    geo_job_get (job, STAGE_TARGET, url);
  else
    {
      job->net->have_target = FALSE;
      geo_finish (job);
    }
  g_free (ip);
  g_free (url);
}

static void
start_target (GeoJob *job)
{
  GResolver *resolver;

  if (!job->target_host || !*job->target_host
      || ((!job->geo_url || !*job->geo_url) && !job->net->geoip))
    {
      job->net->have_target = FALSE;
      geo_finish (job);
      return;
    }
  resolver = g_resolver_get_default ();
  g_resolver_lookup_by_name_async (resolver, job->target_host, job->net->cancel, resolve_done, job);
  g_object_unref (resolver);
}

static void
geo_done (GObject *src, GAsyncResult *ares, gpointer data)
{
  GeoJob *job = data;
  NvNet *net = job->net;
  GError *err = NULL;
  GBytes *body = soup_session_send_and_read_finish (SOUP_SESSION (src), ares, &err);
  GeoResult res = { 0 };
  gchar *perr = NULL;
  gboolean ok = FALSE;
  guint status;

  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_error_free (err);
      if (body)
        g_bytes_unref (body);
      geo_job_free (job);   /* @net may be gone */
      return;
    }

  status = soup_message_get_status (job->msg);
  if (!body)
    perr = g_strdup (err ? err->message : _("request failed"));
  else if (!SOUP_STATUS_IS_SUCCESSFUL (status))
    perr = g_strdup_printf ("HTTP %u %s", status, soup_message_get_reason_phrase (job->msg));
  else
    {
      gsize len;
      const gchar *txt = g_bytes_get_data (body, &len);
      ok = parse_response (txt, len, &res, &perr);
    }
  if (body)
    g_bytes_unref (body);
  g_clear_error (&err);

  switch (job->stage)
    {
    case STAGE_IP:
      if (!ok)
        {
          set_status (net, g_strdup_printf (_("Address lookup failed: %s"), perr));
          g_free (perr);
          geo_finish (job);
          return;
        }
      g_free (net->public_ip);
      net->public_ip = g_strdup (res.ip);
      if (res.have_loc)
        {
          apply_self (job, res.lat, res.lon, res.place);
          start_endpoint (job);
        }
      else
        {
          gdouble lat, lon;
          gchar *place = NULL;
          gchar *url = res.ip ? geo_url_for (job->geo_url, res.ip) : NULL;
          if (locate_offline (net, res.ip, &lat, &lon, &place))
            {
              apply_self (job, lat, lon, place);
              start_endpoint (job);
            }
          else if (url)
            {
              set_status (net, g_strdup_printf (_("%s · no location"), res.ip ? res.ip : "?"));
              geo_job_get (job, STAGE_HOME, url);
            }
          else
            {
              set_status (net, g_strdup_printf (_("%s · no location"), res.ip ? res.ip : "?"));
              start_endpoint (job);
            }
          g_free (place);
          g_free (url);
        }
      break;

    case STAGE_HOME:
      if (ok && res.have_loc)
        apply_self (job, res.lat, res.lon, res.place);
      else
        set_status (net, g_strdup_printf (_("%s · location lookup failed: %s"),
                                          net->public_ip ? net->public_ip : "?",
                                          perr ? perr : _("no location in the response")));
      start_endpoint (job);
      break;

    case STAGE_ENDPOINT:
      if (ok && res.have_loc)
        set_endpoint_loc (net, res.lat, res.lon, res.place);
      if (job->endpoint_only)
        geo_finish (job);
      else
        start_target (job);
      break;

    case STAGE_TARGET:
      if (ok && res.have_loc)
        {
          net->have_target = TRUE;
          net->target_lat = res.lat;
          net->target_lon = res.lon;
          g_free (net->target_place);
          net->target_place = g_strdup (res.place);
        }
      else
        net->have_target = FALSE;
      geo_finish (job);
      break;
    }

  g_free (perr);
  geo_result_clear (&res);
}

static void
geo_job_get (GeoJob *job, Stage stage, const gchar *url)
{
  NvNet *net = job->net;
  SoupMessage *msg = soup_message_new ("GET", url);

  if (!msg)
    {
      if (stage == STAGE_IP)
        {
          set_status (net, g_strdup_printf (_("Invalid lookup URL: %s"), url));
          geo_finish (job);
        }
      else if (stage == STAGE_HOME)
        {
          set_status (net, g_strdup_printf (_("Invalid location URL: %s"), url));
          start_endpoint (job);
        }
      else if (stage == STAGE_ENDPOINT && !job->endpoint_only)
        start_target (job);
      else
        geo_finish (job);
      return;
    }
  nv_net_soup (net);
  /* ask for JSON, but accept plain text from services like ifconfig.me */
  soup_message_headers_append (soup_message_get_request_headers (msg), "Accept",
                               "application/json, text/plain;q=0.9, */*;q=0.5");
  g_clear_object (&job->msg);
  job->msg = msg;
  job->stage = stage;
  soup_session_send_and_read_async (net->soup, msg, G_PRIORITY_LOW, net->cancel, geo_done, job);
}

void
nv_net_geolocate (NvNet *net, const gchar *ip_url, const gchar *geo_url, const gchar *target_host)
{
  GeoJob *job;

  if (net->geo_busy)
    return;
  net->geo_busy = TRUE;
  job = g_new0 (GeoJob, 1);
  job->net = net;
  job->via_vpn = net->vpn_up;
  job->ip_url = g_strdup (ip_url);
  job->geo_url = g_strdup (geo_url);
  job->target_host = g_strdup (target_host);

  if (ip_url && *ip_url)
    geo_job_get (job, STAGE_IP, ip_url);
  else
    {
      /* no address service: location of the target only */
      g_clear_pointer (&net->public_ip, g_free);
      start_target (job);
    }
}

/* ------------------------------------------------------------------ */
/* formatting                                                          */

static gchar *
fmt_units (gdouble v, const gchar *suffix)
{
  static const gchar *units[] = { "B", "KB", "MB", "GB", "TB" };
  guint u = 0;
  while (v >= 1000.0 && u < G_N_ELEMENTS (units) - 1)
    {
      v /= 1000.0;
      u++;
    }
  if (u == 0)
    return g_strdup_printf ("%.0f %s%s", v, units[u], suffix);
  return g_strdup_printf (v < 10 ? "%.2f %s%s" : v < 100 ? "%.1f %s%s" : "%.0f %s%s",
                          v, units[u], suffix);
}

gchar *
nv_format_rate (gdouble bps)
{
  return fmt_units (bps, "/s");
}

gchar *
nv_format_bytes (guint64 bytes)
{
  return fmt_units ((gdouble) bytes, "");
}
