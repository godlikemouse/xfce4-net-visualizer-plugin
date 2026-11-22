/*
 * xfce4-net-visual — live connections, located on the map.
 */
#include "nv-conn.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <pwd.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/tcp.h>

/* kernel TCP states (include/net/tcp_states.h, not exported to userspace) */
enum { ST_ESTABLISHED = 1, ST_SYN_SENT = 2, ST_FIN_WAIT1 = 4, ST_FIN_WAIT2 = 5,
       ST_CLOSE_WAIT = 8, ST_LAST_ACK = 9 };

#define SPOT_LINGER   20.0   /* s a closed spot stays (fading) */
#define IDLE_FADE     45.0   /* s an idle but open spot takes to dim */
#define MAX_SPOTS     400
#define MAX_GEO_CACHE 8192

typedef struct {
  guint64  bytes;
  gint     gen;
} SockState;

typedef struct {
  gboolean ok;
  gdouble  lat, lon;
  gchar   *place;
} GeoCache;

/* one socket of the current sample */
typedef struct {
  guint64  cookie;
  gchar   *remote;       /* address string */
  gchar   *ifname;       /* local interface */
  gboolean udp;
  guint64  bytes;        /* tcp only */
  gdouble  delta;        /* bytes moved since the last sample */
  guint64  inode;
  guint32  uid;
  const gchar *app;      /* owning program (borrowed from the proc cache) */
  struct sockaddr_storage sa;
} Sock;

typedef struct {
  gchar *name;           /* NULL: looked for, not found */
  gint   gen;
} ProcEntry;

static void
proc_entry_free (gpointer p)
{
  ProcEntry *e = p;
  g_free (e->name);
  g_free (e);
}

static void
geo_cache_free (gpointer p)
{
  GeoCache *g = p;
  g_free (g->place);
  g_free (g);
}

static void
point_free (gpointer p)
{
  NvConnPoint *pt = p;
  g_free (pt->place);
  g_free (pt->ip);
  g_free (pt->apps);
  g_free (pt);
}

static void
sock_clear (gpointer p)
{
  Sock *s = p;
  g_free (s->remote);
  g_free (s->ifname);
}

NvConn *
nv_conn_new (void)
{
  NvConn *c = g_new0 (NvConn, 1);
  c->points = g_ptr_array_new ();
  c->socks = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free, g_free);
  c->geo = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, geo_cache_free);
  c->spots = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, point_free);
  c->ifbytes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  c->procs = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free, proc_entry_free);
  c->users = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  c->proc_scan_at = -1000;
  c->ok = TRUE;
  return c;
}

void
nv_conn_reset (NvConn *c)
{
  g_ptr_array_set_size (c->points, 0);
  g_hash_table_remove_all (c->socks);
  g_hash_table_remove_all (c->geo);
  g_hash_table_remove_all (c->spots);
  g_hash_table_remove_all (c->ifbytes);
  g_hash_table_remove_all (c->procs);
  c->proc_scan_at = -1000;
  c->primed = FALSE;
  c->n_sockets = c->n_unlocated = 0;
}

void
nv_conn_free (NvConn *c)
{
  if (!c)
    return;
  g_ptr_array_unref (c->points);
  g_hash_table_unref (c->socks);
  g_hash_table_unref (c->geo);
  g_hash_table_unref (c->spots);
  g_hash_table_unref (c->ifbytes);
  g_hash_table_unref (c->procs);
  g_hash_table_unref (c->users);
  g_free (c->error);
  g_free (c);
}

/* ------------------------------------------------------------------ */
/* address helpers                                                     */

static gboolean
v4_public (const guint8 *a)
{
  if (a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224)
    return FALSE;
  if (a[0] == 100 && (a[1] & 0xc0) == 64)      /* 100.64/10 CGNAT */
    return FALSE;
  if (a[0] == 169 && a[1] == 254)
    return FALSE;
  if (a[0] == 172 && (a[1] & 0xf0) == 16)
    return FALSE;
  if (a[0] == 192 && a[1] == 168)
    return FALSE;
  if (a[0] == 192 && a[1] == 0 && a[2] == 0)
    return FALSE;
  if (a[0] == 198 && (a[1] & 0xfe) == 18)      /* benchmarking */
    return FALSE;
  return TRUE;
}

