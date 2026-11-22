/*
 * xfce4-net-visual — cairo rendering of the globe, chart and HUD.
 */
#include "nv-render.h"

#include <math.h>
#include <string.h>
#include <pango/pangocairo.h>

#include "nv-earth-data.h"

#define DEG (G_PI / 180.0)

static const GdkRGBA COL_BAD  = { 1.00, 0.37, 0.37, 1.0 };
static const GdkRGBA COL_WARN = { 1.00, 0.75, 0.30, 1.0 };

/* ------------------------------------------------------------------ */
/* helpers                                                             */

static void
set_rgba (cairo_t *cr, const GdkRGBA *c, gdouble alpha)
{
  cairo_set_source_rgba (cr, c->red, c->green, c->blue, c->alpha * alpha);
}

typedef enum { AL_LEFT, AL_CENTER, AL_RIGHT } Align;

static PangoLayout *
make_layout (cairo_t *cr, const NvRender *r, const gchar *text, gdouble px, gboolean bold)
{
  PangoLayout *l = pango_cairo_create_layout (cr);
  PangoFontDescription *fd = pango_font_description_new ();
  PangoAttrList *attrs = pango_attr_list_new ();

  pango_font_description_set_family (fd, r->cfg->font);
  pango_font_description_set_weight (fd, bold ? PANGO_WEIGHT_NORMAL : PANGO_WEIGHT_LIGHT);
  pango_font_description_set_absolute_size (fd, MAX (px, 1.0) * PANGO_SCALE);
  pango_layout_set_font_description (l, fd);
  pango_attr_list_insert (attrs, pango_attr_letter_spacing_new ((gint) (px * 0.06 * PANGO_SCALE)));
  pango_layout_set_attributes (l, attrs);
  pango_layout_set_text (l, text, -1);
  pango_font_description_free (fd);
  pango_attr_list_unref (attrs);
  return l;
}

static gdouble
text_width (cairo_t *cr, const NvRender *r, const gchar *text, gdouble px, gboolean bold)
{
  PangoLayout *l = make_layout (cr, r, text, px, bold);
  PangoRectangle ink, log;
  pango_layout_get_pixel_extents (l, &ink, &log);
  g_object_unref (l);
  return log.width;
}

/* draws text with its top-left (or top-right / top-centre) at x,y;
 * y is the top of the cap height, which looks better in a HUD than
 * the layout's line box. Returns the width. */
static gdouble
draw_text (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, const gchar *text,
           gdouble px, gboolean bold, const GdkRGBA *col, gdouble alpha, Align al)
{
  PangoLayout *l = make_layout (cr, r, text, px, bold);
  PangoRectangle log;
  gdouble baseline, ox;

  pango_layout_get_pixel_extents (l, NULL, &log);
  baseline = pango_layout_get_baseline (l) / (gdouble) PANGO_SCALE;
  ox = al == AL_LEFT ? 0 : al == AL_CENTER ? -log.width / 2.0 : -log.width;
  set_rgba (cr, col, alpha);
  /* cap height ~ 0.72 em */
  cairo_move_to (cr, round (x + ox), round (y - (baseline - px * 0.72)));
  pango_cairo_show_layout (cr, l);
  g_object_unref (l);
  return log.width;
}

static gdouble
nice_ceil (gdouble v)
{
  gdouble e, f;
  if (v <= 0)
    return 1;
  e = pow (10, floor (log10 (v)));
  f = v / e;
  return (f <= 1 ? 1 : f <= 2 ? 2 : f <= 2.5 ? 2.5 : f <= 5 ? 5 : 10) * e;
}

/* ------------------------------------------------------------------ */
/* state                                                               */

NvState
nv_render_state (const NvRender *r)
{
  if (!r->net->link_up)
    return NV_STATE_OFFLINE;
  if (r->cfg->ping_enabled && r->net->ping_done_once && !r->net->ping_ok)
    return NV_STATE_DEGRADED;
  return NV_STATE_ONLINE;
}

const gchar *
nv_state_name (NvState st)
{
  switch (st)
    {
    case NV_STATE_ONLINE:   return "ONLINE";
    case NV_STATE_DEGRADED: return "NO ROUTE";
    default:                return "OFFLINE";
    }
}

static const GdkRGBA *
state_color (const NvRender *r, NvState st)
{
  return st == NV_STATE_ONLINE ? &r->cfg->fg : st == NV_STATE_DEGRADED ? &COL_WARN : &COL_BAD;
}

static gchar *
ping_text (const NvRender *r)
{
  if (!r->cfg->ping_enabled)
    return g_strdup ("off");
  if (r->net->ping_ok && r->net->ping_ms >= 0)
    return g_strdup_printf (r->net->ping_ms < 10 ? "%.1fms" : "%.0fms", r->net->ping_ms);
  return g_strdup (r->net->ping_done_once ? "---" : "…");
}

static void
total_rates (const NvRender *r, gdouble *rx, gdouble *tx)
{
  *rx = *tx = 0;
  for (guint i = 0; i < r->net->series->len; i++)
    {
      NvSeries *s = g_ptr_array_index (r->net->series, i);
      *rx += s->rx_rate;
      *tx += s->tx_rate;
    }
}

static gchar *
vpn_label (const NvRender *r)
{
  const gchar *name = r->cfg->vpn_name && *r->cfg->vpn_name ? r->cfg->vpn_name : "VPN";
  return g_utf8_strup (name, -1);
}

gchar *
nv_render_vpn_text (const NvRender *r)
{
  const NvNet *n = r->net;
  gchar *name, *t;

  if (!nv_config_vpn_ready (r->cfg))
    return NULL;
  name = vpn_label (r);
  if (n->vpn_busy)
    t = g_strdup_printf ("%s %s", name, n->vpn_busy_on ? "CONNECTING…" : "DISCONNECTING…");
  else
    t = g_strdup_printf ("%s %s", name, n->vpn_up ? "ON" : "OFF");
  g_free (name);
  return t;
}

static const GdkRGBA *
vpn_color (const NvRender *r)
{
  const NvNet *n = r->net;
  if (n->vpn_error && !n->vpn_busy)
    return &COL_WARN;
  return n->vpn_up ? &r->cfg->accent : &r->cfg->fg;
}

/* ------------------------------------------------------------------ */
/* globe                                                               */

typedef struct { gdouble x, y, z; } V3;

typedef struct {
  gdouble cl0, sl0;   /* centre longitude */
  gdouble ct, st;     /* tilt */
  gdouble cx, cy;
  gdouble r;          /* projection radius (grows with zoom) */
  gdouble s;          /* visual size: the unzoomed radius, for widths and markers */
} Proj;

gdouble
nv_render_center_lon (const NvRender *r)
{
  gdouble base = r->net->have_home ? r->net->home_lon : 0.0;
  if (r->cam)
    {
      nv_globe_cam_update (r->cam, r->cfg, r->net, r->time);
      return nv_globe_cam_lon (r->cam);
    }
  return fmod (base + r->time * r->cfg->rotation_speed, 360.0);
}

static void
proj_init (Proj *p, const NvRender *r, gdouble cx, gdouble cy, gdouble radius)
{
  gdouble lon0 = nv_render_center_lon (r) * DEG;
  gdouble t = (r->cam ? nv_globe_cam_tilt (r->cam) : r->cfg->tilt) * DEG;
  p->cl0 = cos (lon0);
  p->sl0 = sin (lon0);
  p->ct = cos (t);
  p->st = sin (t);
  p->cx = cx;
  p->cy = cy;
  p->s = radius;
  p->r = radius * (r->cam ? nv_globe_cam_zoom (r->cam) : 1.0);
}

static V3
ll_vec (gdouble lat_deg, gdouble lon_deg)
{
  gdouble la = lat_deg * DEG, lo = lon_deg * DEG;
  V3 v = { cos (la) * cos (lo), cos (la) * sin (lo), sin (la) };
  return v;
}

/* world vector -> screen (x,y) and view depth z (>0 faces the viewer) */
static V3
project (const Proj *p, V3 v)
{
  gdouble depth = v.x * p->cl0 + v.y * p->sl0;
  gdouble sx = -v.x * p->sl0 + v.y * p->cl0;
  gdouble up = v.z;
  V3 o;
  o.x = p->cx + p->r * sx;
  o.y = p->cy - p->r * (p->ct * up - p->st * depth);
  o.z = p->st * up + p->ct * depth;
  return o;
}

/* polyline along lat/lon samples; draws only the front (z>=0) or back part */
static void
path_polyline (cairo_t *cr, const Proj *p, const V3 *pts, gint n, gboolean front)
{
  gboolean pen = FALSE;
  for (gint i = 0; i < n; i++)
    {
      V3 s = project (p, pts[i]);
      gboolean vis = front ? s.z >= 0 : s.z < 0;
      if (vis)
        {
          if (pen)
            cairo_line_to (cr, s.x, s.y);
          else
            cairo_move_to (cr, s.x, s.y);
          pen = TRUE;
        }
      else
        pen = FALSE;
    }
}

/* lat/lon lines every @step degrees, leaving out those on the @skip grid
 * (already drawn by a coarser level); @skip 0 = none */
static void
draw_mesh_step (cairo_t *cr, const Proj *p, gint step, gint skip, gboolean front)
{
  V3 pts[361];
  gint n;
  gint sample = MAX (1, MIN (2, step / 2));

  /* meridians */
  for (gint lon = -180; lon < 180; lon += step)
    {
      if (skip && (lon + 180) % skip == 0)
        continue;
      n = 0;
      for (gint lat = -90; lat <= 90; lat += sample)
        pts[n++] = ll_vec (lat, lon);
      path_polyline (cr, p, pts, n, front);
    }
  /* parallels */
  for (gint lat = -90 + step; lat < 90; lat += step)
    {
      if (skip && (lat + 90) % skip == 0)
        continue;
      n = 0;
      for (gint lon = -180; lon <= 180; lon += sample)
        pts[n++] = ll_vec (lat, lon);
      path_polyline (cr, p, pts, n, front);
    }
}

/* the configured mesh, plus finer lines fading in as the view zooms */
static void
draw_mesh (cairo_t *cr, const NvRender *r, const Proj *p, gboolean front, gdouble alpha)
{
  gint step = r->cfg->mesh_step;
  gdouble lod = log2 (MAX (1.0, p->r / p->s));     /* 0 at 1x, 1 at 2x ... */

  draw_mesh_step (cr, p, step, 0, front);
  set_rgba (cr, &r->cfg->fg, alpha);
  cairo_stroke (cr);
  for (gint level = 1; level <= 2 && step >> level >= 2; level++)
    {
      gdouble f = CLAMP (lod - (level - 1) - 0.25, 0, 1);   /* fades in over a doubling */
      if (f <= 0)
        break;
      draw_mesh_step (cr, p, step >> level, step >> (level - 1), front);
      set_rgba (cr, &r->cfg->fg, alpha * 0.7 * f);
      cairo_stroke (cr);
    }
}

