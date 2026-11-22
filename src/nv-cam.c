/*
 * xfce4-net-visual — globe camera.
 */
#include "nv-cam.h"

#include <math.h>

#define DEG          (G_PI / 180.0)
#define MAX_AREAS    4
#define AREA_RADIUS  50.0   /* ° from an area's busiest place to join it */
#define ORIGIN_PULL  40.0   /* ° within which your end of the arcs is framed too */
#define TILT_LIMIT   60.0   /* ° the view may tilt toward a place */
#define REGROUP_S    0.5    /* s between area updates */
#define TRANSIT_S    1.5    /* s added to the dwell for the move itself */
#define RELEASE_S    4.0    /* s without traffic before rotating again */
#define BURST_S      3.0    /* s a burst keeps a quieter place interesting */
#define SPRING       3.4    /* rad/s, each of two springs in series: S-curve, ~2.5 s */
#define MAX_SPEED    150.0  /* °/s */
#define ZOOM_SPRING  2.7    /* rad/s, in log(zoom), also two in series */
#define FIT          0.78   /* fitted places stay inside 78 % of the view */
#define MAX_MEMBERS  24

typedef struct { gdouble x, y, z; } V3;

typedef struct {
  V3       sum;          /* weighted vectors */
  V3       seed;         /* busiest place */
  gdouble  weight;
  gint     n;
  gchar   *place;
  gdouble  lat, lon;     /* framed centre */
  V3       pts[MAX_MEMBERS + 1];   /* places to fit (+ your end of the arcs) */
  gint     n_pts;
} Area;

struct _NvGlobeCam {
  gboolean init;
  gdouble  last;
  gdouble  lon, tilt;    /* degrees */
  gdouble  vlon, vtilt;  /* degrees/s */
  gdouble  lzoom, vlzoom;/* log zoom and its rate */
  /* smoothed targets: the first of the two springs, so moves start and end
   * gently (continuous acceleration) instead of with a kick */
  gdouble  flon, vflon, flat, vflat, flz, vflz;

  Area     areas[MAX_AREAS];
  gint     n_areas;
  gint     cur;
  gboolean focusing;
  gdouble  dwell_until;
  gdouble  regroup_at;
  gdouble  quiet_since;  /* 0 = traffic present */
  gdouble  target_lat, target_lon;
  gchar   *label;
};

static V3
ll_vec (gdouble lat, gdouble lon)
{
  gdouble la = lat * DEG, lo = lon * DEG;
  return (V3) { cos (la) * cos (lo), cos (la) * sin (lo), sin (la) };
}

static void
vec_ll (V3 v, gdouble *lat, gdouble *lon)
{
  gdouble n = sqrt (v.x * v.x + v.y * v.y + v.z * v.z);
  if (n < 1e-9)
    {
      *lat = *lon = 0;
      return;
    }
  *lat = asin (CLAMP (v.z / n, -1, 1)) / DEG;
  *lon = atan2 (v.y, v.x) / DEG;
}

static gdouble
angle (V3 a, V3 b)
{
  gdouble na = sqrt (a.x * a.x + a.y * a.y + a.z * a.z);
  gdouble nb = sqrt (b.x * b.x + b.y * b.y + b.z * b.z);
  if (na < 1e-9 || nb < 1e-9)
    return 180;
  return acos (CLAMP ((a.x * b.x + a.y * b.y + a.z * b.z) / (na * nb), -1, 1)) / DEG;
}

/* shortest signed difference b - a in degrees */
static gdouble
wrap (gdouble d)
{
  d = fmod (d + 180.0, 360.0);
  if (d < 0)
    d += 360.0;
  return d - 180.0;
}

static void
areas_clear (NvGlobeCam *cam)
{
  for (gint i = 0; i < cam->n_areas; i++)
    g_free (cam->areas[i].place);
  cam->n_areas = 0;
}