static gboolean
v6_public (const guint8 *a)
{
  static const guint8 zero[16] = { 0 };
  if (memcmp (a, zero, 15) == 0)               /* :: and ::1 */
    return FALSE;
  if (a[0] == 0xff)                            /* multicast */
    return FALSE;
  if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80)   /* link local */
    return FALSE;
  if ((a[0] & 0xfe) == 0xfc)                   /* unique local */
    return FALSE;
  return TRUE;
}

static gboolean
is_v4_mapped (const guint8 *a)
{
  static const guint8 pre[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
  return memcmp (a, pre, 12) == 0;
}

/* fills @sa and @str; FALSE for addresses that have no place on a map */
static gboolean
remote_addr (guint8 family, const __be32 *raw, struct sockaddr_storage *sa, gchar *str, gsize len)
{
  const guint8 *a = (const guint8 *) raw;
  memset (sa, 0, sizeof *sa);
  if (family == AF_INET6 && is_v4_mapped (a))
    {
      a += 12;
      family = AF_INET;
    }
  if (family == AF_INET)
    {
      struct sockaddr_in *s4 = (struct sockaddr_in *) sa;
      if (!v4_public (a))
        return FALSE;
      s4->sin_family = AF_INET;
      memcpy (&s4->sin_addr, a, 4);
      return inet_ntop (AF_INET, a, str, len) != NULL;
    }
  else
    {
      struct sockaddr_in6 *s6 = (struct sockaddr_in6 *) sa;
      if (!v6_public (a))
        return FALSE;
      s6->sin6_family = AF_INET6;
      memcpy (&s6->sin6_addr, a, 16);
      return inet_ntop (AF_INET6, a, str, len) != NULL;
    }
}

static void
local_str (guint8 family, const __be32 *raw, gchar *str, gsize len)
{
  const guint8 *a = (const guint8 *) raw;
  if (family == AF_INET6 && is_v4_mapped (a))
    inet_ntop (AF_INET, a + 12, str, len);
  else
    inet_ntop (family, a, str, len);
}

/* local address -> interface name */
static GHashTable *
local_addrs (void)
{
  GHashTable *map = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  struct ifaddrs *ifa, *p;
  if (getifaddrs (&ifa) != 0)
    return map;
  for (p = ifa; p; p = p->ifa_next)
    {
      gchar buf[INET6_ADDRSTRLEN];
      const void *a;
      if (!p->ifa_addr)
        continue;
      if (p->ifa_addr->sa_family == AF_INET)
        a = &((struct sockaddr_in *) p->ifa_addr)->sin_addr;
      else if (p->ifa_addr->sa_family == AF_INET6)
        a = &((struct sockaddr_in6 *) p->ifa_addr)->sin6_addr;
      else
        continue;
      if (inet_ntop (p->ifa_addr->sa_family, a, buf, sizeof buf))
        g_hash_table_replace (map, g_strdup (buf), g_strdup (p->ifa_name));
    }
  freeifaddrs (ifa);
  return map;
}

/* ------------------------------------------------------------------ */
/* sock_diag                                                           */

typedef struct {
  NvConn     *c;
  GHashTable *locals;
  const gchar *const *devices;
  const gchar *vpn;
  gboolean    udp;
  GArray     *out;      /* Sock */
} DumpCtx;

static gboolean
wanted_iface (DumpCtx *d, const gchar *ifname)
{
  if (!ifname || g_str_equal (ifname, "lo"))
    return FALSE;
  if (d->vpn && *d->vpn && g_str_equal (ifname, d->vpn))
    return TRUE;
  if (!d->devices || !d->devices[0])
    return TRUE;
  return g_strv_contains (d->devices, ifname);
}

static void
handle_msg (DumpCtx *d, struct nlmsghdr *h)
{
  struct inet_diag_msg *m = NLMSG_DATA (h);
  gint len = h->nlmsg_len - NLMSG_LENGTH (sizeof *m);
  struct rtattr *rta = (struct rtattr *) (m + 1);
  const struct tcp_info *ti = NULL;
  gsize ti_len = 0;
  gchar rbuf[INET6_ADDRSTRLEN], lbuf[INET6_ADDRSTRLEN];
  const gchar *ifname;
  Sock s = { 0 };

  if (len < 0 || m->id.idiag_dport == 0)
    return;
  if (!remote_addr (m->idiag_family, m->id.idiag_dst, &s.sa, rbuf, sizeof rbuf))
    return;
  local_str (m->idiag_family, m->id.idiag_src, lbuf, sizeof lbuf);
  ifname = g_hash_table_lookup (d->locals, lbuf);
  if (!wanted_iface (d, ifname))
    return;

  for (; RTA_OK (rta, len); rta = RTA_NEXT (rta, len))
    if (rta->rta_type == INET_DIAG_INFO)
      {
        ti = RTA_DATA (rta);
        ti_len = RTA_PAYLOAD (rta);
      }

  s.cookie = (guint64) m->id.idiag_cookie[0] | ((guint64) m->id.idiag_cookie[1] << 32);
  s.udp = d->udp;
  if (ti && ti_len >= offsetof (struct tcp_info, tcpi_bytes_received) + sizeof ti->tcpi_bytes_received)
    s.bytes = ti->tcpi_bytes_acked + ti->tcpi_bytes_received;
  s.inode = m->idiag_inode;
  s.uid = m->idiag_uid;
  s.remote = g_strdup (rbuf);
  s.ifname = g_strdup (ifname);
  g_array_append_val (d->out, s);
}

static gboolean
dump (DumpCtx *d, guint8 family, guint8 proto, guint32 states, GError **error)
{
  struct {
    struct nlmsghdr         nlh;
    struct inet_diag_req_v2 req;
  } q;
  struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
  struct timeval tv = { 0, 300000 };
  static guint32 seq;
  gchar buf[32768];
  gboolean done = FALSE, ok = TRUE;
  gint fd = socket (AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);

  if (fd < 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno), "sock_diag: %s", g_strerror (errno));
      return FALSE;
    }
  setsockopt (fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

  memset (&q, 0, sizeof q);
  q.nlh.nlmsg_len = sizeof q;
  q.nlh.nlmsg_type = SOCK_DIAG_BY_FAMILY;
  q.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  q.nlh.nlmsg_seq = ++seq;
  q.req.sdiag_family = family;
  q.req.sdiag_protocol = proto;
  q.req.idiag_states = states;
  if (proto == IPPROTO_TCP)
    q.req.idiag_ext = 1 << (INET_DIAG_INFO - 1);

  if (sendto (fd, &q, sizeof q, 0, (struct sockaddr *) &sa, sizeof sa) < 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno), "sock_diag: %s", g_strerror (errno));
      close (fd);
      return FALSE;
    }
  d->udp = proto == IPPROTO_UDP;
  while (!done)
    {
      gssize n = recv (fd, buf, sizeof buf, 0);
      struct nlmsghdr *h;
      if (n <= 0)
        {
          if (n < 0)
            g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno), "sock_diag: %s", g_strerror (errno));
          ok = n == 0;
          break;
        }
      for (h = (struct nlmsghdr *) buf; NLMSG_OK (h, (guint) n); h = NLMSG_NEXT (h, n))
        {
          if (h->nlmsg_type == NLMSG_DONE)
            {
              done = TRUE;
              break;
            }
          if (h->nlmsg_type == NLMSG_ERROR)
            {
              struct nlmsgerr *e = NLMSG_DATA (h);
              /* a missing udp_diag module only costs us UDP */
              if (proto != IPPROTO_UDP)
                {
                  g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED, "sock_diag: %s", g_strerror (-e->error));
                  ok = FALSE;
                }
              done = TRUE;
              break;
            }
          handle_msg (d, h);
        }
    }
  close (fd);
  return ok;
}