static void
draw_coast (cairo_t *cr, const Proj *p, gboolean front)
{
  static V3 *vecs = NULL;
  if (!vecs)
    {
      vecs = g_new (V3, NV_COAST_N_POINTS);
      for (gint i = 0; i < NV_COAST_N_POINTS; i++)
        vecs[i] = ll_vec (nv_coast_points[i][1] / 100.0, nv_coast_points[i][0] / 100.0);
    }
  for (gint k = 0; k < NV_COAST_N_RINGS; k++)
    {
      guint a = nv_coast_ring_start[k], b = nv_coast_ring_start[k + 1];
      path_polyline (cr, p, vecs + a, b - a, front);
    }
}

static gboolean
is_land (gdouble lat, gdouble lon)
{
  gint row = CLAMP ((gint) floor (90.0 - lat), 0, NV_LAND_H - 1);
  gint col = ((gint) floor (lon + 180.0)) % NV_LAND_W;
  gint idx = row * NV_LAND_W + (col < 0 ? col + NV_LAND_W : col);
  return (nv_land_bits[idx >> 3] >> (idx & 7)) & 1;
}

/* land sample points on a roughly equal-area grid, cached per spacing */
static GArray *
land_points (gdouble spacing)
{
  /* a few spacings live at once while zoom levels crossfade */
  static GArray *caches[4];
  static gdouble spacings[4] = { -1, -1, -1, -1 };
  static guint next;
  GArray *cache;

  for (guint i = 0; i < G_N_ELEMENTS (caches); i++)
    if (caches[i] && fabs (spacings[i] - spacing) < 1e-6)
      return caches[i];
  if (caches[next])
    g_array_unref (caches[next]);
  cache = caches[next] = g_array_new (FALSE, FALSE, sizeof (V3));
  spacings[next] = spacing;
  next = (next + 1) % G_N_ELEMENTS (caches);

  for (gdouble lat = -90 + spacing / 2; lat < 90; lat += spacing)
    {
      gdouble circ = cos (lat * DEG);
      gint n = MAX (1, (gint) floor (360.0 * circ / spacing));
      gdouble dl = 360.0 / n;
      /* offset alternate rows for a hexagonal look like the reference */
      gdouble off = ((gint) floor ((lat + 90) / spacing) % 2) * dl / 2;
      for (gint i = 0; i < n; i++)
        {
          gdouble lon = -180 + off + i * dl;
          if (is_land (lat, lon))
            {
              V3 v = ll_vec (lat, lon);
              g_array_append_val (cache, v);
            }
        }
    }
  return cache;
}

#define N_BUCKETS 8

typedef struct { gfloat x, y, z; } P2;

/* one grid of land dots at @spacing, faded by @alpha */
static void
draw_dot_grid (cairo_t *cr, const NvRender *r, const Proj *p, gdouble spacing,
               gdouble alpha, gdouble zmin)
{
  GArray *pts = land_points (spacing);
  gdouble ds = MAX (0.6, p->r * spacing * DEG * 0.42);
  gboolean far = r->cfg->globe_far_side && zmin <= 0;
  P2 *pr = g_new (P2, pts->len);
  guint n = 0;

  /* project once; when zoomed, skip what's outside the viewport */
  for (guint i = 0; i < pts->len; i++)
    {
      V3 s = project (p, g_array_index (pts, V3, i));
      if (s.z < zmin && !(far && s.z < 0))
        continue;
      pr[n++] = (P2) { s.x, s.y, s.z };
    }

  if (far)
    {
      for (guint i = 0; i < n; i++)
        if (pr[i].z < 0)
          cairo_rectangle (cr, pr[i].x - ds * 0.4, pr[i].y - ds * 0.4, ds * 0.8, ds * 0.8);
      set_rgba (cr, &r->cfg->fg, 0.07 * alpha);
      cairo_fill (cr);
    }

  /* front, bucketed by depth so the limb fades (cheap fake lighting) */
  for (gint b = 0; b < N_BUCKETS; b++)
    {
      gdouble zlo = (gdouble) b / N_BUCKETS, zhi = (gdouble) (b + 1) / N_BUCKETS;
      gdouble zm = (zlo + zhi) / 2;
      gdouble sz = ds * (0.55 + 0.45 * zm);
      gboolean any = FALSE;
      if (zhi < zmin)
        continue;
      for (guint i = 0; i < n; i++)
        if (pr[i].z >= zlo && (pr[i].z < zhi || (b == N_BUCKETS - 1 && pr[i].z <= 1.0)))
          {
            cairo_rectangle (cr, pr[i].x - sz / 2, pr[i].y - sz / 2, sz, sz);
            any = TRUE;
          }
      if (any)
        {
          set_rgba (cr, &r->cfg->fg, (0.18 + 0.82 * pow (zm, 0.8)) * alpha);
          cairo_fill (cr);
        }
    }
  g_free (pr);
}

static void
draw_dots (cairo_t *cr, const NvRender *r, const Proj *p, gdouble view_r)
{
  /* aim for a dot every ~5 px around the circumference (density 3) */
  gdouble circ_px = 2 * G_PI * p->s;
  gdouble density = 0.6 + 0.2 * r->cfg->dot_density;   /* 0.8 .. 1.6 */
  gdouble base = CLAMP (360.0 / (circ_px / 6.0 * density), 2.0, 12.0);
  /* zoom level of detail: a finer grid per doubling, crossfaded by the
   * fractional level so dots never pop; the land data is 1°, so stop
   * there */
  gdouble lod = log2 (MAX (1.0, p->r / p->s));
  gint level = (gint) floor (lod);
  /* crossfade only through the middle of each level, so a view resting
   * at most zooms shows one clean grid */
  gdouble f = CLAMP ((lod - level - 0.35) / 0.3, 0, 1);
  gdouble sp0, sp1;
  /* only what can be seen through the viewport */
  gdouble zmin = view_r < p->r ? sqrt (1 - pow (view_r / p->r, 2)) - 0.02 : -1;

  base = round (base * 2) / 2;   /* quantise so the cache isn't rebuilt on every resize */
  sp0 = MAX (1.0, round (base / (1 << level) * 4) / 4);
  sp1 = MAX (1.0, round (base / (1 << (level + 1)) * 4) / 4);

  f = f * f * (3 - 2 * f);
  if (f < 0.02 || sp1 >= sp0)
    draw_dot_grid (cr, r, p, sp0, 1.0, zmin);
  else if (f > 0.98)
    draw_dot_grid (cr, r, p, sp1, 1.0, zmin);
  else
    {
      /* fade the finer grid in, the coarser one out */
      draw_dot_grid (cr, r, p, sp0, 1.0 - f, zmin);
      draw_dot_grid (cr, r, p, sp1, f, zmin);
    }
}

/* a ring on the surface at v; pulses outward over time */
static void
draw_marker (cairo_t *cr, const NvRender *r, const Proj *p, V3 v, const GdkRGBA *col,
             gdouble phase, gboolean signal)
{
  V3 s = project (p, v);
  V3 tip;
  gdouble lw = MAX (1.0, p->s / 80.0);
  gdouble unit = MAX (1.5, p->s / 22.0);
  gdouble pulse;

  if (s.z < 0.05)
    return;

  /* leader line sticking out of the globe */
  tip = project (p, (V3) { v.x * 1.28, v.y * 1.28, v.z * 1.28 });
  cairo_set_line_width (cr, lw);
  set_rgba (cr, col, 0.85 * s.z + 0.15);
  cairo_move_to (cr, s.x, s.y);
  cairo_line_to (cr, tip.x, tip.y);
  cairo_stroke (cr);

  /* surface dot */
  cairo_arc (cr, s.x, s.y, unit * 0.55, 0, 2 * G_PI);
  set_rgba (cr, col, 1.0);
  cairo_fill (cr);

  /* pulse */
  pulse = fmod (r->time * 0.6 + phase, 1.0);
  cairo_arc (cr, s.x, s.y, unit * (0.6 + 2.6 * pulse), 0, 2 * G_PI);
  set_rgba (cr, col, 0.8 * (1 - pulse));
  cairo_stroke (cr);

  /* ring at the tip */
  cairo_arc (cr, tip.x, tip.y, unit * 0.8, 0, 2 * G_PI);
  set_rgba (cr, col, 0.95);
  cairo_stroke (cr);
  cairo_arc (cr, tip.x, tip.y, unit * 0.3, 0, 2 * G_PI);
  cairo_fill (cr);

  if (signal && p->s > 18)
    {
      /* ")))" broadcast arcs pointing away from the globe centre */
      gdouble ang = atan2 (tip.y - p->cy, tip.x - p->cx);
      for (gint k = 1; k <= 3; k++)
        {
          gdouble rr = unit * (0.9 + 0.55 * k);
          gdouble a = fmod (r->time * 1.5 + phase, 1.0);
          gdouble alpha = 0.25 + 0.6 * fabs (sin ((a - k / 4.0) * G_PI));
          cairo_new_sub_path (cr);
          cairo_arc (cr, tip.x, tip.y, rr, ang - 0.6, ang + 0.6);
          set_rgba (cr, col, alpha);
          cairo_stroke (cr);
        }
    }
}

static V3
slerp (V3 a, V3 b, gdouble omega, gdouble t)
{
  gdouble so = sin (omega);
  gdouble wa, wb;
  if (so < 1e-6)
    return a;
  wa = sin ((1 - t) * omega) / so;
  wb = sin (t * omega) / so;
  return (V3) { wa * a.x + wb * b.x, wa * a.y + wb * b.y, wa * a.z + wb * b.z };
}

#define ARC_N 64

/* great-circle arc lifted off the surface; FALSE when too short */
static gboolean
arc_points (const Proj *p, V3 a, V3 b, gdouble lift_scale, V3 *pts, gboolean *vis)
{
  gdouble omega = acos (CLAMP (a.x * b.x + a.y * b.y + a.z * b.z, -1, 1));
  gdouble lift = (0.08 + 0.35 * omega / G_PI) * lift_scale;

  if (omega < 0.01)
    return FALSE;
  for (gint i = 0; i <= ARC_N; i++)
    {
      gdouble t = (gdouble) i / ARC_N;
      V3 v = slerp (a, b, omega, t);
      gdouble h = 1 + lift * sin (G_PI * t);
      V3 s = project (p, (V3) { v.x * h, v.y * h, v.z * h });
      gdouble dx = (s.x - p->cx) / p->r, dy = (s.y - p->cy) / p->r;
      pts[i] = s;
      /* hidden only when behind the sphere's disc */
      vis[i] = s.z >= 0 || dx * dx + dy * dy > 1.0;
    }
  return TRUE;
}

static void
path_arc (cairo_t *cr, const V3 *pts, const gboolean *vis)
{
  gboolean pen = FALSE;
  for (gint i = 0; i <= ARC_N; i++)
    {
      if (vis[i])
        {
          if (pen)
            cairo_line_to (cr, pts[i].x, pts[i].y);
          else
            cairo_move_to (cr, pts[i].x, pts[i].y);
          pen = TRUE;
        }
      else
        pen = FALSE;
    }
}

