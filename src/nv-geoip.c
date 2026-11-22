/*
 * xfce4-net-visual — offline IP geolocation (MaxMind DB format).
 */
#include "nv-geoip.h"

#include <string.h>
#include <glib/gstdio.h>
#include <glib/gi18n-lib.h>
#include <libsoup/soup.h>
#include <maxminddb.h>

struct _NvGeoIP {
  MMDB_s  mmdb;
  gchar  *path;
  gchar  *desc;
};

gchar *
nv_geoip_user_path (void)
{
  return g_build_filename (g_get_user_data_dir (), "xfce4-net-visual", "dbip-city-lite.mmdb", NULL);
}

gchar *
nv_geoip_find (void)
{
  static const gchar *system_paths[] = {
    "/usr/share/GeoIP/GeoLite2-City.mmdb",
    "/usr/share/GeoIP/dbip-city-lite.mmdb",
    "/usr/share/GeoIP/dbip-city.mmdb",
    "/var/lib/GeoIP/GeoLite2-City.mmdb",
    "/var/lib/GeoIP/dbip-city-lite.mmdb",
    "/usr/local/share/GeoIP/GeoLite2-City.mmdb",
  };
  gchar *p = nv_geoip_user_path ();

  if (g_file_test (p, G_FILE_TEST_IS_REGULAR))
    return p;
  g_free (p);
  for (guint i = 0; i < G_N_ELEMENTS (system_paths); i++)
    if (g_file_test (system_paths[i], G_FILE_TEST_IS_REGULAR))
      return g_strdup (system_paths[i]);

  /* any other city database dropped into the usual directories */
  {
    static const gchar *dirs[] = { "/usr/share/GeoIP", "/var/lib/GeoIP" };
    for (guint d = 0; d < G_N_ELEMENTS (dirs); d++)
      {
        GDir *dir = g_dir_open (dirs[d], 0, NULL);
        const gchar *name;
        gchar *found = NULL;
        if (!dir)
          continue;
        while (!found && (name = g_dir_read_name (dir)))
          {
            gchar *lower = g_ascii_strdown (name, -1);
            if (g_str_has_suffix (lower, ".mmdb") && strstr (lower, "city"))
              found = g_build_filename (dirs[d], name, NULL);
            g_free (lower);
          }
        g_dir_close (dir);
        if (found)
          return found;
      }
  }
  return NULL;
}

NvGeoIP *
nv_geoip_open (const gchar *path, GError **error)
{
  NvGeoIP *db;
  gchar *p = path && *path ? g_strdup (path) : nv_geoip_find ();
  gint rc;

  if (!p)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("no location database installed"));
      return NULL;
    }
  db = g_new0 (NvGeoIP, 1);
  rc = MMDB_open (p, MMDB_MODE_MMAP, &db->mmdb);
  if (rc != MMDB_SUCCESS)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: %s", p, MMDB_strerror (rc));
      g_free (db);
      g_free (p);
      return NULL;
    }
  db->path = p;
  {
    GDateTime *dt = g_date_time_new_from_unix_utc (db->mmdb.metadata.build_epoch);
    gchar *day = dt ? g_date_time_format (dt, "%Y-%m-%d") : g_strdup ("?");
    db->desc = g_strdup_printf (_("%s, built %s"), db->mmdb.metadata.database_type, day);
    g_free (day);
    if (dt)
      g_date_time_unref (dt);
  }
  return db;
}

void
nv_geoip_close (NvGeoIP *db)
{
  if (!db)
    return;
  MMDB_close (&db->mmdb);
  g_free (db->path);
  g_free (db->desc);
  g_free (db);
}

const gchar *
nv_geoip_path (const NvGeoIP *db)
{
  return db ? db->path : NULL;
}

const gchar *
nv_geoip_description (const NvGeoIP *db)
{
  return db ? db->desc : NULL;
}

static gchar *
entry_string (MMDB_entry_s *e, const gchar *const *path)
{
  MMDB_entry_data_s d;
  if (MMDB_aget_value (e, &d, path) != MMDB_SUCCESS || !d.has_data
      || d.type != MMDB_DATA_TYPE_UTF8_STRING || d.data_size == 0)
    return NULL;
  return g_strndup (d.utf8_string, d.data_size);
}

static gboolean
entry_double (MMDB_entry_s *e, const gchar *const *path, gdouble *out)
{
  MMDB_entry_data_s d;
  if (MMDB_aget_value (e, &d, path) != MMDB_SUCCESS || !d.has_data)
    return FALSE;
  if (d.type == MMDB_DATA_TYPE_DOUBLE)
    *out = d.double_value;
  else if (d.type == MMDB_DATA_TYPE_FLOAT)
    *out = d.float_value;
  else
    return FALSE;
  return TRUE;
}

static gboolean
from_result (MMDB_lookup_result_s *res, gdouble *lat, gdouble *lon, gchar **place)
{
  static const gchar *const p_lat[] = { "location", "latitude", NULL };
  static const gchar *const p_lon[] = { "location", "longitude", NULL };
  static const gchar *const p_city[] = { "city", "names", "en", NULL };
  static const gchar *const p_cc[] = { "country", "iso_code", NULL };
  gdouble la, lo;

  if (!res->found_entry)
    return FALSE;
  if (!entry_double (&res->entry, p_lat, &la) || !entry_double (&res->entry, p_lon, &lo))
    return FALSE;
  if (la == 0 && lo == 0)
    return FALSE;
  *lat = la;
  *lon = lo;
  if (place)
    {
      gchar *city = entry_string (&res->entry, p_city);
      gchar *cc = entry_string (&res->entry, p_cc);
      *place = city && cc ? g_strdup_printf ("%s, %s", city, cc)
             : city ? g_strdup (city) : g_strdup (cc);
      g_free (city);
      g_free (cc);
    }
  return TRUE;
}