/* rx+tx per interface from /proc/net/dev */
static GHashTable *
read_ifbytes (void)
{
  GHashTable *map = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  gchar *txt = NULL, **lines;
  if (!g_file_get_contents ("/proc/net/dev", &txt, NULL, NULL))
    return map;
  lines = g_strsplit (txt, "\n", -1);
  for (gchar **l = lines; *l; l++)
    {
      gchar *colon = strchr (*l, ':');
      guint64 v[9];
      if (!colon)
        continue;
      *colon = '\0';
      if (sscanf (colon + 1, "%" G_GUINT64_FORMAT " %*s %*s %*s %*s %*s %*s %*s %" G_GUINT64_FORMAT,
                  &v[0], &v[8]) == 2)
        {
          guint64 *t = g_new (guint64, 1);
          *t = v[0] + v[8];
          g_hash_table_replace (map, g_strdup (g_strstrip (*l)), t);
        }
    }
  g_strfreev (lines);
  g_free (txt);
  return map;
}

/* ------------------------------------------------------------------ */

static GeoCache *
locate (NvConn *c, NvGeoIP *db, const Sock *s)
{
  GeoCache *g = g_hash_table_lookup (c->geo, s->remote);
  if (g)
    return g;
  if (g_hash_table_size (c->geo) > MAX_GEO_CACHE)
    g_hash_table_remove_all (c->geo);
  g = g_new0 (GeoCache, 1);
  g->ok = nv_geoip_lookup (db, (const struct sockaddr *) &s->sa, &g->lat, &g->lon, &g->place);
  g_hash_table_insert (c->geo, g_strdup (s->remote), g);
  return g;
}