static void
glow_dot (cairo_t *cr, gdouble x, gdouble y, gdouble radius, const GdkRGBA *c, gdouble alpha)
{
  cairo_pattern_t *g = cairo_pattern_create_radial (x, y, 0, x, y, radius);
  cairo_pattern_add_color_stop_rgba (g, 0, c->red, c->green, c->blue, alpha);
  cairo_pattern_add_color_stop_rgba (g, 1, c->red, c->green, c->blue, 0);
  cairo_set_source (cr, g);
  cairo_arc (cr, x, y, radius, 0, 2 * G_PI);
  cairo_fill (cr);
  cairo_pattern_destroy (g);
}

/* a packet riding the arc at @t (0..1) */
static void
arc_packet (cairo_t *cr, const V3 *pts, const gboolean *vis, gdouble t, gdouble radius,
            const GdkRGBA *c, gdouble alpha)
{
  gint i = CLAMP ((gint) round (t * ARC_N), 0, ARC_N);
  if (vis[i])
    glow_dot (cr, pts[i].x, pts[i].y, radius, c, alpha);
}

static void
draw_link_arc (cairo_t *cr, const NvRender *r, const Proj *p, V3 a, V3 b)
{
  V3 pts[ARC_N + 1];
  gboolean vis[ARC_N + 1];
  gdouble lw = MAX (1.0, p->s / 70.0);

  if (!arc_points (p, a, b, 1.0, pts, vis))
    return;
  cairo_set_line_width (cr, lw);
  set_rgba (cr, &r->cfg->accent, 0.55);
  {
    gdouble dash[] = { lw * 3, lw * 2.5 };
    cairo_set_dash (cr, dash, 2, -r->time * lw * 12);
  }
  path_arc (cr, pts, vis);
  cairo_stroke (cr);
  cairo_set_dash (cr, NULL, 0, 0);
  /* a packet travelling from home to target */
  arc_packet (cr, pts, vis, fmod (r->time * 0.5, 1.0), lw * 4, &r->cfg->accent, 1.0);
}

/* VPN tunnel: a glowing double rail with pulses running to the server */
static void
draw_tunnel (cairo_t *cr, const NvRender *r, const Proj *p, V3 a, V3 b, const GdkRGBA *col)
{
  V3 pts[ARC_N + 1];
  gboolean vis[ARC_N + 1];
  gdouble lw = MAX (1.0, p->s / 50.0);

  if (!arc_points (p, a, b, 1.25, pts, vis))
    return;
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  if (p->s < 30)
    {
      /* panel-sized globe: a fine bright line with running pulses */
      gdouble dash[] = { 2, 2 };
      cairo_set_line_width (cr, 1.0);
      path_arc (cr, pts, vis);
      set_rgba (cr, col, 0.45);
      cairo_stroke (cr);
      cairo_set_dash (cr, dash, 2, -r->time * 8);
      path_arc (cr, pts, vis);
      set_rgba (cr, col, 1.0);
      cairo_stroke (cr);
      cairo_set_dash (cr, NULL, 0, 0);
      return;
    }
  /* sheath */
  cairo_set_line_width (cr, lw * 6);
  path_arc (cr, pts, vis);
  set_rgba (cr, col, 0.16);
  cairo_stroke (cr);
  cairo_set_line_width (cr, lw * 3);
  path_arc (cr, pts, vis);
  set_rgba (cr, col, 0.8);
  cairo_stroke (cr);
  /* hollow core: the tube */
  cairo_set_line_width (cr, lw * 1.1);
  path_arc (cr, pts, vis);
  set_rgba (cr, &r->cfg->bg, 0.85);
  cairo_stroke (cr);
  /* pulses inside the tube */
  cairo_set_line_width (cr, lw * 1.1);
  {
    gdouble dash[] = { lw * 2, lw * 7 };
    cairo_set_dash (cr, dash, 2, -r->time * lw * 18);
  }
  path_arc (cr, pts, vis);
  set_rgba (cr, col, 1.0);
  cairo_stroke (cr);
  cairo_set_dash (cr, NULL, 0, 0);
}

/* VPN server: a diamond with a slowly turning ring */
static void
draw_vpn_marker (cairo_t *cr, const NvRender *r, const Proj *p, V3 v, const GdkRGBA *col)
{
  V3 s = project (p, v);
  gdouble unit = p->s < 30 ? MAX (1.2, p->s / 14.0) : MAX (1.6, p->s / 20.0);
  gdouble rot = r->time * 0.8;

  if (s.z < 0.05)
    return;
  glow_dot (cr, s.x, s.y, unit * (p->s < 30 ? 1.8 : 2.6), col, 0.35);
  cairo_save (cr);
  cairo_translate (cr, s.x, s.y);
  cairo_set_line_width (cr, MAX (1.0, p->s / 90.0));
  cairo_move_to (cr, 0, -unit);
  cairo_line_to (cr, unit * 0.8, 0);
  cairo_line_to (cr, 0, unit);
  cairo_line_to (cr, -unit * 0.8, 0);
  cairo_close_path (cr);
  set_rgba (cr, col, 1.0);
  cairo_fill (cr);
  for (gint k = 0; k < 3; k++)
    {
      gdouble a0 = rot + k * 2 * G_PI / 3;
      cairo_new_sub_path (cr);
      cairo_arc (cr, 0, 0, unit * 1.7, a0, a0 + 1.4);
    }
  set_rgba (cr, col, 0.85);
  cairo_stroke (cr);
  cairo_restore (cr);
  if (p->s >= 60)
    draw_text (cr, r, s.x + unit * 2.2, s.y - unit * 2.4, "VPN", MAX (8, p->s / 14), TRUE, col, 0.95, AL_LEFT);
}

/* a "new place" label waiting to be drawn over the globe */
typedef struct {
  gdouble        x, y;       /* the dot on screen */
  gdouble        alpha;
  gdouble        born;       /* newest first */
  gchar         *title;
  gchar         *sub;        /* address */
  gchar         *apps;       /* programs, or NULL */
  const GdkRGBA *col;
} Label;

static void
label_clear (gpointer p)
{
  Label *l = p;
  g_free (l->title);
  g_free (l->sub);
  g_free (l->apps);
}

/* 0..1: fade in, hold for the configured time, fade out over a second */
static gdouble
label_alpha (const NvRender *r, gdouble born)
{
  gdouble age = r->time - born;
  gdouble hold = MAX (1, r->cfg->label_seconds);
  if (age < 0 || age > hold + 1.0)
    return 0;
  return CLAMP (age / 0.3, 0, 1) * (age > hold ? 1.0 - (age - hold) : 1.0);
}

static void
labels_add (GArray *labels, gdouble x, gdouble y, gdouble alpha, gdouble born,
            const gchar *title, const gchar *sub, const gchar *apps, const GdkRGBA *col)
{
  Label l = { x, y, alpha, born, g_strdup (title ? title : "?"), g_strdup (sub),
              apps && *apps ? g_strdup_printf ("▸ %s", apps) : NULL, col };
  g_array_append_val (labels, l);
}

static gint
by_newest (gconstpointer a, gconstpointer b)
{
  const Label *x = a, *y = b;
  return x->born < y->born ? 1 : x->born > y->born ? -1 : 0;
}

static gboolean
rects_overlap (const gdouble *a, const gdouble *b)
{
  return a[0] < b[0] + b[2] && b[0] < a[0] + a[2] && a[1] < b[1] + b[3] && b[1] < a[1] + a[3];
}

/* callouts: a leader from the dot to a small plate with place and address;
 * stacked so they don't overlap, flipped left near the right edge */
static void
draw_labels (cairo_t *cr, const NvRender *r, GArray *labels, gdouble cx, gdouble cy, gdouble radius)
{
  const NvConfig *cfg = r->cfg;
  gdouble fs = CLAMP (radius / 12.0, 9, 11);
  gdouble placed[4][4];
  gint n_placed = 0;

  g_array_sort (labels, by_newest);
  for (guint i = 0; i < labels->len && n_placed < 4; i++)
    {
      Label *l = &g_array_index (labels, Label, i);
      gdouble w1 = text_width (cr, r, l->title, fs, TRUE);
      gdouble w2 = l->sub ? text_width (cr, r, l->sub, fs * 0.85, FALSE) : 0;
      gdouble w3 = l->apps ? text_width (cr, r, l->apps, fs * 0.85, TRUE) : 0;
      gint lines = 1 + (l->sub ? 1 : 0) + (l->apps ? 1 : 0);
      gdouble pad = 4, w = MAX (w1, MAX (w2, w3)) + 2 * pad + 3;
      gdouble h = fs * (1.3 + 1.05 * (lines - 1)) + 2 * pad;
      gdouble off = MAX (8, radius / 9);
      gboolean left = l->x + off + w > cx + radius * 1.25;
      gdouble rect[4];
      gboolean ok = FALSE;

      /* above-right of the dot; if taken, step further up / down, staying
       * within the globe's own band so the HUD text around it stays clear */
      for (gint k = 0; k < 9 && !ok; k++)
        {
          gdouble dy = (k % 2 ? 1 : -1) * ((k + 1) / 2) * (h + 3);
          rect[0] = left ? l->x - off - w : l->x + off;
          rect[1] = l->y - off - h + dy;
          rect[2] = w;
          rect[3] = h;
          if (rect[1] < cy - radius * 1.2 || rect[1] + h > cy + radius * 1.2)
            continue;
          ok = TRUE;
          for (gint j = 0; j < n_placed; j++)
            if (rects_overlap (rect, placed[j]))
              ok = FALSE;
        }
      if (!ok)
        continue;
      memcpy (placed[n_placed++], rect, sizeof rect);

      cairo_save (cr);
      /* leader */
      cairo_set_line_width (cr, 1);
      cairo_move_to (cr, l->x, l->y);
      cairo_line_to (cr, left ? rect[0] + w : rect[0], rect[1] + h);
      set_rgba (cr, l->col, 0.8 * l->alpha);
      cairo_stroke (cr);
      /* plate */
      cairo_rectangle (cr, rect[0], rect[1], w, h);
      set_rgba (cr, &cfg->bg, 0.78 * l->alpha);
      cairo_fill_preserve (cr);
      set_rgba (cr, l->col, 0.35 * l->alpha);
      cairo_stroke (cr);
      cairo_rectangle (cr, rect[0], rect[1], 2, h);
      set_rgba (cr, l->col, l->alpha);
      cairo_fill (cr);
      draw_text (cr, r, rect[0] + pad + 3, rect[1] + pad, l->title, fs, TRUE, &cfg->fg, l->alpha, AL_LEFT);
      {
        gdouble ly = rect[1] + pad + fs * 1.3;
        if (l->sub)
          {
            draw_text (cr, r, rect[0] + pad + 3, ly, l->sub, fs * 0.85, FALSE,
                       l->col, 0.85 * l->alpha, AL_LEFT);
            ly += fs * 1.05;
          }
        if (l->apps)
          draw_text (cr, r, rect[0] + pad + 3, ly, l->apps, fs * 0.85, TRUE,
                     &cfg->fg, 0.75 * l->alpha, AL_LEFT);
      }
      cairo_restore (cr);
    }
}

