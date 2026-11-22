/*
 * xfce4-net-visual — live connections, located on the map.
 *
 * Sockets are read with the kernel's sock_diag netlink interface, which an
 * unprivileged user may query.  TCP sockets carry exact byte counters; UDP
 * (QUIC etc.) has none, so each interface's traffic that TCP doesn't
 * account for is shared between its connected UDP sockets.  Remote
 * addresses are located with the offline database only.
 */
#pragma once

#include <glib.h>
#include "nv-geoip.h"

typedef struct {
  gdouble  lat, lon;
  gchar   *place;        /* "Ashburn, US" */
  gchar   *ip;           /* busiest remote address here */
  gchar   *apps;         /* programs talking to it: "firefox, slack +1" */
  gdouble  rate;         /* smoothed bytes/s */
  gdouble  seen;         /* clock time first seen */
  gdouble  active;       /* last time bytes moved */
  gdouble  burst;        /* last sudden rise (drives the pulse) */
  gdouble  gone;         /* when its last socket closed, 0 = open */
  gdouble  label_at;     /* when it appeared (or woke up after a quiet spell):
                          * its label shows for a while from then */
  gint     sockets;
  gboolean via_vpn;      /* carried by the VPN device */
} NvConnPoint;

typedef struct _NvConn NvConn;
struct _NvConn {
  GPtrArray *points;     /* NvConnPoint*, busiest first */
  gint       n_sockets;  /* public connections seen in the last sample */
  gint       n_unlocated;
  gboolean   ok;         /* netlink query worked */
  gchar     *error;

  /* private */
  GHashTable *socks;     /* cookie -> SockState */
  GHashTable *geo;       /* ip -> GeoCache */
  GHashTable *spots;     /* "lat,lon" -> NvConnPoint* (owned) */
  GHashTable *ifbytes;   /* ifname -> guint64* rx+tx */
  GHashTable *procs;     /* socket inode -> ProcEntry (owning program) */
  GHashTable *users;     /* uid -> account name */
  gdouble     proc_scan_at;
  gboolean    primed;
};

NvConn *nv_conn_new    (void);
void    nv_conn_free   (NvConn *c);
void    nv_conn_reset  (NvConn *c);
/* @devices: interface names to watch, NULL/empty = all; the VPN device is
 * always included.  @now is the renderer's clock in seconds. */
void    nv_conn_sample (NvConn *c, NvGeoIP *db, const gchar *const *devices,
                        const gchar *vpn_device, gdouble now, gdouble dt);
/* a place that was quiet this long counts as new again when traffic returns */
#define NV_CONN_QUIET_S 30.0

/* 0..1 visibility of a point (fades in, out and when idle) */
gdouble nv_conn_point_alpha (const NvConnPoint *p, gdouble now);