static gint
by_rate (gconstpointer a, gconstpointer b)
{
  const NvConnPoint *x = *(NvConnPoint **) a, *y = *(NvConnPoint **) b;
  if (x->rate != y->rate)
    return x->rate < y->rate ? 1 : -1;
  return y->sockets - x->sockets;
}

typedef struct {
  gdouble  bytes;
  gint     sockets;
  gboolean vpn;
  gdouble  top;
  const gchar *top_ip;
  GeoCache *geo;
  GHashTable *apps;      /* name -> gdouble* bytes (+1 per socket, so idle ones count) */
} SpotAcc;

static void
spot_acc_free (gpointer p)
{
  SpotAcc *a = p;
  if (a->apps)
    g_hash_table_unref (a->apps);
  g_free (a);
}

/* ------------------------------------------------------------------ */
/* which program owns a socket                                         */

/* basename of /proc/PID/exe when readable (not truncated), else comm */
static gchar *
proc_name (const gchar *pid)
{
  gchar *path = g_strdup_printf ("/proc/%s/comm", pid);
  gchar *comm = NULL, *exe, *name = NULL;

  g_file_get_contents (path, &comm, NULL, NULL);
  g_free (path);
  if (comm)
    g_strstrip (comm);
  path = g_strdup_printf ("/proc/%s/exe", pid);
  exe = g_file_read_link (path, NULL);
  g_free (path);
  if (exe)
    {
      gchar *base = g_path_get_basename (exe);
      gchar *sp = strstr (base, " (deleted)");
      if (sp)
        *sp = '\0';
      /* comm is cut to 15 chars; keep the full name when it matches */
      if (comm && *comm && g_str_has_prefix (base, comm))
        name = base;
      else
        g_free (base);
      g_free (exe);
    }
  if (!name)
    name = comm && *comm ? g_strdup (comm) : NULL;
  g_free (comm);
  return name;
}

/* map the wanted socket inodes to programs by walking /proc/PID/fd.
 * Only our own processes can be read without root; that's where the
 * browsers and desktop apps are. */
static void
scan_procs (NvConn *c, GHashTable *wanted, gint gen)
{
  GDir *proc = g_dir_open ("/proc", 0, NULL);
  const gchar *pid;
  guint left = g_hash_table_size (wanted);

  if (!proc)
    return;
  while (left > 0 && (pid = g_dir_read_name (proc)))
    {
      gchar *fdpath;
      DIR *fds;
      struct dirent *de;
      gchar *name = NULL;

      if (!g_ascii_isdigit (pid[0]))
        continue;
      fdpath = g_strdup_printf ("/proc/%s/fd", pid);
      fds = opendir (fdpath);
      if (!fds)
        {
          g_free (fdpath);
          continue;      /* another user's process */
        }
      while ((de = readdir (fds)) && left > 0)
        {
          gchar link[64], *lp;
          gssize n;
          guint64 ino;
          if (de->d_name[0] == '.')
            continue;
          lp = g_strdup_printf ("%s/%s", fdpath, de->d_name);
          n = readlink (lp, link, sizeof link - 1);
          g_free (lp);
          if (n <= 8 || strncmp (link, "socket:[", 8) != 0)
            continue;
          link[n] = '\0';
          ino = g_ascii_strtoull (link + 8, NULL, 10);
          if (g_hash_table_remove (wanted, &ino))
            {
              ProcEntry *e = g_new0 (ProcEntry, 1);
              guint64 *key = g_new (guint64, 1);
              if (!name)
                name = proc_name (pid);
              *key = ino;
              e->name = g_strdup (name);
              e->gen = gen;
              g_hash_table_replace (c->procs, key, e);
              left--;
            }
        }
      closedir (fds);
      g_free (fdpath);
      g_free (name);
    }
  g_dir_close (proc);
}