static guint
str_phase (const gchar *s)
{
  return s ? g_str_hash (s) : 0;
}

/* live connections: a dot per place, sized by traffic, with a ring when a
 * burst arrives and arcs from you (or the VPN server) to the busiest */
static void
draw_traffic (cairo_t *cr, const NvRender *r, const Proj *p, gboolean have_home, V3 home,
              gboolean have_tun, V3 tun, GArray *labels)
{
  const NvConfig *cfg = r->cfg;
  const NvConn *c = r->net->conn;
  gboolean small = p->s < 30;
  gdouble unit = small ? 0.75 : MAX (1.0, p->s / 34.0);
  gdouble glow = small ? 1.4 : 2.2;      /* glow growth with traffic */
  gint drawn = 0, arcs = 0, max_arcs = small ? 2 : 8;

  if (!c)
    return;
  for (guint i = 0; i < c->points->len && drawn < cfg->traffic_points; i++)
    {
      const NvConnPoint *pt = g_ptr_array_index (c->points, i);
      gdouble a = nv_conn_point_alpha (pt, r->time);
      gdouble k = CLAMP (log10 (1 + pt->rate / 256.0) / 3.8, 0, 1);   /* ~1.6 MB/s = 1 */
      const GdkRGBA *col = pt->via_vpn ? &cfg->accent : &cfg->fg;
      gdouble ph = (str_phase (pt->place) % 1000) / 1000.0;
      V3 v, s;

      if (a < 0.02)
        continue;
      v = ll_vec (pt->lat, pt->lon);
      s = project (p, v);
      drawn++;
      if (s.z < 0)
        {
          if (cfg->globe_far_side)
            {
              cairo_arc (cr, s.x, s.y, unit * 0.4, 0, 2 * G_PI);
              set_rgba (cr, col, 0.18 * a);
              cairo_fill (cr);
            }
          continue;
        }

      /* flow arc for recently busy places */
      if (cfg->globe_traffic_arcs && arcs < max_arcs && r->time - pt->active < 6
          && (have_home || (pt->via_vpn && have_tun)))
        {
          V3 pts[ARC_N + 1];
          gboolean vis[ARC_N + 1];
          V3 from = pt->via_vpn && have_tun ? tun : home;
          if (arc_points (p, from, v, 0.55, pts, vis))
            {
              gdouble speed = 0.3 + 0.7 * k;
              cairo_set_line_width (cr, small ? 0.5 : MAX (0.6, p->s / 160.0) * (1 + k));
              path_arc (cr, pts, vis);
              set_rgba (cr, col, a * (0.12 + 0.35 * k));
              cairo_stroke (cr);
              arc_packet (cr, pts, vis, fmod (r->time * speed + ph, 1.0),
                          unit * (1.2 + (small ? 0.6 : 1.5) * k), col, a * 0.9);
              if (k > 0.45)
                arc_packet (cr, pts, vis, 1.0 - fmod (r->time * speed * 0.8 + ph + 0.5, 1.0),
                            unit * (1.0 + k), col, a * 0.6);
              arcs++;
            }
        }

      /* a place that just appeared gets a label for a while */
      if (labels && s.z > 0.05)
        {
          gdouble la = label_alpha (r, pt->label_at) * a * CLAMP (s.z * 4, 0, 1);
          if (la > 0.01)
            labels_add (labels, s.x, s.y, la, pt->label_at, pt->place, pt->ip, pt->apps, col);
        }

      /* glow, core, burst ring */
      glow_dot (cr, s.x, s.y, unit * (1.2 + glow * k), col, a * (0.22 + 0.38 * k) * (0.4 + 0.6 * s.z));
      cairo_arc (cr, s.x, s.y, unit * (0.45 + 0.55 * k), 0, 2 * G_PI);
      set_rgba (cr, col, a * (0.6 + 0.4 * s.z));
      cairo_fill (cr);
      {
        gdouble dt = r->time - pt->burst;
        if (dt >= 0 && dt < 1.6)
          {
            gdouble f = dt / 1.6;
            cairo_set_line_width (cr, MAX (0.8, p->s / 110.0));
            cairo_arc (cr, s.x, s.y, unit * (1 + 5 * f) * (0.8 + 0.6 * k), 0, 2 * G_PI);
            set_rgba (cr, col, a * 0.9 * (1 - f));
            cairo_stroke (cr);
          }
      }
    }
}

void
nv_render_globe (cairo_t *cr, const NvRender *r, gdouble cx, gdouble cy, gdouble radius)
{
  const NvConfig *cfg = r->cfg;
  Proj p;
  gdouble lw = MAX (0.6, radius / 120.0);
  gdouble zoomed, view_r;
  GArray *labels = NULL;

  if (radius < 3)
    return;
  proj_init (&p, r, cx, cy, radius);
  cairo_save (cr);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);

  /* zoomed in, the globe is seen through a round viewport the size of the
   * whole globe; its edge fades in over the first part of the zoom */
  zoomed = CLAMP ((p.r / radius - 1.0) / 0.25, 0, 1);
  zoomed = zoomed * zoomed * (3 - 2 * zoomed);        /* smoothstep */
  view_r = radius * (1.14 - 0.12 * zoomed);
  cairo_new_path (cr);
  cairo_arc (cr, cx, cy, view_r, 0, 2 * G_PI);
  cairo_clip (cr);

  /* atmosphere glow */
  {
    gdouble gr = p.r;
    cairo_pattern_t *g = cairo_pattern_create_radial (cx, cy, gr * 0.92, cx, cy, gr * 1.14);
    const GdkRGBA *c = &cfg->accent;
    cairo_pattern_add_color_stop_rgba (g, 0, c->red, c->green, c->blue, 0);
    cairo_pattern_add_color_stop_rgba (g, 0.4, c->red, c->green, c->blue, 0.13);
    cairo_pattern_add_color_stop_rgba (g, 1, c->red, c->green, c->blue, 0);
    cairo_set_source (cr, g);
    cairo_arc (cr, cx, cy, gr * 1.14, 0, 2 * G_PI);
    cairo_fill (cr);
    cairo_pattern_destroy (g);
  }

  cairo_set_line_width (cr, lw);

  /* far side */
  if (cfg->globe_far_side)
    {
      if (cfg->globe_mesh)
        {
          draw_mesh (cr, r, &p, FALSE, 0.06);
        }
      if (cfg->globe_coast)
        {
          draw_coast (cr, &p, FALSE);
          set_rgba (cr, &cfg->fg, 0.08);
          cairo_stroke (cr);
        }
    }

  /* limb */
  cairo_new_path (cr);
  cairo_arc (cr, cx, cy, p.r, 0, 2 * G_PI);
  set_rgba (cr, &cfg->fg, cfg->globe_mesh ? 0.35 : 0.18);
  cairo_stroke (cr);

  if (cfg->globe_mesh)
    {
      draw_mesh (cr, r, &p, TRUE, 0.22);
    }

  if (cfg->globe_dots)
    draw_dots (cr, r, &p, view_r);

  if (cfg->globe_coast)
    {
      cairo_set_line_width (cr, lw * 1.2);
      draw_coast (cr, &p, TRUE);
      set_rgba (cr, &cfg->fg, cfg->globe_dots ? 0.45 : 0.85);
      cairo_stroke (cr);
      cairo_set_line_width (cr, lw);
    }

  {
    const NvNet *n = r->net;
    V3 home = n->have_home ? ll_vec (n->home_lat, n->home_lon) : (V3) { 0, 0, 0 };
    V3 tun = { 0, 0, 0 };
    gdouble tlat, tlon;
    gboolean have_tun = nv_net_vpn_tunnel_end (n, &tlat, &tlon, NULL);
    const GdkRGBA *vcol = &cfg->accent;

    if (have_tun)
      tun = ll_vec (tlat, tlon);
    /* labels only where there's room to read them (the popup) */
    if (cfg->globe_labels && radius >= 45)
      labels = g_array_new (FALSE, FALSE, sizeof (Label));
    if (labels)
      g_array_set_clear_func (labels, label_clear);
    if (cfg->globe_traffic)
      draw_traffic (cr, r, &p, n->have_home, home, have_tun, tun, labels);
    if (labels && have_tun && cfg->globe_tunnel)
      {
        V3 s = project (&p, tun);
        gdouble la = label_alpha (r, n->tunnel_seen_at) * CLAMP (s.z * 4, 0, 1);
        const gchar *tplace = NULL;
        gdouble a, b;
        nv_net_vpn_tunnel_end (n, &a, &b, &tplace);
        if (la > 0.01 && s.z > 0.05)
          {
            gchar *name = vpn_label (r);
            gchar *title = g_strdup_printf ("%s %s · %s", name,
                                            n->have_vpn_endpoint ? "SERVER" : "EXIT",
                                            tplace ? tplace : "?");
            labels_add (labels, s.x, s.y, la, n->tunnel_seen_at, title,
                        n->vpn_endpoint_ip ? n->vpn_endpoint_ip : n->public_ip, NULL, vcol);
            g_free (name);
            g_free (title);
          }
      }
    if (have_tun && cfg->globe_tunnel && n->have_home)
      draw_tunnel (cr, r, &p, home, tun, vcol);
    if (cfg->globe_markers)
      {
        /* with the VPN up the ping travels from the VPN server */
        gboolean from_tun = have_tun && cfg->globe_tunnel;
        if ((n->have_home || from_tun) && n->have_target && cfg->globe_arc)
          draw_link_arc (cr, r, &p, from_tun ? tun : home, ll_vec (n->target_lat, n->target_lon));
        if (n->have_target)
          draw_marker (cr, r, &p, ll_vec (n->target_lat, n->target_lon), &cfg->accent, 0.5, FALSE);
      }
    if (have_tun && cfg->globe_tunnel)
      draw_vpn_marker (cr, r, &p, tun, vcol);
    if (cfg->globe_markers && n->have_home)
      draw_marker (cr, r, &p, home, &cfg->fg, 0.0, TRUE);
  }

  cairo_restore (cr);

  /* the viewport's rim while zoomed */
  if (zoomed > 0.001)
    {
      cairo_save (cr);
      cairo_set_line_width (cr, MAX (1.0, radius / 90.0));
      cairo_new_path (cr);
      cairo_arc (cr, cx, cy, view_r, 0, 2 * G_PI);
      set_rgba (cr, &cfg->accent, 0.5 * zoomed);
      cairo_stroke (cr);
      /* tick marks, HUD style */
      for (gint k = 0; k < 4; k++)
        {
          gdouble a = k * G_PI / 2 + G_PI / 4;
          cairo_move_to (cr, cx + cos (a) * view_r, cy + sin (a) * view_r);
          cairo_line_to (cr, cx + cos (a) * (view_r + MAX (3, radius / 18)),
                         cy + sin (a) * (view_r + MAX (3, radius / 18)));
        }
      set_rgba (cr, &cfg->fg, 0.7 * zoomed);
      cairo_stroke (cr);
      cairo_restore (cr);
    }

  /* labels go on top, outside the viewport clip so the rim can't cut them */
  if (labels)
    {
      draw_labels (cr, r, labels, cx, cy, radius);
      g_array_unref (labels);
    }
}

