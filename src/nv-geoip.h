/*
 * xfce4-net-visual — offline IP geolocation (MaxMind DB format).
 *
 * Works with any city-level .mmdb: DB-IP City Lite, MaxMind GeoLite2-City,
 * and so on.  Lookups never leave the machine.
 */
#pragma once

#include <gio/gio.h>
#include <sys/socket.h>

typedef struct _NvGeoIP NvGeoIP;

/* @path NULL or "" searches the usual locations */
NvGeoIP     *nv_geoip_open        (const gchar *path, GError **error);
void         nv_geoip_close       (NvGeoIP *db);
const gchar *nv_geoip_path        (const NvGeoIP *db);
/* "DBIP-City-Lite, built 2026-11-01" */
const gchar *nv_geoip_description (const NvGeoIP *db);

/* @place (may be NULL) receives "City, CC" or "CC"; free with g_free */
gboolean     nv_geoip_lookup      (NvGeoIP *db, const struct sockaddr *sa,
                                   gdouble *lat, gdouble *lon, gchar **place);
gboolean     nv_geoip_lookup_str  (NvGeoIP *db, const gchar *ip,
                                   gdouble *lat, gdouble *lon, gchar **place);

/* first existing database from the search list, or NULL */
gchar       *nv_geoip_find        (void);
/* where the built-in downloader stores DB-IP City Lite */
gchar       *nv_geoip_user_path   (void);

/* Download DB-IP City Lite (CC BY 4.0) into nv_geoip_user_path().
 * @session is a SoupSession.  @done gets NULL on success or an error. */
typedef void (*NvGeoIPDownloadDone) (const GError *error, gpointer data);
void         nv_geoip_download    (gpointer session, GCancellable *cancel,
                                   NvGeoIPDownloadDone done, gpointer data);