NvGlobeCam *
nv_globe_cam_new (void)
{
  return g_new0 (NvGlobeCam, 1);
}

void
nv_globe_cam_free (NvGlobeCam *cam)
{
  if (!cam)
    return;
  areas_clear (cam);
  g_free (cam->label);
  g_free (cam);
}

static gint
by_weight (gconstpointer a, gconstpointer b)
{
  const Area *x = a, *y = b;
  return x->weight < y->weight ? 1 : x->weight > y->weight ? -1 : 0;
}

/* group the busy places into at most MAX_AREAS areas, busiest first */
static void
regroup (NvGlobeCam *cam, const NvConfig *cfg, const NvNet *net, gdouble t)
{
  gdouble thr = MAX (0.0, cfg->focus_threshold) * 1024.0;
  gboolean have_origin = FALSE;
  V3 origin = { 0, 0, 0 };
  gdouble olat, olon;

  areas_clear (cam);
  if (!net->conn)
    return;

  if (nv_net_vpn_tunnel_end (net, &olat, &olon, NULL))
    have_origin = TRUE;
  else if (net->have_home)
    {
      olat = net->home_lat;
      olon = net->home_lon;
      have_origin = TRUE;
    }
  if (have_origin)
    origin = ll_vec (olat, olon);

  for (guint i = 0; i < net->conn->points->len; i++)
    {
      const NvConnPoint *p = g_ptr_array_index (net->conn->points, i);
      gboolean burst = t - p->burst >= 0 && t - p->burst < BURST_S;
      gdouble w;
      V3 v;
      gint k;

      if (p->sockets == 0)
        continue;
      if (p->rate < thr && !(burst && p->rate >= thr * 0.25))
        continue;
      w = MAX (p->rate, 1.0) + (burst ? thr : 0);
      v = ll_vec (p->lat, p->lon);

      for (k = 0; k < cam->n_areas; k++)
        if (angle (cam->areas[k].seed, v) < AREA_RADIUS)
          break;
      if (k == cam->n_areas)
        {
          if (cam->n_areas == MAX_AREAS)
            continue;
          cam->areas[k] = (Area) { .seed = v, .place = g_strdup (p->place) };
          cam->n_areas++;
        }
      if (cam->areas[k].n_pts < MAX_MEMBERS)
        cam->areas[k].pts[cam->areas[k].n_pts++] = v;
      cam->areas[k].sum.x += v.x * w;
      cam->areas[k].sum.y += v.y * w;
      cam->areas[k].sum.z += v.z * w;
      cam->areas[k].weight += w;
      cam->areas[k].n++;
    }

  for (gint k = 0; k < cam->n_areas; k++)
    {
      Area *a = &cam->areas[k];
      V3 c = a->sum;
      gdouble n = sqrt (c.x * c.x + c.y * c.y + c.z * c.z);
      if (n > 1e-9)
        c = (V3) { c.x / n, c.y / n, c.z / n };
      /* frame your end of the arcs too when it's close by */
      if (have_origin && angle (origin, c) < ORIGIN_PULL)
        {
          c = (V3) { c.x * 0.75 + origin.x * 0.25, c.y * 0.75 + origin.y * 0.25,
                     c.z * 0.75 + origin.z * 0.25 };
          a->pts[a->n_pts++] = origin;   /* keep it in the zoomed view too */
        }
      vec_ll (c, &a->lat, &a->lon);
    }
  qsort (cam->areas, cam->n_areas, sizeof (Area), by_weight);
}

/* critically damped: no overshoot, and it follows a moving target smoothly */
static void
spring_w (gdouble *x, gdouble *v, gdouble diff, gdouble dt, gdouble w, gdouble vmax)
{
  gdouble acc = w * w * diff - 2 * w * *v;
  *v = CLAMP (*v + acc * dt, -vmax, vmax);
  *x += *v * dt;
}