/* ------------------------------------------------------------------ */
/* chart                                                               */

static gdouble
series_max (const NvRender *r, gboolean upload)
{
  gdouble m = 0;
  for (guint k = 0; k < r->net->series->len; k++)
    {
      NvSeries *s = g_ptr_array_index (r->net->series, k);
      for (gint i = 0; i < s->count; i++)
        m = MAX (m, nv_series_get (s, i, upload));
    }
  return m;
}

static gdouble
scale_value (const NvRender *r, gdouble v, gdouble max)
{
  if (max <= 0)
    return 0;
  if (r->cfg->chart_log)
    return log10 (1 + v) / log10 (1 + max);
  return CLAMP (v / max, 0, 1);
}

/* one half of the chart: @dir = -1 grows upward from @base, +1 downward */
static void
draw_half (cairo_t *cr, const NvRender *r, gdouble x, gdouble base, gdouble w, gdouble h,
           gint dir, gboolean upload, gdouble max, gdouble lw)
{
  gint hist = r->cfg->history;
  gdouble dx = w / MAX (1, hist - 1);

  for (guint k = 0; k < r->net->series->len; k++)
    {
      NvSeries *s = g_ptr_array_index (r->net->series, k);
      gint n = s->count;
      gdouble x0;

      if (n < 2)
        continue;
      x0 = x + w - (n - 1) * dx;

      cairo_new_path (cr);
      for (gint i = 0; i < n; i++)
        {
          gdouble v = scale_value (r, nv_series_get (s, i, upload), max);
          gdouble px = x0 + i * dx;
          gdouble py = base + dir * v * h;
          if (i == 0)
            cairo_move_to (cr, px, py);
          else
            cairo_line_to (cr, px, py);
        }

      if (r->cfg->chart_fill)
        {
          cairo_path_t *path = cairo_copy_path (cr);
          cairo_pattern_t *g = cairo_pattern_create_linear (0, base, 0, base + dir * h);
          const GdkRGBA *c = &s->color;
          cairo_line_to (cr, x + w, base);
          cairo_line_to (cr, x0, base);
          cairo_close_path (cr);
          cairo_pattern_add_color_stop_rgba (g, 0, c->red, c->green, c->blue, 0.02);
          cairo_pattern_add_color_stop_rgba (g, 1, c->red, c->green, c->blue, 0.28);
          cairo_set_source (cr, g);
          cairo_fill (cr);
          cairo_pattern_destroy (g);
          cairo_append_path (cr, path);
          cairo_path_destroy (path);
        }

      cairo_set_line_width (cr, lw);
      set_rgba (cr, &s->color, 0.95);
      cairo_stroke (cr);
    }
}

static void
unit_for (gdouble max, const gchar **unit, gdouble *div)
{
  if (max >= 1e9)       { *unit = "GB/s"; *div = 1e9; }
  else if (max >= 1e6)  { *unit = "MB/s"; *div = 1e6; }
  else if (max >= 1e3)  { *unit = "KB/s"; *div = 1e3; }
  else                  { *unit = "B/s";  *div = 1; }
}

static gchar *
fmt_axis (gdouble v, gdouble div)
{
  gdouble x = v / div;
  return g_strdup_printf (x >= 100 ? "%.0f" : x >= 10 ? "%.1f" : "%.2f", x);
}

/* The same chart is drawn in the panel and in the HUD; grid density, label
 * size and spacing scale with the available height so a 40 px panel strip
 * looks like a miniature of the popup. */
void
nv_render_chart (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, gdouble w, gdouble h)
{
  const NvConfig *cfg = r->cfg;
  gboolean up = cfg->show_upload, down = cfg->show_download;
  gboolean both = up && down;
  gdouble lw = CLAMP (h / 125.0, 1.0, 1.6);
  gdouble fs = MIN (CLAMP ((both ? h / 2 : h) * 0.3, 0, 11), w * 0.22);
  gboolean labels = fs >= 6.0;
  gdouble inset = MAX (1.5, fs * 0.36);
  gdouble max_up, max_down, half_h, gap;
  gint cols, rows;

  if (!up && !down)
    return;

  max_up = nice_ceil (MAX (series_max (r, TRUE), 1024));
  max_down = nice_ceil (MAX (series_max (r, FALSE), 1024));

  gap = both ? (labels ? fs * 2 : MAX (2, h * 0.06)) : 0;
  half_h = both ? (h - gap) / 2 : h;
  cols = CLAMP ((gint) round (w / 24), 2, 5);
  rows = CLAMP ((gint) round (half_h / 12), 1, 4);

  cairo_save (cr);
  cairo_rectangle (cr, x, y, w, h);
  cairo_clip (cr);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);

  /* grid */
  cairo_set_line_width (cr, 1);
  set_rgba (cr, &cfg->fg, 0.16);
  for (gint i = 0; i <= cols; i++)
    {
      gdouble gx = MIN (round (x + i * w / cols) + 0.5, x + w - 0.5);
      cairo_move_to (cr, gx, y);
      cairo_line_to (cr, gx, y + h);
    }
  for (gint half = 0; half < (both ? 2 : 1); half++)
    {
      gdouble top = y + half * (half_h + gap);
      for (gint j = 0; j <= rows; j++)
        {
          gdouble gy = MIN (round (top + j * half_h / rows) + 0.5, y + h - 0.5);
          cairo_move_to (cr, x, gy);
          cairo_line_to (cr, x + w, gy);
        }
    }
  cairo_stroke (cr);

  if (up)
    draw_half (cr, r, x, y + half_h, w, half_h * 0.92, -1, TRUE, max_up, lw);
  if (down)
    draw_half (cr, r, x, up ? y + half_h + gap : y, w, half_h * 0.92, +1, FALSE, max_down, lw);

  cairo_restore (cr);

  if (labels)
    {
      const gchar *unit;
      gdouble div;
      gchar *a, *b;
      unit_for (MAX (up ? max_up : 0, down ? max_down : 0), &unit, &div);
      if (up)
        {
          a = fmt_axis (max_up, div);
          draw_text (cr, r, x + w - inset, y + inset, a, fs, TRUE, &cfg->fg, 0.9, AL_RIGHT);
          draw_text (cr, r, x + w - inset, y + half_h + inset, "0.00", fs, TRUE, &cfg->fg, 0.9, AL_RIGHT);
          /* the series name only where it can't collide with the scale */
          if (2 * inset + text_width (cr, r, "UP", fs * 0.9, FALSE) + 4
              + text_width (cr, r, a, fs, TRUE) <= w)
            draw_text (cr, r, x + inset, y + inset, "UP", fs * 0.9, FALSE, &cfg->fg, 0.55, AL_LEFT);
          g_free (a);
        }
      if (down)
        {
          gdouble top = up ? y + half_h + gap : y;
          gdouble bottom = top + half_h - fs * 0.72 - inset;
          b = fmt_axis (max_down, div);
          if (!up)
            draw_text (cr, r, x + w - inset, top + inset, "0.00", fs, TRUE, &cfg->fg, 0.9, AL_RIGHT);
          a = g_strdup_printf ("-%s", b);
          draw_text (cr, r, x + w - inset, bottom, a, fs, TRUE, &cfg->fg, 0.9, AL_RIGHT);
          if (2 * inset + text_width (cr, r, "DOWN", fs * 0.9, FALSE) + 4
              + text_width (cr, r, a, fs, TRUE) <= w)
            draw_text (cr, r, x + inset, bottom, "DOWN", fs * 0.9, FALSE, &cfg->fg, 0.55, AL_LEFT);
          g_free (a);
          g_free (b);
        }
    }
}

/* ------------------------------------------------------------------ */
/* backgrounds                                                         */

static void
draw_background (cairo_t *cr, const NvRender *r, gdouble w, gdouble h, gdouble grid)
{
  const NvConfig *cfg = r->cfg;

  if (cfg->show_background)
    {
      set_rgba (cr, &cfg->bg, 1.0);
      cairo_rectangle (cr, 0, 0, w, h);
      cairo_fill (cr);
    }
  if (cfg->show_grid && grid > 0)
    {
      for (gdouble gy = grid / 2; gy < h; gy += grid)
        for (gdouble gx = grid / 2; gx < w; gx += grid)
          cairo_rectangle (cr, floor (gx), floor (gy), 1, 1);
      set_rgba (cr, &cfg->fg, 0.13);
      cairo_fill (cr);
    }
}

static void
draw_brackets (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, gdouble w, gdouble h,
               gdouble len)
{
  cairo_set_line_width (cr, 1);
  set_rgba (cr, &r->cfg->fg, 0.55);
  x += 0.5; y += 0.5; w -= 1; h -= 1;
  cairo_move_to (cr, x, y + len);     cairo_line_to (cr, x, y);         cairo_line_to (cr, x + len, y);
  cairo_move_to (cr, x + w - len, y); cairo_line_to (cr, x + w, y);     cairo_line_to (cr, x + w, y + len);
  cairo_move_to (cr, x + w, y + h - len); cairo_line_to (cr, x + w, y + h); cairo_line_to (cr, x + w - len, y + h);
  cairo_move_to (cr, x + len, y + h); cairo_line_to (cr, x, y + h);     cairo_line_to (cr, x, y + h - len);
  cairo_stroke (cr);
}

/* ------------------------------------------------------------------ */
/* panel strip                                                         */

typedef struct {
  gchar         *text;
  gchar         *alt;     /* compact form for narrow strips, or NULL */
  const GdkRGBA *color;
  gboolean       bold;
  gint           group;   /* lines of one group are merged first */
} Line;

static void
line_free (gpointer p)
{
  Line *l = p;
  g_free (l->text);
  g_free (l->alt);
  g_free (l);
}

static gchar *
compact_rate (const gchar *arrow, gdouble bps)
{
  /* "53.9 KB/s" -> "↑53.9K" */
  gchar *f = nv_format_rate (bps), *sp = strchr (f, ' ');
  gchar *t = sp ? g_strdup_printf ("%s%.*s%c", arrow, (gint) (sp - f), f, sp[1])
                : g_strdup_printf ("%s%s", arrow, f);
  g_free (f);
  return t;
}