gboolean
nv_geoip_lookup (NvGeoIP *db, const struct sockaddr *sa, gdouble *lat, gdouble *lon, gchar **place)
{
  MMDB_lookup_result_s res;
  gint err = 0;

  if (!db)
    return FALSE;
  res = MMDB_lookup_sockaddr (&db->mmdb, sa, &err);
  return err == MMDB_SUCCESS && from_result (&res, lat, lon, place);
}

gboolean
nv_geoip_lookup_str (NvGeoIP *db, const gchar *ip, gdouble *lat, gdouble *lon, gchar **place)
{
  MMDB_lookup_result_s res;
  gint gai = 0, err = 0;

  if (!db || !ip)
    return FALSE;
  res = MMDB_lookup_string (&db->mmdb, ip, &gai, &err);
  return gai == 0 && err == MMDB_SUCCESS && from_result (&res, lat, lon, place);
}

/* ------------------------------------------------------------------ */
/* DB-IP City Lite download                                            */

typedef struct {
  SoupSession  *session;
  GCancellable *cancel;
  NvGeoIPDownloadDone done;
  gpointer      data;
  gint          attempt;     /* 0 = this month, 1 = last month */
  SoupMessage  *msg;
  gchar        *dest, *part;
} Download;

static void download_try (Download *dl);

static void
download_finish (Download *dl, GError *err)
{
  dl->done (err, dl->data);
  if (err)
    g_error_free (err);
  g_clear_object (&dl->msg);
  g_clear_object (&dl->session);
  g_clear_object (&dl->cancel);
  g_free (dl->dest);
  g_free (dl->part);
  g_free (dl);
}

static void
splice_done (GObject *src, GAsyncResult *res, gpointer data)
{
  Download *dl = data;
  GError *err = NULL;
  GFile *part, *dest;

  if (g_output_stream_splice_finish (G_OUTPUT_STREAM (src), res, &err) < 0)
    {
      g_unlink (dl->part);
      download_finish (dl, err);
      return;
    }
  part = g_file_new_for_path (dl->part);
  dest = g_file_new_for_path (dl->dest);
  if (g_file_move (part, dest, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, &err))
    {
      /* make sure it is a usable database before calling it done */
      NvGeoIP *db = nv_geoip_open (dl->dest, &err);
      nv_geoip_close (db);
    }
  g_object_unref (part);
  g_object_unref (dest);
  download_finish (dl, err);
}

static void
send_done (GObject *src, GAsyncResult *res, gpointer data)
{
  Download *dl = data;
  GError *err = NULL;
  GInputStream *in = soup_session_send_finish (SOUP_SESSION (src), res, &err);
  guint status;
  GZlibDecompressor *gz;
  GInputStream *conv;
  GFile *file;
  GFileOutputStream *out;
  gchar *dir;

  if (!in)
    {
      download_finish (dl, err);
      return;
    }
  status = soup_message_get_status (dl->msg);
  if (status == SOUP_STATUS_NOT_FOUND && dl->attempt == 0)
    {
      /* this month's file isn't published yet */
      g_object_unref (in);
      dl->attempt++;
      download_try (dl);
      return;
    }
  if (!SOUP_STATUS_IS_SUCCESSFUL (status))
    {
      g_object_unref (in);
      download_finish (dl, g_error_new (G_IO_ERROR, G_IO_ERROR_FAILED, "HTTP %u %s", status,
                                        soup_message_get_reason_phrase (dl->msg)));
      return;
    }

  dir = g_path_get_dirname (dl->dest);
  g_mkdir_with_parents (dir, 0755);
  g_free (dir);
  file = g_file_new_for_path (dl->part);
  out = g_file_replace (file, NULL, FALSE, G_FILE_CREATE_NONE, dl->cancel, &err);
  g_object_unref (file);
  if (!out)
    {
      g_object_unref (in);
      download_finish (dl, err);
      return;
    }
  gz = g_zlib_decompressor_new (G_ZLIB_COMPRESSOR_FORMAT_GZIP);
  conv = g_converter_input_stream_new (in, G_CONVERTER (gz));
  g_object_unref (gz);
  g_object_unref (in);
  g_output_stream_splice_async (G_OUTPUT_STREAM (out), conv,
                                G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
                                G_PRIORITY_LOW, dl->cancel, splice_done, dl);
  g_object_unref (conv);
  g_object_unref (out);
}

static void
download_try (Download *dl)
{
  GDateTime *now = g_date_time_new_now_utc ();
  GDateTime *when = g_date_time_add_months (now, -dl->attempt);
  gchar *month = g_date_time_format (when, "%Y-%m");
  gchar *url = g_strdup_printf ("https://download.db-ip.com/free/dbip-city-lite-%s.mmdb.gz", month);

  g_clear_object (&dl->msg);
  dl->msg = soup_message_new ("GET", url);
  soup_session_send_async (dl->session, dl->msg, G_PRIORITY_LOW, dl->cancel, send_done, dl);
  g_free (url);
  g_free (month);
  g_date_time_unref (when);
  g_date_time_unref (now);
}

void
nv_geoip_download (gpointer session, GCancellable *cancel, NvGeoIPDownloadDone done, gpointer data)
{
  Download *dl = g_new0 (Download, 1);
  dl->session = g_object_ref (session);
  dl->cancel = cancel ? g_object_ref (cancel) : NULL;
  dl->done = done;
  dl->data = data;
  dl->dest = nv_geoip_user_path ();
  dl->part = g_strconcat (dl->dest, ".part", NULL);
  download_try (dl);
}