static const gchar *
user_name (NvConn *c, guint32 uid)
{
  gchar *n = g_hash_table_lookup (c->users, GUINT_TO_POINTER (uid));
  if (!n)
    {
      struct passwd *pw = getpwuid (uid);
      n = pw ? g_strdup (pw->pw_name) : g_strdup_printf ("uid %u", uid);
      g_hash_table_insert (c->users, GUINT_TO_POINTER (uid), n);
    }
  return n;
}

/* fill s->app for every socket: programs for our own sockets, the account
 * name for everyone else's */
static void
resolve_apps (NvConn *c, GArray *socks, gint gen, gdouble now)
{
  GHashTable *wanted = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free, NULL);
  guint32 me = getuid ();
  GHashTableIter it;
  gpointer v;

  for (guint i = 0; i < socks->len; i++)
    {
      Sock *s = &g_array_index (socks, Sock, i);
      ProcEntry *e;
      if (s->inode == 0 || s->uid != me)
        continue;
      e = g_hash_table_lookup (c->procs, &s->inode);
      if (e)
        e->gen = gen;
      else
        {
          guint64 *key = g_new (guint64, 1);
          *key = s->inode;
          g_hash_table_add (wanted, key);
        }
    }
  /* new sockets: walk /proc, at most once a second */
  if (g_hash_table_size (wanted) > 0 && now - c->proc_scan_at >= 1.0)
    {
      GList *missing;
      c->proc_scan_at = now;
      scan_procs (c, wanted, gen);
      /* not found (the process already went, or it's in another
       * namespace): remember, so we don't search again */
      missing = g_hash_table_get_keys (wanted);
      for (GList *l = missing; l; l = l->next)
        {
          ProcEntry *e = g_new0 (ProcEntry, 1);
          guint64 *key = g_new (guint64, 1);
          *key = *(guint64 *) l->data;
          e->gen = gen;
          g_hash_table_replace (c->procs, key, e);
        }
      g_list_free (missing);
    }
  g_hash_table_unref (wanted);

  /* forget sockets gone for more than a sample */
  g_hash_table_iter_init (&it, c->procs);
  while (g_hash_table_iter_next (&it, NULL, &v))
    if (((ProcEntry *) v)->gen < gen - 1)
      g_hash_table_iter_remove (&it);

  for (guint i = 0; i < socks->len; i++)
    {
      Sock *s = &g_array_index (socks, Sock, i);
      if (s->uid != me)
        s->app = user_name (c, s->uid);
      else
        {
          ProcEntry *e = s->inode ? g_hash_table_lookup (c->procs, &s->inode) : NULL;
          s->app = e ? e->name : NULL;
        }
    }
}

typedef struct { const gchar *name; gdouble w; } AppW;

static gint
by_app_weight (gconstpointer a, gconstpointer b)
{
  const AppW *x = a, *y = b;
  return x->w < y->w ? 1 : x->w > y->w ? -1 : g_strcmp0 (x->name, y->name);
}

/* "firefox, slack +2", busiest first */
static gchar *
apps_text (GHashTable *apps)
{
  GArray *arr = g_array_new (FALSE, FALSE, sizeof (AppW));
  GHashTableIter it;
  gpointer k, v;
  GString *s = g_string_new (NULL);

  g_hash_table_iter_init (&it, apps);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      AppW a = { k, *(gdouble *) v };
      g_array_append_val (arr, a);
    }
  g_array_sort (arr, by_app_weight);
  for (guint i = 0; i < MIN (2, arr->len); i++)
    g_string_append_printf (s, "%s%s", i ? ", " : "", g_array_index (arr, AppW, i).name);
  if (arr->len > 2)
    g_string_append_printf (s, " +%u", arr->len - 2);
  g_array_unref (arr);
  return g_string_free (s, s->len == 0);
}