/* @split: state and ping on separate lines (vertical strips) */
static GPtrArray *
status_lines (const NvRender *r, gboolean split)
{
  const NvConfig *cfg = r->cfg;
  GPtrArray *lines = g_ptr_array_new_with_free_func (line_free);
  NvState st = nv_render_state (r);

#define ADD(t, a, c, b, grp) G_STMT_START { Line *_l = g_new0 (Line, 1); _l->text = (t); _l->alt = (a); _l->color = (c); _l->bold = (b); _l->group = (grp); g_ptr_array_add (lines, _l); } G_STMT_END
  if (cfg->show_status || cfg->show_ping)
    {
      gchar *ping = cfg->show_ping ? ping_text (r) : NULL;
      if (split && cfg->show_status && ping)
        {
          ADD (g_strdup (nv_state_name (st)), NULL, state_color (r, st), TRUE, 0);
          ADD (ping, NULL, &cfg->fg, TRUE, 0);
          ping = NULL;
        }
      else
        {
          gchar *t = cfg->show_status && ping ? g_strdup_printf ("%s  %s", nv_state_name (st), ping)
                   : cfg->show_status ? g_strdup (nv_state_name (st))
                   : g_strdup (ping);
          ADD (t, NULL, cfg->show_status ? state_color (r, st) : &cfg->fg, TRUE, 0);
        }
      g_free (ping);
    }
  if (cfg->show_local_ip)
    {
      const gchar *ip = r->net->local_ip ? r->net->local_ip : "—";
      ADD (g_strdup_printf ("LAN %s", ip), g_strdup (ip), &cfg->fg, FALSE, 1);
    }
  if (cfg->show_public_ip && r->cfg->geo_enabled)
    {
      const gchar *ip = r->net->public_ip ? r->net->public_ip : "…";
      ADD (g_strdup_printf ("WAN %s", ip), g_strdup (ip), &cfg->fg, FALSE, 1);
    }
  if (cfg->show_rates)
    {
      gdouble rx, tx;
      gchar *a, *b;
      total_rates (r, &rx, &tx);
      a = nv_format_rate (tx);
      b = nv_format_rate (rx);
      if (cfg->show_upload)
        ADD (g_strdup_printf ("↑ %s", a), compact_rate ("↑", tx), &cfg->fg, FALSE, 2);
      if (cfg->show_download)
        ADD (g_strdup_printf ("↓ %s", b), compact_rate ("↓", rx), &cfg->fg, FALSE, 2);
      g_free (a);
      g_free (b);
    }
  if (cfg->show_vpn)
    {
      gchar *v = nv_render_vpn_text (r);
      if (v)
        {
          const NvNet *n = r->net;
          gchar *alt = g_strdup (n->vpn_busy ? "VPN …" : n->vpn_up ? "VPN ON" : "VPN OFF");
          ADD (v, alt, vpn_color (r), r->net->vpn_up, 3);
        }
    }
#undef ADD
  return lines;
}

/* merge lines pairwise until they fit @max_lines */
static void
fit_lines (GPtrArray *lines, gint max_lines)
{
  while ((gint) lines->len > MAX (1, max_lines))
    {
      /* join the last pair from the same group (↑/↓, LAN/WAN), else the
       * last two lines */
      guint i = lines->len - 2;
      for (gint k = lines->len - 2; k >= 0; k--)
        if (((Line *) g_ptr_array_index (lines, k))->group
            == ((Line *) g_ptr_array_index (lines, k + 1))->group)
          {
            i = k;
            break;
          }
      Line *a = g_ptr_array_index (lines, i);
      Line *b = g_ptr_array_index (lines, i + 1);
      gchar *t = g_strdup_printf ("%s  %s", a->text, b->text);
      g_free (a->text);
      a->text = t;
      t = a->alt && b->alt ? g_strdup_printf ("%s %s", a->alt, b->alt) : NULL;
      g_free (a->alt);
      a->alt = t;
      g_ptr_array_remove_index (lines, i + 1);   /* frees b */
    }
}

typedef struct {
  gboolean globe, status, chart;
  gdouble  font;           /* px */
  gint     n_lines;
  gdouble  status_w;       /* horizontal: text block width */
  gdouble  globe_len;      /* globe slot along the panel */
  gdouble  chart_len;      /* along the panel */
} PanelLayout;

#define PANEL_GAP   6.0
#define PANEL_PAD   4.0    /* 2 px at each end */

static gdouble
line_width (cairo_t *cr, const NvRender *r, const Line *l, gdouble px)
{
  /* measure with digits replaced by '8' so the width doesn't jitter */
  gchar *t = g_strdup (l->text);
  gdouble w;
  for (gchar *c = t; *c; c++)
    if (g_ascii_isdigit (*c))
      *c = '8';
  w = text_width (cr, r, t, px, l->bold);
  g_free (t);
  return w;
}

static gdouble
widest_template (cairo_t *cr, const NvRender *r, GPtrArray *lines, gdouble px)
{
  gdouble w = 0;
  for (guint i = 0; i < lines->len; i++)
    w = MAX (w, line_width (cr, r, g_ptr_array_index (lines, i), px));
  return w;
}

/* drop the least useful status line among the first @n_groups of the
 * priority order: rates first (the chart shows them), then the addresses,
 * then the VPN; the state line goes last */
static gboolean
drop_line (GPtrArray *lines, guint n_groups)
{
  static const gint order[] = { 2, 1, 3, 0 };
  if (lines->len <= 1)
    return FALSE;
  for (guint o = 0; o < MIN (n_groups, G_N_ELEMENTS (order)); o++)
    for (gint i = lines->len - 1; i >= 0; i--)
      if (((Line *) g_ptr_array_index (lines, i))->group == order[o])
        {
          g_ptr_array_remove_index (lines, i);
          return TRUE;
        }
  return FALSE;
}

static gdouble
status_extent (const PanelLayout *L, gboolean vertical)
{
  if (!L->status)
    return 0;
  return vertical ? L->n_lines * L->font * 1.35 + 6 : L->status_w + 8;
}

/* length along the panel used by everything but the chart's spare room */
static gdouble
layout_used (const PanelLayout *L, gboolean vertical, gdouble chart)
{
  gdouble len = PANEL_PAD;
  gint parts = 0;
  if (L->globe)  { len += L->globe_len; parts++; }
  if (L->status) { len += status_extent (L, vertical); parts++; }
  if (L->chart)  { len += chart; parts++; }
  return len + MAX (0, parts - 1) * PANEL_GAP;
}

static void
measure_status (cairo_t *cr, const NvRender *r, GPtrArray *lines, gint size,
                gboolean vertical, gdouble max_font, PanelLayout *L)
{
  L->n_lines = lines->len;
  L->status = lines->len > 0;
  if (!L->status)
    return;
  if (!vertical)
    {
      L->font = MIN (max_font, CLAMP ((size - 4) / (L->n_lines * 1.3), 7, 13));
      L->status_w = widest_template (cr, r, lines, L->font);
    }
  else
    {
      /* shrink until the text fits across the panel; lines that still
       * don't fit at the smallest readable size switch to their compact
       * form, and are dropped if even that is too wide */
      gdouble avail = size - 4, min_font = 6.5;
      L->font = max_font;
      while (L->font > min_font && widest_template (cr, r, lines, L->font) > avail)
        {
          for (guint i = 0; L->font <= 8 && i < lines->len; i++)
            {
              Line *l = g_ptr_array_index (lines, i);
              if (l->alt && line_width (cr, r, l, L->font) > avail)
                {
                  g_free (l->text);
                  l->text = l->alt;
                  l->alt = NULL;
                }
            }
          if (widest_template (cr, r, lines, L->font) > avail)
            L->font -= 0.5;
        }
      for (gint i = lines->len - 1; i >= 0 && lines->len > 1; i--)
        {
          if (line_width (cr, r, g_ptr_array_index (lines, i), L->font) > avail + 1)
            g_ptr_array_remove_index (lines, i);
        }
      L->n_lines = lines->len;
      L->status_w = avail;
    }
}

static void
measure_status (cairo_t *cr, const NvRender *r, GPtrArray *lines, gint size,
                gboolean vertical, gdouble max_font, PanelLayout *L);

/* drop lines from @raw (within the first @n_groups priorities) until the
 * strip fits; returns the rebuilt, re-merged line set */
static GPtrArray *
shed_lines (cairo_t *cr, const NvRender *r, GPtrArray *lines, GPtrArray *raw,
            gint size, gboolean vertical, gdouble max_font, gdouble length,
            gdouble chart, guint n_groups, PanelLayout *L)
{
  while (L->status && layout_used (L, vertical, chart) > length && drop_line (raw, n_groups))
    {
      g_ptr_array_unref (lines);
      lines = g_ptr_array_new_with_free_func (line_free);
      for (guint i = 0; i < raw->len; i++)
        {
          Line *s = g_ptr_array_index (raw, i), *d = g_new0 (Line, 1);
          *d = *s;
          d->text = g_strdup (s->text);
          d->alt = g_strdup (s->alt);
          g_ptr_array_add (lines, d);
        }
      if (!vertical)
        fit_lines (lines, MAX (1, (gint) floor ((size - 4) / (8 * 1.3))));
      measure_status (cr, r, lines, size, vertical, max_font, L);
    }
  return lines;
}

/*
 * Lay the strip out for a panel @size thick.  With @length > 0 the item
 * has a fixed length along the panel and everything is fitted into it:
 * the globe scales down first (its full size is the panel thickness),
 * then the text gets smaller, then the rate lines go, then the chart,
 * then the remaining lower-priority lines, and finally the globe itself.
 */
