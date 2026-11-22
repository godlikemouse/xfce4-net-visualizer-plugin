/*
 * xfce4-net-visual — network sampling, ping and geolocation.
 */
#pragma once

#include <gtk/gtk.h>
#include "nv-config.h"
#include "nv-geoip.h"
#include "nv-conn.h"

typedef struct {
  gchar   *name;        /* interface, or NULL for the automatic aggregate */
  GdkRGBA  color;
  guint64  last_rx, last_tx;
  gboolean have_last;
  gfloat  *rx, *tx;     /* ring buffers, bytes/s */
  gint     cap, head, count;
  gdouble  rx_rate, tx_rate;
  gboolean present;
  gboolean up;
  gchar   *ipv4;
  gchar   *ipv4_dev;    /* interface that carries ipv4 */
} NvSeries;

typedef void (*NvNetChanged) (gpointer data);

typedef struct _NvNet NvNet;
struct _NvNet {
  GPtrArray *series;    /* NvSeries* */
  gint       history;
  guint64    total_rx, total_tx;   /* bytes since the plugin started */
  gboolean   link_up;
  gchar     *local_ip;
  gchar     *local_iface;

  gboolean   ping_ok;
  gdouble    ping_ms;
  gboolean   ping_busy;
  gint       ping_failures;
  gboolean   ping_done_once;

  gchar     *public_ip;
  gboolean   manual_home;
  gboolean   have_home;
  gdouble    home_lat, home_lon;
  gchar     *home_place;
  gboolean   geo_busy;
  gchar     *geo_status;   /* human-readable result of the last lookup */
  gboolean   have_target;
  gdouble    target_lat, target_lon;
  gchar     *target_place;

  /* VPN */
  gchar     *vpn_device;   /* "" / NULL = not configured */
  gboolean   vpn_present;  /* interface exists */
  gboolean   vpn_up;       /* interface has IFF_UP */
  gchar     *vpn_ip;
  gboolean   vpn_busy;     /* connect / disconnect command running */
  gboolean   vpn_busy_on;  /* direction of the running command */
  gchar     *vpn_error;    /* last command failure, or NULL */
  /* where the address lookup places us while the VPN is up: the exit */
  gboolean   have_vpn_exit;
  gdouble    vpn_exit_lat, vpn_exit_lon;
  gchar     *vpn_exit_place;
  /* the VPN server, from the endpoint command's output */
  gchar     *vpn_endpoint_ip;
  gboolean   have_vpn_endpoint;
  gdouble    vpn_endpoint_lat, vpn_endpoint_lon;
  gchar     *vpn_endpoint_place;
  gboolean   endpoint_busy;
  gboolean   endpoint_pending;   /* located once the running lookup ends */
  gchar     *endpoint_error;
  gdouble    tunnel_seen_at;     /* renderer clock when the tunnel end became known */
  /* have_home came from a lookup with the VPN off: worth remembering */
  gboolean   home_from_lookup;

  /* offline location database */
  NvGeoIP   *geoip;
  gchar     *geoip_cfg;          /* configured path, "" = search */
  gchar     *geoip_error;
  /* online lookups allowed, and the template for them */
  gboolean   online_geo;
  gchar     *geo_url;

  /* live connections */
  NvConn    *conn;
  gboolean   conn_enabled;
  gchar    **conn_devices;
  gint64     time_base;          /* monotonic µs matching the renderer clock */

  GCancellable *cancel;
  gpointer      soup;    /* SoupSession*, created lazily */

  NvNetChanged changed;
  gpointer     changed_data;
};

NvNet     *nv_net_new             (void);
void       nv_net_free            (NvNet *net);
void       nv_net_configure       (NvNet *net, const NvConfig *cfg);
void       nv_net_sample          (NvNet *net, gdouble dt);
void       nv_net_ping            (NvNet *net, const gchar *host);
/* @ip_url: service returning the public IP (JSON or plain text); may be empty.
 * @geo_url: location service template containing "{ip}"; may be empty. */
void       nv_net_geolocate       (NvNet *net, const gchar *ip_url, const gchar *geo_url,
                                   const gchar *target_host);
void       nv_net_set_manual_home (NvNet *net, gboolean manual, gdouble lat, gdouble lon);

/* runs @cmd with /bin/sh -c; @turning_on only labels the busy state */
void       nv_net_vpn_run         (NvNet *net, const gchar *cmd, gboolean turning_on);

/* run @cmd and take the VPN server address from its output */
void       nv_net_vpn_endpoint    (NvNet *net, const gchar *cmd);
/* where the tunnel ends: the server if known, else the exit; FALSE when
 * the VPN is down or neither is known */
gboolean   nv_net_vpn_tunnel_end  (const NvNet *net, gdouble *lat, gdouble *lon, const gchar **place);
/* (re)open the offline database; @path "" searches */
void       nv_net_reload_geoip    (NvNet *net, const gchar *path);
/* seed home from the location remembered in the settings */
void       nv_net_set_home_cache  (NvNet *net, gboolean valid, gdouble lat, gdouble lon,
                                   const gchar *place);

/* the shared SoupSession */
gpointer   nv_net_soup            (NvNet *net);

/* i in 0..count-1, oldest first */
gfloat     nv_series_get          (const NvSeries *s, gint i, gboolean upload);

/* all interfaces in /sys/class/net, sorted; free with g_strfreev */
gchar    **nv_net_list_interfaces (void);

/* "1.4 MB/s", "820 KB" ... */
gchar     *nv_format_rate         (gdouble bytes_per_sec);
gchar     *nv_format_bytes        (guint64 bytes);