static void
spring (gdouble *x, gdouble *v, gdouble diff, gdouble dt)
{
  spring_w (x, v, diff, dt, SPRING, MAX_SPEED);
}

/* zoom at which everything within @theta degrees of the centre fits */
static gdouble
zoom_for (gdouble theta, gdouble zmax)
{
  gdouble tmin = asin (CLAMP (FIT / zmax, 0, 1)) / DEG;
  theta = MAX (theta, tmin);
  if (theta >= 89)
    return 1.0;
  return CLAMP (FIT / sin (theta * DEG), 1.0, zmax);
}

static gdouble
area_fit (const Area *a, V3 centre, gdouble zmax)
{
  gdouble theta = 0;
  for (gint i = 0; i < a->n_pts; i++)
    theta = MAX (theta, angle (centre, a->pts[i]));
  return zoom_for (theta, zmax);
}

static void
set_label (NvGlobeCam *cam, const Area *a)
{
  g_free (cam->label);
  cam->label = !a ? NULL
             : a->n > 1 ? g_strdup_printf ("%s +%d", a->place ? a->place : "?", a->n - 1)
             : g_strdup (a->place ? a->place : "?");
}

void
nv_globe_cam_update (NvGlobeCam *cam, const NvConfig *cfg, const NvNet *net, gdouble t)
{
  gdouble dt, target_zoom, pan_rate = 1.0;
  gdouble zmax = MAX (1.0, cfg->zoom_max);
  gboolean want = cfg->globe_focus && cfg->globe_traffic;
  gdouble home_lon = net->have_home ? net->home_lon : 0.0;

  if (!cam->init)
    {
      /* start where the plain rotation would be */
      cam->init = TRUE;
      cam->last = t;
      cam->lon = wrap (home_lon + t * cfg->rotation_speed);
      cam->tilt = cfg->tilt;
      cam->vlon = cfg->rotation_speed;
      cam->flon = cam->lon;
      cam->vflon = cam->vlon;
      cam->flat = cam->tilt;
    }
  dt = t - cam->last;
  if (dt <= 0)
    return;
  dt = MIN (dt, 0.25);    /* after a pause, don't fling the globe */
  cam->last = t;

  if (!want)
    {
      areas_clear (cam);
      cam->focusing = FALSE;
    }
  else if (t >= cam->regroup_at)
    {
      regroup (cam, cfg, net, t);
      cam->regroup_at = t + REGROUP_S;
      if (cam->n_areas > 0)
        {
          /* stay on the area we're looking at if it still exists */
          V3 was = ll_vec (cam->target_lat, cam->target_lon);
          gint keep = -1;
          for (gint k = 0; k < cam->n_areas && cam->focusing; k++)
            if (angle (was, ll_vec (cam->areas[k].lat, cam->areas[k].lon)) < AREA_RADIUS / 2)
              {
                keep = k;
                break;
              }
          if (keep < 0)
            {
              cam->cur = 0;
              cam->dwell_until = t + MAX (1, cfg->focus_dwell) + TRANSIT_S;
            }
          else
            cam->cur = keep;
          cam->focusing = TRUE;
          cam->quiet_since = 0;
        }
      else if (cam->focusing)
        {
          if (cam->quiet_since == 0)
            cam->quiet_since = t;
          else if (t - cam->quiet_since > RELEASE_S)
            {
              cam->focusing = FALSE;
              cam->vlon = 0;      /* pick the rotation up gently */
            }
        }
    }

  /* next area when the dwell is over */
  if (cam->focusing && cam->n_areas > 1 && t >= cam->dwell_until)
    {
      cam->cur = (cam->cur + 1) % cam->n_areas;
      cam->dwell_until = t + MAX (1, cfg->focus_dwell) + TRANSIT_S;
    }
  if (cam->focusing && cam->n_areas > 0)
    {
      Area *a = &cam->areas[MIN (cam->cur, cam->n_areas - 1)];
      cam->target_lat = a->lat;
      cam->target_lon = a->lon;
      set_label (cam, a);
    }
  else if (!cam->focusing)
    set_label (cam, NULL);

  /* zoom: fit the area in focus, but stay out while far from it, so a
   * move between areas is one fluid zoom-out, pan, zoom-in */
  target_zoom = 1.0;
  if (cam->focusing && cfg->globe_zoom && cam->n_areas > 0)
    {
      const Area *a = &cam->areas[MIN (cam->cur, cam->n_areas - 1)];
      V3 view_target = ll_vec (CLAMP (cam->target_lat, -TILT_LIMIT, TILT_LIMIT), cam->target_lon);
      gdouble d = angle (ll_vec (cam->tilt, cam->lon), view_target);
      /* while travelling, keep both ends of the trip in view */
      gdouble transit = zoom_for (MIN (d * 1.15, 89.0), zmax);
      target_zoom = MIN (area_fit (a, view_target, zmax), transit);
    }
  spring_w (&cam->flz, &cam->vflz, log (target_zoom) - cam->flz, dt, ZOOM_SPRING, 3.0);
  spring_w (&cam->lzoom, &cam->vlzoom, cam->flz - cam->lzoom, dt, ZOOM_SPRING, 3.0);
  /* still zoomed in further than the trip allows: pan slowly until the
   * zoom-out catches up, so the ground never streaks past */
  if (exp (cam->lzoom) > target_zoom * 1.02)
    pan_rate = CLAMP (target_zoom / exp (cam->lzoom), 0.25, 1.0);

  if (cam->focusing)
    {
      gdouble w = SPRING * pan_rate;
      spring_w (&cam->flon, &cam->vflon, wrap (cam->target_lon - cam->flon), dt, w, MAX_SPEED);
      spring_w (&cam->flat, &cam->vflat, CLAMP (cam->target_lat, -TILT_LIMIT, TILT_LIMIT) - cam->flat,
                dt, w, MAX_SPEED);
      cam->flon = wrap (cam->flon);
      spring_w (&cam->lon, &cam->vlon, wrap (cam->flon - cam->lon), dt, w, MAX_SPEED);
      spring_w (&cam->tilt, &cam->vtilt, cam->flat - cam->tilt, dt, w, MAX_SPEED);
    }
  else
    {
      if (cfg->rotation_speed != 0)
        {
          /* ease back up to the rotation speed */
          cam->vlon += (cfg->rotation_speed - cam->vlon) * MIN (1.0, dt * 1.2);
          cam->lon += cam->vlon * dt;
        }
      else
        {
          spring (&cam->flon, &cam->vflon, wrap (home_lon - cam->flon), dt);
          cam->flon = wrap (cam->flon);
          spring (&cam->lon, &cam->vlon, wrap (cam->flon - cam->lon), dt);
        }
      spring (&cam->flat, &cam->vflat, cfg->tilt - cam->flat, dt);
      spring (&cam->tilt, &cam->vtilt, cam->flat - cam->tilt, dt);
      if (cfg->rotation_speed != 0)
        {
          /* the smoothed target rides along, so focusing starts from the
           * current motion without a jolt */
          cam->flon = cam->lon;
          cam->vflon = cam->vlon;
        }
    }
  cam->lon = wrap (cam->lon);
}

gdouble
nv_globe_cam_lon (const NvGlobeCam *cam)
{
  return cam->lon;
}

gdouble
nv_globe_cam_tilt (const NvGlobeCam *cam)
{
  return cam->tilt;
}

gdouble
nv_globe_cam_zoom (const NvGlobeCam *cam)
{
  return exp (cam->lzoom);
}

const gchar *
nv_globe_cam_focus (const NvGlobeCam *cam, gint *index, gint *count)
{
  if (index)
    *index = cam->cur;
  if (count)
    *count = cam->n_areas;
  return cam->focusing ? cam->label : NULL;
}