static GPtrArray *
panel_layout (cairo_t *cr, const NvRender *r, gint size, gboolean vertical,
              gdouble length, PanelLayout *L)
{
  const NvConfig *cfg = r->cfg;
  GPtrArray *lines = status_lines (r, vertical);
  gdouble max_font = vertical ? 11 : 13;
  gdouble chart_min, chart_comfort, globe_min;
  GPtrArray *raw;

  memset (L, 0, sizeof *L);
  L->globe = cfg->show_globe;
  L->globe_len = size;
  L->chart = cfg->show_chart && (cfg->show_upload || cfg->show_download);

  if (!vertical)
    fit_lines (lines, MAX (1, (gint) floor ((size - 4) / (8 * 1.3))));
  measure_status (cr, r, lines, size, vertical, max_font, L);

  if (length <= 0)
    {
      L->chart_len = vertical ? MAX (24, size * 0.9) : cfg->chart_width;
      return lines;
    }

  raw = status_lines (r, vertical);
  chart_min = vertical ? MIN (24, MAX (16, size * 0.5)) : 24;
  chart_comfort = vertical ? MAX (chart_min, size * 1.2) : MAX (chart_min, MIN (cfg->chart_width, 80));
  globe_min = MAX (14, size * 0.4);

  /* 1. scale the globe and the chart down together, from full size (the
   *    globe as thick as the panel, a comfortable chart) to their minimum */
  {
    gdouble deficit = layout_used (L, vertical, chart_comfort) - length;
    gdouble give_g = L->globe ? size - globe_min : 0;
    gdouble give_c = L->chart ? chart_comfort - chart_min : 0;
    if (deficit > 0 && give_g + give_c > 0)
      {
        gdouble f = MIN (1.0, deficit / (give_g + give_c));
        L->globe_len = size - f * give_g;
      }
  }

  /* 2. smaller text */
  while (L->status && L->font > 7 && layout_used (L, vertical, chart_min) > length)
    {
      max_font = L->font - 0.5;
      measure_status (cr, r, lines, size, vertical, max_font, L);
    }

  /* 3. drop the rate lines (the chart shows them), then the chart,
   *    then the other status lines */
  lines = shed_lines (cr, r, lines, raw, size, vertical, max_font, length, chart_min, 1, L);
  if (L->chart && layout_used (L, vertical, chart_min) > length)
    L->chart = FALSE;
  lines = shed_lines (cr, r, lines, raw, size, vertical, max_font, length, 0, 4, L);
  g_ptr_array_unref (raw);

  /* 4. last resort: the globe is the point of the plugin, so the text
   *    goes before the globe drops below its minimum */
  if (L->globe && L->status && layout_used (L, vertical, 0) > length
      && L->globe_len - (layout_used (L, vertical, 0) - length) < globe_min)
    L->status = FALSE;
  if (L->globe)
    {
      /* shrink to fit, or without a chart take back any spare room */
      gdouble spare = length - layout_used (L, vertical, L->chart ? chart_min : 0);
      if (spare < 0 || !L->chart)
        L->globe_len = MIN (size, L->globe_len + spare);
      if (L->globe_len < 10)
        L->globe = FALSE;
    }

  L->chart_len = L->chart ? MAX (chart_min, length - layout_used (L, vertical, 0)) : 0;
  return lines;
}

void
nv_render_panel_size (const NvRender *r, gint size, gboolean vertical, gint *width, gint *height)
{
  cairo_surface_t *s = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 1, 1);
  cairo_t *cr = cairo_create (s);
  PanelLayout L;
  GPtrArray *lines = panel_layout (cr, r, size, vertical, 0, &L);
  gint len = MAX ((gint) ceil (layout_used (&L, vertical, L.chart_len)), size);

  *width = vertical ? size : len;
  *height = vertical ? len : size;

  g_ptr_array_unref (lines);
  cairo_destroy (cr);
  cairo_surface_destroy (s);
}

static void
draw_lines (cairo_t *cr, const NvRender *r, GPtrArray *lines, gdouble x, gdouble y,
            gdouble font, gdouble line_h, Align al)
{
  for (guint i = 0; i < lines->len; i++)
    {
      Line *l = g_ptr_array_index (lines, i);
      draw_text (cr, r, x, y + i * line_h, l->text, font, l->bold, l->color,
                 l->bold ? 1.0 : 0.75, al);
    }
}

void
nv_render_panel (cairo_t *cr, const NvRender *r, gint width, gint height, gboolean vertical)
{
  gint size = vertical ? width : height;
  gint length = vertical ? height : width;
  PanelLayout L;
  GPtrArray *lines = panel_layout (cr, r, size, vertical, length, &L);
  gdouble pos = 2;
  gboolean first = TRUE;
  /* the globe keeps its proportions: full size is 80 % of the thickness */
  gdouble globe_r = MIN (L.globe_len, size) / 2.0 * 0.80;

  draw_background (cr, r, width, height, size >= 30 ? 6 : 0);

  if (!vertical)
    {
      if (L.globe)
        {
          nv_render_globe (cr, r, pos + L.globe_len / 2.0, height / 2.0, globe_r);
          pos += L.globe_len;
          first = FALSE;
        }
      if (L.status)
        {
          gdouble line_h = L.font * 1.3;
          gdouble block = L.n_lines * line_h - (line_h - L.font * 0.72);
          gdouble top = (height - block) / 2.0;
          if (!first) pos += PANEL_GAP;
          draw_lines (cr, r, lines, pos + 4, top, L.font, line_h, AL_LEFT);
          pos += status_extent (&L, FALSE);
          first = FALSE;
        }
      if (L.chart)
        {
          /* the chart takes whatever length is left */
          gdouble pad = 2, len;
          if (!first) pos += PANEL_GAP;
          len = width - pos - 2;
          if (len >= 8)
            nv_render_chart (cr, r, pos, pad, len, height - 2 * pad);
        }
    }
  else
    {
      if (L.globe)
        {
          nv_render_globe (cr, r, width / 2.0, pos + L.globe_len / 2.0, globe_r);
          pos += L.globe_len;
          first = FALSE;
        }
      if (L.status)
        {
          gdouble line_h = L.font * 1.35;
          if (!first) pos += PANEL_GAP;
          draw_lines (cr, r, lines, width / 2.0, pos + 3, L.font, line_h, AL_CENTER);
          pos += status_extent (&L, TRUE);
          first = FALSE;
        }
      if (L.chart)
        {
          gdouble len;
          if (!first) pos += PANEL_GAP;
          len = height - pos - 2;
          if (len >= 8)
            nv_render_chart (cr, r, 3, pos, width - 6, len);
        }
    }

  if (r->cfg->show_frame && size >= 20)
    draw_brackets (cr, r, 0, 0, width, height, MIN (6, size / 4.0));

  g_ptr_array_unref (lines);
}

/* ------------------------------------------------------------------ */
/* HUD popup                                                           */

static void
hrule (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, gdouble w, gdouble alpha)
{
  cairo_set_line_width (cr, 1);
  set_rgba (cr, &r->cfg->fg, alpha);
  cairo_move_to (cr, x, round (y) + 0.5);
  cairo_line_to (cr, x + w, round (y) + 0.5);
  cairo_stroke (cr);
}

static void
section_header (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, gdouble w,
                const gchar *title, const gchar *right, const gchar *sub_l, const gchar *sub_r)
{
  const NvConfig *cfg = r->cfg;
  hrule (cr, r, x, y, w, 0.5);
  /* small notch at the left end, HUD style */
  set_rgba (cr, &cfg->fg, 0.8);
  cairo_rectangle (cr, x, y - 1, 12, 3);
  cairo_fill (cr);
  draw_text (cr, r, x, y + 12, title, 15, TRUE, &cfg->fg, 1.0, AL_LEFT);
  if (right)
    draw_text (cr, r, x + w, y + 14, right, 11, FALSE, &cfg->fg, 0.6, AL_RIGHT);
  if (sub_l)
    draw_text (cr, r, x, y + 34, sub_l, 13, FALSE, &cfg->fg, 0.6, AL_LEFT);
  if (sub_r)
    draw_text (cr, r, x + w, y + 35, sub_r, 11, FALSE, &cfg->fg, 0.45, AL_RIGHT);
}

static void
draw_legend (cairo_t *cr, const NvRender *r, gdouble x, gdouble y, gdouble w)
{
  gdouble cx = x;
  for (guint i = 0; i < r->net->series->len; i++)
    {
      NvSeries *s = g_ptr_array_index (r->net->series, i);
      gchar *up = nv_format_rate (s->tx_rate), *down = nv_format_rate (s->rx_rate);
      gchar *t = g_strdup_printf ("%s  ↑%s ↓%s", s->name ? s->name : "ALL", up, down);
      gdouble tw = text_width (cr, r, t, 10, FALSE) + 22;
      if (cx + tw > x + w && cx > x)
        {
          cx = x;
          y += 16;
        }
      set_rgba (cr, &s->color, s->up ? 1.0 : 0.35);
      cairo_rectangle (cr, cx, y + 1, 8, 8);
      cairo_fill (cr);
      draw_text (cr, r, cx + 13, y + 1, t, 10, FALSE, &r->cfg->fg, s->up ? 0.8 : 0.4, AL_LEFT);
      cx += tw;
      g_free (t);
      g_free (up);
      g_free (down);
    }
}

static void render_hud (cairo_t *cr, const NvRender *r, gint width, gint height);

/* The "Show in panel" switches only trim the panel strip: the popup is
 * where the details live, so it always shows every element (the globe,
 * the chart with both directions, status, addresses).  The background,
 * dot grid and frame are styling and still follow the settings. */
void
nv_render_hud (cairo_t *cr, const NvRender *r, gint width, gint height)
{
  NvConfig cfg = *r->cfg;      /* shallow, read-only copy */
  NvRender full = *r;

  cfg.show_globe = cfg.show_chart = TRUE;
  cfg.show_upload = cfg.show_download = TRUE;
  cfg.show_status = cfg.show_ping = cfg.show_rates = TRUE;
  cfg.show_local_ip = cfg.show_public_ip = cfg.show_vpn = TRUE;
  full.cfg = &cfg;
  render_hud (cr, &full, width, height);
}