void
nv_conn_sample (NvConn *c, NvGeoIP *db, const gchar *const *devices,
                const gchar *vpn_device, gdouble now, gdouble dt)
{
  static gint gen;
  GError *err = NULL;
  GArray *socks = g_array_new (FALSE, TRUE, sizeof (Sock));
  GHashTable *ifb, *tcp_if, *udp_if, *acc;
  DumpCtx d = { c, local_addrs (), devices, vpn_device, FALSE, socks };
  gboolean ok;
  GHashTableIter it;
  gpointer k, v;

  g_array_set_clear_func (socks, sock_clear);
  gen++;
  ok = dump (&d, AF_INET, IPPROTO_TCP,
             (1 << ST_ESTABLISHED) | (1 << ST_SYN_SENT) | (1 << ST_FIN_WAIT1)
             | (1 << ST_FIN_WAIT2) | (1 << ST_CLOSE_WAIT) | (1 << ST_LAST_ACK), &err);
  if (ok)
    ok = dump (&d, AF_INET6, IPPROTO_TCP,
               (1 << ST_ESTABLISHED) | (1 << ST_SYN_SENT) | (1 << ST_FIN_WAIT1)
               | (1 << ST_FIN_WAIT2) | (1 << ST_CLOSE_WAIT) | (1 << ST_LAST_ACK), &err);
  if (ok)
    {
      dump (&d, AF_INET, IPPROTO_UDP, 1 << ST_ESTABLISHED, NULL);
      dump (&d, AF_INET6, IPPROTO_UDP, 1 << ST_ESTABLISHED, NULL);
    }
  g_hash_table_unref (d.locals);
  c->ok = ok;
  g_free (c->error);
  c->error = err ? g_strdup (err->message) : NULL;
  g_clear_error (&err);

  /* TCP: exact deltas */
  tcp_if = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, g_free);
  udp_if = g_hash_table_new (g_str_hash, g_str_equal);
  for (guint i = 0; i < socks->len; i++)
    {
      Sock *s = &g_array_index (socks, Sock, i);
      SockState *st;
      if (s->udp)
        {
          gint n = GPOINTER_TO_INT (g_hash_table_lookup (udp_if, s->ifname));
          g_hash_table_insert (udp_if, s->ifname, GINT_TO_POINTER (n + 1));
          continue;
        }
      st = g_hash_table_lookup (c->socks, &s->cookie);
      if (!st)
        {
          guint64 *key = g_new (guint64, 1);
          *key = s->cookie;
          st = g_new0 (SockState, 1);
          st->bytes = c->primed ? 0 : s->bytes;   /* new socket: count it all */
          g_hash_table_insert (c->socks, key, st);
        }
      s->delta = s->bytes >= st->bytes ? (gdouble) (s->bytes - st->bytes) : 0;
      st->bytes = s->bytes;
      st->gen = gen;
      {
        gdouble *sum = g_hash_table_lookup (tcp_if, s->ifname);
        if (!sum)
          {
            sum = g_new0 (gdouble, 1);
            g_hash_table_insert (tcp_if, s->ifname, sum);
          }
        *sum += s->delta;
      }
    }
  /* forget closed sockets */
  g_hash_table_iter_init (&it, c->socks);
  while (g_hash_table_iter_next (&it, &k, &v))
    if (((SockState *) v)->gen != gen)
      g_hash_table_iter_remove (&it);

  /* UDP: share what TCP doesn't explain */
  ifb = read_ifbytes ();
  for (guint i = 0; i < socks->len; i++)
    {
      Sock *s = &g_array_index (socks, Sock, i);
      guint64 *now_b, *last_b;
      gdouble resid;
      gdouble *tcp;
      if (!s->udp)
        continue;
      now_b = g_hash_table_lookup (ifb, s->ifname);
      last_b = g_hash_table_lookup (c->ifbytes, s->ifname);
      if (!now_b || !last_b || *now_b < *last_b)
        continue;
      tcp = g_hash_table_lookup (tcp_if, s->ifname);
      resid = (gdouble) (*now_b - *last_b) - (tcp ? *tcp : 0);
      if (resid > 0)
        s->delta = resid / GPOINTER_TO_INT (g_hash_table_lookup (udp_if, s->ifname));
    }
  g_hash_table_unref (c->ifbytes);
  c->ifbytes = ifb;
  g_hash_table_destroy (tcp_if);
  g_hash_table_destroy (udp_if);

  /* group by place (half-degree cells) */
  resolve_apps (c, socks, gen, now);
  acc = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, spot_acc_free);
  c->n_sockets = socks->len;
  c->n_unlocated = 0;
  for (guint i = 0; i < socks->len; i++)
    {
      Sock *s = &g_array_index (socks, Sock, i);
      GeoCache *g = locate (c, db, s);
      gchar *key;
      SpotAcc *a;
      if (!g->ok)
        {
          c->n_unlocated++;
          continue;
        }
      key = g_strdup_printf ("%.1f,%.1f", round (g->lat * 2) / 2, round (g->lon * 2) / 2);
      a = g_hash_table_lookup (acc, key);
      if (!a)
        {
          a = g_new0 (SpotAcc, 1);
          a->geo = g;
          a->top = -1;
          g_hash_table_insert (acc, key, a);
        }
      else
        g_free (key);
      a->bytes += s->delta;
      a->sockets++;
      if (vpn_device && s->ifname && g_str_equal (s->ifname, vpn_device))
        a->vpn = TRUE;
      if (s->delta > a->top)
        {
          a->top = s->delta;
          a->top_ip = s->remote;
        }
      if (s->app)
        {
          gdouble *w;
          if (!a->apps)
            a->apps = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, g_free);
          w = g_hash_table_lookup (a->apps, s->app);
          if (!w)
            {
              w = g_new0 (gdouble, 1);
              g_hash_table_insert (a->apps, (gpointer) s->app, w);
            }
          *w += s->delta + 1;
        }
    }

  /* fold into the persistent spots */
  g_hash_table_iter_init (&it, acc);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      SpotAcc *a = v;
      NvConnPoint *p = g_hash_table_lookup (c->spots, k);
      gdouble inst = dt > 0 ? a->bytes / dt : 0;
      if (!p)
        {
          if (g_hash_table_size (c->spots) >= MAX_SPOTS)
            continue;
          p = g_new0 (NvConnPoint, 1);
          p->lat = a->geo->lat;
          p->lon = a->geo->lon;
          p->place = g_strdup (a->geo->place);
          p->seen = c->primed ? now : now - 10;   /* no fade-in at start-up */
          p->burst = c->primed ? now : -100;
          p->active = c->primed || inst > 0 ? now : now - IDLE_FADE * 0.6;
          /* a place appearing is labelled, except everything at start-up */
          p->label_at = c->primed ? now : -1000;
          g_hash_table_insert (c->spots, g_strdup (k), p);
        }
      else if (c->primed && a->bytes > 0 && now - p->active >= NV_CONN_QUIET_S)
        p->label_at = now;   /* quiet for a while, now busy again: new to the eye */
      if (c->primed && inst > MAX (4096, p->rate * 2.5))
        p->burst = now;
      p->rate = p->rate * 0.6 + inst * 0.4;
      if (a->bytes > 0)
        p->active = now;
      p->sockets = a->sockets;
      p->via_vpn = a->vpn;
      p->gone = 0;
      if (a->top_ip && g_strcmp0 (p->ip, a->top_ip) != 0)
        {
          g_free (p->ip);
          p->ip = g_strdup (a->top_ip);
        }
      if (a->apps)
        {
          g_free (p->apps);
          p->apps = apps_text (a->apps);
        }
    }
  /* spots without sockets fade out and are dropped */
  g_hash_table_iter_init (&it, c->spots);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      NvConnPoint *p = v;
      if (g_hash_table_contains (acc, k))
        continue;
      p->sockets = 0;
      p->rate *= 0.5;
      if (p->gone == 0)
        p->gone = now;
      else if (now - p->gone > SPOT_LINGER)
        g_hash_table_iter_remove (&it);
    }
  g_hash_table_unref (acc);
  g_array_unref (socks);

  g_ptr_array_set_size (c->points, 0);
  g_hash_table_iter_init (&it, c->spots);
  while (g_hash_table_iter_next (&it, NULL, &v))
    g_ptr_array_add (c->points, v);
  g_ptr_array_sort (c->points, by_rate);
  c->primed = TRUE;
}

gdouble
nv_conn_point_alpha (const NvConnPoint *p, gdouble now)
{
  gdouble a = CLAMP ((now - p->seen) / 0.6, 0, 1);              /* fade in */
  if (p->gone > 0)
    a *= CLAMP (1 - (now - p->gone) / SPOT_LINGER, 0, 1);       /* closed */
  /* idle connections dim to a faint dot, but stay visible */
  a *= 0.35 + 0.65 * CLAMP (1 - (now - p->active) / IDLE_FADE, 0, 1);
  return a;
}