static void
render_hud (cairo_t *cr, const NvRender *r, gint width, gint height)
{
  const NvConfig *cfg = r->cfg;
  const NvNet *n = r->net;
  gdouble m = 18;            /* side margin */
  gdouble x = m, w = width - 2 * m;
  gdouble y = 0;
  gboolean globe = cfg->show_globe;
  gboolean chart = cfg->show_chart && (cfg->show_upload || cfg->show_download);
  gdouble legend_h = n->series->len > 1 || n->series->len == 1 ? 18 * ((n->series->len + 1) / 2) : 0;
  gdouble chart_h, globe_h, globe_fixed = globe ? 52 : 0;
  NvState st = nv_render_state (r);

  draw_background (cr, r, width, height, 14);

  /* header strip */
  draw_text (cr, r, x, 8, "NET//VISUAL", 10, TRUE, &cfg->fg, 0.85, AL_LEFT);
  if (r->hostname)
    {
      gchar *h = g_ascii_strup (r->hostname, -1);
      draw_text (cr, r, x + w, 8, h, 10, TRUE, &cfg->fg, 0.85, AL_RIGHT);
      g_free (h);
    }
  hrule (cr, r, 0, 24, width, 0.35);
  y = 44;

  /* NETWORK STATUS */
  {
    gchar *ping = ping_text (r);
    gdouble c3 = x + w;
    const gchar *pub = n->public_ip;
    gchar *ext_label = g_strdup_printf ("EXTERNAL %s", pub && strchr (pub, ':') ? "IPv6" : "IPv4");
    gchar *int_label = n->local_iface ? g_strdup_printf ("INTERNAL IPv4 · %s", n->local_iface)
                                      : g_strdup ("INTERNAL IPv4");
    section_header (cr, r, x, y, w, "NETWORK STATUS", NULL, NULL, NULL);
    draw_text (cr, r, x, y + 34, "STATE", 15, FALSE, &cfg->fg, 0.55, AL_LEFT);
    draw_text (cr, r, c3, y + 34, "PING", 15, FALSE, &cfg->fg, 0.55, AL_RIGHT);
    draw_text (cr, r, x, y + 53, nv_state_name (st), 16, TRUE, state_color (r, st), 1.0, AL_LEFT);
    draw_text (cr, r, c3, y + 53, ping, 16, TRUE, &cfg->fg, 1.0, AL_RIGHT);
    draw_text (cr, r, x, y + 82, ext_label, 12, FALSE, &cfg->fg, 0.55, AL_LEFT);
    draw_text (cr, r, c3, y + 81, !cfg->geo_enabled ? "lookup off" : pub ? pub : "…",
               14, TRUE, &cfg->fg, cfg->geo_enabled ? 1.0 : 0.45, AL_RIGHT);
    draw_text (cr, r, x, y + 102, int_label, 12, FALSE, &cfg->fg, 0.55, AL_LEFT);
    draw_text (cr, r, c3, y + 101, n->local_ip ? n->local_ip : "—", 14, TRUE, &cfg->fg, 1.0, AL_RIGHT);
    g_free (ext_label);
    g_free (int_label);
    g_free (ping);
    y += 126;
  }

  if (r->vpn_hit)
    r->vpn_hit[2] = 0;
  if (nv_config_vpn_ready (cfg))
    {
      gchar *name = vpn_label (r);
      gchar *label = g_strdup_printf ("%s · %s", name, n->vpn_device);
      gdouble sw = 52, sh = 20, sx = x + w - sw, sy = y - 8;
      gboolean on = n->vpn_up;
      gboolean can = cfg->vpn_on_cmd && *cfg->vpn_on_cmd && cfg->vpn_off_cmd && *cfg->vpn_off_cmd;
      const GdkRGBA *c = vpn_color (r);
      gdouble knob = sh - 6;
      gdouble kx = on ? sx + sw - knob - 3 : sx + 3;

      draw_text (cr, r, x, y - 2, label, 12, FALSE, &cfg->fg, 0.55, AL_LEFT);
      if (on && n->vpn_ip)
        draw_text (cr, r, x, y + 14, n->vpn_ip, 11, FALSE, &cfg->accent, 0.8, AL_LEFT);

      /* pill */
      cairo_new_sub_path (cr);
      cairo_arc (cr, sx + sh / 2, sy + sh / 2, sh / 2, G_PI / 2, 3 * G_PI / 2);
      cairo_arc (cr, sx + sw - sh / 2, sy + sh / 2, sh / 2, -G_PI / 2, G_PI / 2);
      cairo_close_path (cr);
      if (on)
        {
          set_rgba (cr, &cfg->accent, 0.25);
          cairo_fill_preserve (cr);
        }
      cairo_set_line_width (cr, 1);
      if (n->vpn_busy)
        {
          gdouble dash[] = { 3, 3 };
          cairo_set_dash (cr, dash, 2, -r->time * 12);
        }
      set_rgba (cr, c, can ? 0.9 : 0.35);
      cairo_stroke (cr);
      cairo_set_dash (cr, NULL, 0, 0);

      /* knob + state */
      if (n->vpn_busy)
        kx = sx + 3 + (sw - knob - 6) * (0.5 + 0.5 * sin (r->time * 4));
      cairo_rectangle (cr, kx, sy + 3, knob, knob);
      set_rgba (cr, c, can ? 1.0 : 0.4);
      cairo_fill (cr);
      draw_text (cr, r, on ? sx + 8 : sx + sw - 8, sy + 6, n->vpn_busy ? "…" : on ? "ON" : "OFF",
                 9, TRUE, c, can ? 0.95 : 0.4, on ? AL_LEFT : AL_RIGHT);

      if (n->vpn_error && !n->vpn_busy)
        {
          gchar *e = g_utf8_strlen (n->vpn_error, -1) > 52
                     ? g_strdup_printf ("%.*s…", (gint) (g_utf8_offset_to_pointer (n->vpn_error, 51) - n->vpn_error), n->vpn_error)
                     : g_strdup (n->vpn_error);
          draw_text (cr, r, x, y + 30, e, 10, FALSE, &COL_WARN, 0.9, AL_LEFT);
          g_free (e);
          y += 14;
        }
      if (r->vpn_hit && can)
        {
          r->vpn_hit[0] = sx - 4;
          r->vpn_hit[1] = sy - 4;
          r->vpn_hit[2] = sw + 8;
          r->vpn_hit[3] = sh + 8;
        }
      g_free (name);
      g_free (label);
      y += 38;
    }

  /* distribute the rest */
  {
    gdouble rest = height - y - 12;
    gdouble chart_fixed = chart ? 70 + legend_h : 0;   /* header + legend */
    gdouble flex = MAX (0, rest - chart_fixed - globe_fixed);
    if (globe && chart)
      {
        globe_h = MIN (w * 1.02, flex * 0.58);
        chart_h = flex - globe_h;
      }
    else if (globe)
      {
        globe_h = MIN (w * 1.1, flex);
        chart_h = 0;
      }
    else
      {
        globe_h = 0;
        chart_h = flex;
      }
  }

  if (globe)
    {
      gchar *ll = n->have_home ? g_strdup_printf ("%.4f, %.4f", n->home_lat, n->home_lon)
                               : g_strdup ("LOCATING…");
      gdouble gr;
      gchar *right = NULL;
      const gchar *tplace = NULL;
      gdouble tlat, tlon;
      gboolean tun = nv_net_vpn_tunnel_end (n, &tlat, &tlon, &tplace);

      if (cfg->globe_traffic && n->conn)
        {
          gint live = 0;
          for (guint i = 0; i < n->conn->points->len; i++)
            if (((NvConnPoint *) g_ptr_array_index (n->conn->points, i))->sockets > 0)
              live++;
          right = !n->geoip ? g_strdup ("NO LOCATION DATABASE")
                : g_strdup_printf ("%d LIVE LOCATION%s", live, live == 1 ? "" : "S");
        }
      section_header (cr, r, x, y, w, "WORLD VIEW", right ? right : "GLOBAL NETWORK MAP",
                      n->home_place ? n->home_place : "ENDPOINT LAT/LON", ll);
      g_free (ll);
      g_free (right);
      y += globe_fixed;
      gr = MIN (w, globe_h) / 2.0 * 0.78;
      nv_render_globe (cr, r, x + w / 2.0, y + globe_h / 2.0, gr);

      /* VPN route, top left */
      if (tun && cfg->globe_tunnel)
        {
          gchar *name = vpn_label (r);
          gchar *t = g_strdup_printf ("◆ %s ⇢ %s", name, tplace ? tplace : "?");
          draw_text (cr, r, x, y + 2, t, 10, TRUE, &cfg->accent, 0.95, AL_LEFT);
          if (n->vpn_endpoint_ip)
            draw_text (cr, r, x, y + 16, n->vpn_endpoint_ip, 9, FALSE, &cfg->accent, 0.6, AL_LEFT);
          g_free (name);
          g_free (t);
        }

      /* what the camera is looking at, top right */
      if (r->cam)
        {
          gint idx, cnt;
          const gchar *focus = nv_globe_cam_focus (r->cam, &idx, &cnt);
          if (focus)
            {
              gchar *t = g_strdup_printf ("◎ %s", focus);
              draw_text (cr, r, x + w, y + 2, t, 10, TRUE, &cfg->fg, 0.9, AL_RIGHT);
              if (cnt > 1 || nv_globe_cam_zoom (r->cam) > 1.05)
                {
                  gdouble z = nv_globe_cam_zoom (r->cam);
                  gchar *zs = z > 1.05 ? g_strdup_printf ("×%.1f", z) : g_strdup ("");
                  gchar *c = cnt > 1 ? g_strdup_printf ("AREA %d / %d%s%s", idx + 1, cnt, *zs ? "  ·  " : "", zs)
                                     : g_strdup (zs);
                  g_free (zs);
                  draw_text (cr, r, x + w, y + 16, c, 9, FALSE, &cfg->fg, 0.55, AL_RIGHT);
                  g_free (c);
                }
              g_free (t);
            }
        }

      /* busiest live places, bottom left */
      if (cfg->globe_traffic && n->conn)
        {
          gint shown = 0, total = 0;
          gdouble ly;
          /* busiest on top, the list ending just above the globe's bottom */
          for (guint i = 0; i < n->conn->points->len && total < 3; i++)
            {
              const NvConnPoint *pt = g_ptr_array_index (n->conn->points, i);
              if (pt->sockets == 0 || pt->rate < 1)
                break;
              total++;
            }
          ly = y + globe_h - 22 - (total - 1) * 13;
          for (guint i = 0; i < n->conn->points->len && shown < total; i++)
            {
              const NvConnPoint *pt = g_ptr_array_index (n->conn->points, i);
              gchar *rate, *t, *place;
              rate = nv_format_rate (pt->rate);
              place = g_utf8_strlen (pt->place ? pt->place : "", -1) > 18
                      ? g_strdup_printf ("%.*s…", (gint) (g_utf8_offset_to_pointer (pt->place, 17) - pt->place), pt->place)
                      : g_strdup (pt->place ? pt->place : "?");
              t = g_strdup_printf ("%s  %s", place, rate);
              set_rgba (cr, pt->via_vpn ? &cfg->accent : &cfg->fg, 0.9);
              cairo_arc (cr, x + 3, ly + shown * 13 + 5, 2.5, 0, 2 * G_PI);
              cairo_fill (cr);
              draw_text (cr, r, x + 10, ly + shown * 13, t, 9.5, FALSE, &cfg->fg, 0.75, AL_LEFT);
              g_free (rate);
              g_free (place);
              g_free (t);
              shown++;
            }
        }
      if (n->have_target && n->target_place)
        draw_text (cr, r, x + w, y + globe_h - 22, n->target_place, 10, FALSE, &cfg->accent, 0.8, AL_RIGHT);
      y += globe_h;
    }

  if (chart)
    {
      gdouble rx, tx, mx;
      const gchar *unit;
      gdouble div;
      gchar *right, *out, *in, *tot;

      mx = MAX (series_max (r, TRUE), series_max (r, FALSE));
      unit_for (nice_ceil (MAX (mx, 1024)), &unit, &div);
      total_rates (r, &rx, &tx);
      right = g_strdup_printf ("UP / DOWN, %s", unit);
      {
        gchar *u = g_ascii_strup (right, -1);
        g_free (right);
        right = u;
      }
      out = nv_format_bytes (n->total_tx);
      in = nv_format_bytes (n->total_rx);
      tot = g_strdup_printf ("%s OUT, %s IN", out, in);
      section_header (cr, r, x, y, w, "NETWORK TRAFFIC", right, "TOTAL", tot);
      g_free (right);
      g_free (out);
      g_free (in);
      g_free (tot);
      y += 56;
      nv_render_chart (cr, r, x, y, w, chart_h);
      y += chart_h + 8;
      draw_legend (cr, r, x, y, w);
    }

  if (cfg->show_frame)
    draw_brackets (cr, r, 2, 2, width - 4, height - 4, 10);
}
