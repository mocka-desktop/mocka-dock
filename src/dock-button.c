/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 The Mocka Desktop Project
 */

/*
 * One dock button (SPEC section 5). Apps with a desktop entry show the
 * entry's icon from the icon theme, which GTK redraws when the theme or the
 * scale factor changes. Apps using the class fallback show the icon and
 * title of their first window (SPEC section 6, step 7).
 */

#include "config.h"

#include "dock-button.h"

#include <math.h>
#include <string.h>

#define WNCK_I_KNOW_THIS_IS_UNSTABLE
#include <libwnck/libwnck.h>

#include "app-menu.h"
#include "window-capture.h"

struct _MockaDockButton
{
  GtkButton parent_instance;

  MockaDockApp *app;
  GtkWidget *image;
  GtkGesture *middle_click;
  gint size;
  GtkPositionType popup_side; /* side of the button that faces the screen */
  MockaIndicatorStyle indicator_style;
  gboolean indicator_per_window;
  gboolean hover_zoom;
  gdouble hover_zoom_scale;
  MockaLaunchAnimation launch_animation;
  gboolean smooth_transitions;

  WnckWindow *icon_window; /* fallback apps: window whose icon is shown */
  GdkRectangle geometry;   /* last icon geometry set, in screen pixels */
  gboolean launching;
  gboolean hovered;
  guint pulse_id;          /* tick callback while the app is starting */
  gint64 pulse_start;      /* frame time the launch animation started, in µs */
  gdouble bounce_offset;   /* normalized jump [0..1] during bounce launch */
  guint anim_tick_id;      /* tick callback for hover-zoom / smooth fades */
  gint64 anim_last_time;   /* previous frame time, in µs */
  gdouble current_scale;   /* rendered icon scale (0.78..1.0) */
  gdouble hover_alpha;     /* smooth hover pill opacity (0..1) */
  gdouble active_alpha;    /* smooth active highlight opacity (0..1) */
};

enum
{
  SIGNAL_LAUNCH,
  SIGNAL_PIN,
  SIGNAL_UNPIN,
  SIGNAL_TOGGLE_THUMBNAILS,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_TYPE (MockaDockButton, mocka_dock_button, GTK_TYPE_BUTTON)

/* Icon size for a square button of this size, leaving room for the frame. */
static gint
icon_size_for (gint size)
{
  return CLAMP (size - 8, 12, 256);
}

static void
update_fallback_icon (MockaDockButton *self)
{
  gint scale = gtk_widget_get_scale_factor (GTK_WIDGET (self));
  gint pixels = icon_size_for (self->size);
  g_autoptr (GdkPixbuf) scaled = NULL;
  cairo_surface_t *surface;
  GdkPixbuf *icon;

  if (self->icon_window == NULL)
    return;

  icon = wnck_window_get_icon (self->icon_window);
  if (icon == NULL)
    return;

  scaled = gdk_pixbuf_scale_simple (icon, pixels * scale, pixels * scale, GDK_INTERP_BILINEAR);
  surface = gdk_cairo_surface_create_from_pixbuf (scaled, scale, NULL);
  gtk_image_set_from_surface (GTK_IMAGE (self->image), surface);
  cairo_surface_destroy (surface);
}

static void
on_icon_changed (WnckWindow *window, gpointer user_data)
{
  update_fallback_icon (MOCKA_DOCK_BUTTON (user_data));
}

static void
set_icon_window (MockaDockButton *self, WnckWindow *window)
{
  if (self->icon_window == window)
    return;

  if (self->icon_window != NULL)
    {
      g_signal_handlers_disconnect_by_data (self->icon_window, self);
      g_object_remove_weak_pointer (G_OBJECT (self->icon_window), (gpointer *)&self->icon_window);
    }

  self->icon_window = window;
  if (window == NULL)
    return;

  /*
   * The window belongs to wnck, which destroys its own when the panel shuts
   * down, before the buttons are disposed. Without this the pointer is left
   * dangling and disposing the button disconnects from freed memory.
   */
  g_object_add_weak_pointer (G_OBJECT (window), (gpointer *)&self->icon_window);
  g_signal_connect (window, "icon-changed", G_CALLBACK (on_icon_changed), self);
  update_fallback_icon (self);
}

/*
 * Tells the window manager where the button is, so minimize and restore
 * animations go to and from it (SPEC section 12). With force unset, nothing
 * is sent when the button has not moved.
 */
static void
update_icon_geometry (MockaDockButton *self, gboolean force)
{
  GtkWidget *widget = GTK_WIDGET (self);
  GtkWidget *toplevel = gtk_widget_get_toplevel (widget);
  GPtrArray *windows = mocka_dock_app_get_windows (self->app);
  GtkAllocation allocation;
  GdkRectangle geometry;
  gint x, y, origin_x, origin_y, scale;
  guint i;

  if (!gtk_widget_get_mapped (widget) || !gtk_widget_translate_coordinates (widget, toplevel, 0, 0, &x, &y))
    return;

  gdk_window_get_origin (gtk_widget_get_window (toplevel), &origin_x, &origin_y);
  gtk_widget_get_allocation (widget, &allocation);
  scale = gtk_widget_get_scale_factor (widget);

  geometry.x = (origin_x + x) * scale;
  geometry.y = (origin_y + y) * scale;
  geometry.width = allocation.width * scale;
  geometry.height = allocation.height * scale;

  if (!force && gdk_rectangle_equal (&geometry, &self->geometry))
    return;
  self->geometry = geometry;

  for (i = 0; i < windows->len; i++)
    wnck_window_set_icon_geometry (g_ptr_array_index (windows, i), geometry.x, geometry.y, geometry.width,
                                   geometry.height);
}

static void
on_size_allocate (GtkWidget *widget, GtkAllocation *allocation, gpointer user_data)
{
  update_icon_geometry (MOCKA_DOCK_BUTTON (widget), FALSE);
}

static gdouble target_scale (MockaDockButton *self);

static void
on_map (GtkWidget *widget, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);

  update_icon_geometry (self, TRUE);
  self->current_scale = target_scale (self);
  gtk_widget_queue_draw (widget);
}

static void
on_windows_changed (MockaDockApp *app, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (user_data);
  GPtrArray *windows = mocka_dock_app_get_windows (app);

  update_icon_geometry (self, TRUE);
  gtk_widget_queue_draw (GTK_WIDGET (self));

  /* Running apps show thumbnails on hover instead of a tooltip. */
  gtk_widget_set_has_tooltip (GTK_WIDGET (self), windows->len == 0);

  if (mocka_dock_app_get_entry (app) != NULL)
    return;

  set_icon_window (self, windows->len > 0 ? g_ptr_array_index (windows, 0) : NULL);
}

/* Sets the length of a side of the square button, in pixels. */
void
mocka_dock_button_set_size (MockaDockButton *self, gint size)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->size == size)
    return;

  self->size = size;
  gtk_widget_set_size_request (GTK_WIDGET (self), size, size);
  gtk_image_set_pixel_size (GTK_IMAGE (self->image), icon_size_for (size));
  update_fallback_icon (self);
  if (self->hover_zoom)
    {
      self->current_scale = target_scale (self);
      gtk_widget_queue_draw (GTK_WIDGET (self));
    }
}

/* The theme's highlight color (SPEC section 12). */
static void
get_highlight_color (GtkWidget *widget, GdkRGBA *color)
{
  GtkStyleContext *context = gtk_widget_get_style_context (widget);

  if (!gtk_style_context_lookup_color (context, "theme_selected_bg_color", color)
      && !gtk_style_context_lookup_color (context, "selected_bg_color", color))
    gdk_rgba_parse (color, "#4a90d9");
}

/* The app has the focused window. */
static gboolean
is_active_app (MockaDockButton *self)
{
  GPtrArray *windows = mocka_dock_app_get_windows (self->app);
  guint i;

  for (i = 0; i < windows->len; i++)
    if (wnck_window_is_active (g_ptr_array_index (windows, i)))
      return TRUE;

  return FALSE;
}

/* Pulse period, in microseconds: about once a second (SPEC section 7). */
#define PULSE_PERIOD 1000000
/* Elastic bounce period, in microseconds, for macOS-style launch bounce. */
#define BOUNCE_PERIOD 750000
/* Default hover magnification factor when hover-zoom is enabled. */
#define DEFAULT_HOVER_ZOOM_SCALE 1.28
/* Exponential smoothing speed (higher = snappier). */
#define ANIM_SPEED 18.0

static gdouble
max_hover_scale (MockaDockButton *self)
{
  gint icon_px = icon_size_for (self->size);

  if (self->size <= 0 || icon_px <= 0)
    return 1.0;

  /* Fill nearly the full button height (leaving 2px margin) without clipping. */
  return CLAMP ((gdouble)(self->size - 2) / (gdouble)icon_px, 1.0, 1.20);
}

static gdouble
target_scale (MockaDockButton *self)
{
  gdouble zoom;
  gdouble max_scale;

  if (!self->hover_zoom)
    return 1.0;

  max_scale = max_hover_scale (self);
  if (self->hovered)
    return max_scale;

  zoom = CLAMP (self->hover_zoom_scale, 1.05, 1.60);
  return max_scale / zoom;
}

static gboolean
on_anim_tick (GtkWidget *widget, GdkFrameClock *clock, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);
  gint64 now = gdk_frame_clock_get_frame_time (clock);
  gdouble dt = self->anim_last_time != 0 ? (gdouble)(now - self->anim_last_time) / 1000000.0 : 0.016;
  gdouble alpha;
  gdouble want_scale = target_scale (self);
  gdouble want_hover = (self->smooth_transitions && self->hovered) ? 1.0 : 0.0;
  gdouble want_active = (self->smooth_transitions && is_active_app (self)) ? 1.0 : 0.0;
  gboolean done = TRUE;

  self->anim_last_time = now;
  dt = CLAMP (dt, 0.001, 0.05);
  alpha = 1.0 - exp (-ANIM_SPEED * dt);

  if (fabs (self->current_scale - want_scale) > 0.002)
    {
      self->current_scale += (want_scale - self->current_scale) * alpha;
      done = FALSE;
    }
  else
    {
      self->current_scale = want_scale;
    }

  if (fabs (self->hover_alpha - want_hover) > 0.004)
    {
      self->hover_alpha += (want_hover - self->hover_alpha) * alpha;
      done = FALSE;
    }
  else
    {
      self->hover_alpha = want_hover;
    }

  if (fabs (self->active_alpha - want_active) > 0.004)
    {
      self->active_alpha += (want_active - self->active_alpha) * alpha;
      done = FALSE;
    }
  else
    {
      self->active_alpha = want_active;
    }

  gtk_widget_queue_draw (widget);

  if (done)
    {
      self->anim_tick_id = 0;
      self->anim_last_time = 0;
      return G_SOURCE_REMOVE;
    }

  return G_SOURCE_CONTINUE;
}

static void
ensure_anim_tick (MockaDockButton *self)
{
  if (self->anim_tick_id == 0)
    {
      self->anim_last_time = 0;
      self->anim_tick_id = gtk_widget_add_tick_callback (GTK_WIDGET (self), on_anim_tick, NULL, NULL);
    }
}

static void
draw_rounded_fill (cairo_t *cr, gdouble x, gdouble y, gdouble w, gdouble h, gdouble radius)
{
  gdouble r = MIN (radius, MIN (w, h) / 2.0);

  cairo_new_sub_path (cr);
  cairo_arc (cr, x + w - r, y + r, r, -G_PI_2, 0.0);
  cairo_arc (cr, x + w - r, y + h - r, r, 0.0, G_PI_2);
  cairo_arc (cr, x + r, y + h - r, r, G_PI_2, G_PI);
  cairo_arc (cr, x + r, y + r, r, G_PI, 3.0 * G_PI_2);
  cairo_close_path (cr);
  cairo_fill (cr);
}

/*
 * Running indicator: bars or dots on the edge of the button nearest the screen
 * edge, which is the side opposite to where popups open (SPEC section 12).
 */
static void
draw_indicators (MockaDockButton *self, cairo_t *cr, const GdkRGBA *color, guint window_count)
{
  gint width = gtk_widget_get_allocated_width (GTK_WIDGET (self));
  gint height = gtk_widget_get_allocated_height (GTK_WIDGET (self));
  guint marks = self->indicator_per_window ? MIN (window_count, 4U) : 1U;
  gboolean horizontal = self->popup_side == GTK_POS_TOP || self->popup_side == GTK_POS_BOTTOM;
  gint span = horizontal ? width : height;
  guint i;

  if (self->indicator_style == MOCKA_INDICATOR_NONE || window_count == 0)
    return;

  gdk_cairo_set_source_rgba (cr, color);

  if (self->indicator_style == MOCKA_INDICATOR_DOTS)
    {
      gdouble radius = MAX (2.0, MIN (width, height) / 18.0);
      gdouble diameter = radius * 2.0;
      gdouble gap = MAX (3.0, radius * 1.5);
      gdouble total = (gdouble)marks * diameter + (gdouble)(marks - 1U) * gap;
      gdouble start = ((gdouble)span - total) / 2.0 + radius;
      gdouble edge_offset = radius + 2.0;

      for (i = 0; i < marks; i++)
        {
          gdouble pos = start + (gdouble)i * (diameter + gap);
          gdouble cx = 0.0;
          gdouble cy = 0.0;

          switch (self->popup_side)
            {
            case GTK_POS_BOTTOM:
              cx = pos;
              cy = edge_offset;
              break;
            case GTK_POS_LEFT:
              cx = (gdouble)width - edge_offset;
              cy = pos;
              break;
            case GTK_POS_RIGHT:
              cx = edge_offset;
              cy = pos;
              break;
            case GTK_POS_TOP:
            default:
              cx = pos;
              cy = (gdouble)height - edge_offset;
              break;
            }

          cairo_arc (cr, cx, cy, radius, 0, 2.0 * G_PI);
          cairo_fill (cr);
        }
      return;
    }

  /* Bar style (single bar or up to four segmented bars). */
  {
    gint thickness = MAX (2, MIN (width, height) / 16);
    gint total_length = span * 3 / 5;
    gint gap = marks > 1 ? 3 : 0;
    gint seg_length = MAX ((total_length - (gint)(marks - 1U) * gap) / (gint)marks, 3);
    gint actual_total = seg_length * (gint)marks + gap * (gint)(marks - 1U);
    gint start = (span - actual_total) / 2;

    for (i = 0; i < marks; i++)
      {
        gint pos = start + (gint)i * (seg_length + gap);

        switch (self->popup_side)
          {
          case GTK_POS_BOTTOM:
            cairo_rectangle (cr, pos, 0, seg_length, thickness);
            break;
          case GTK_POS_LEFT:
            cairo_rectangle (cr, width - thickness, pos, thickness, seg_length);
            break;
          case GTK_POS_RIGHT:
            cairo_rectangle (cr, 0, pos, thickness, seg_length);
            break;
          case GTK_POS_TOP:
          default:
            cairo_rectangle (cr, pos, height - thickness, seg_length, thickness);
            break;
          }
      }

    cairo_fill (cr);
  }
}

/*
 * The focused app's button gets a light fill of the highlight color behind
 * its icon; optional hover-zoom and bounce transform the icon smoothly;
 * running apps get indicator marks on the edge.
 */
static gboolean
mocka_dock_button_draw (GtkWidget *widget, cairo_t *cr)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);
  GdkRGBA color;
  gint width = gtk_widget_get_allocated_width (widget);
  gint height = gtk_widget_get_allocated_height (widget);
  gboolean active = is_active_app (self);
  gdouble active_amount;
  guint n_windows;

  get_highlight_color (widget, &color);

  if (self->smooth_transitions)
    {
      gdouble want_active = active ? 1.0 : 0.0;

      if (fabs (self->active_alpha - want_active) > 0.004)
        ensure_anim_tick (self);
      active_amount = self->active_alpha;
    }
  else
    {
      active_amount = active ? 1.0 : 0.0;
    }

  if (active_amount > 0.004)
    {
      cairo_save (cr);
      cairo_set_source_rgba (cr, color.red, color.green, color.blue, color.alpha * 0.3 * active_amount);
      if (self->smooth_transitions)
        draw_rounded_fill (cr, 2.0, 2.0, MAX ((gdouble)width - 4.0, 0.0), MAX ((gdouble)height - 4.0, 0.0), 6.0);
      else
        cairo_paint (cr);
      cairo_restore (cr);
    }

  if (self->smooth_transitions && self->hover_alpha > 0.004)
    {
      cairo_save (cr);
      cairo_set_source_rgba (cr, color.red, color.green, color.blue, color.alpha * 0.16 * self->hover_alpha);
      draw_rounded_fill (cr, 2.0, 2.0, MAX ((gdouble)width - 4.0, 0.0), MAX ((gdouble)height - 4.0, 0.0), 6.0);
      cairo_restore (cr);
    }

  {
    gboolean transform = fabs (self->current_scale - 1.0) > 0.002 || self->bounce_offset > 0.002;

    if (transform)
      {
        gdouble cx = (gdouble)width / 2.0;
        gdouble cy = (gdouble)height / 2.0;
        gdouble jump = self->bounce_offset * ((gdouble)MIN (width, height) * 0.18);
        gdouble dx = 0.0;
        gdouble dy = 0.0;

        switch (self->popup_side)
          {
          case GTK_POS_BOTTOM:
            dy = jump;
            break;
          case GTK_POS_LEFT:
            dx = -jump;
            break;
          case GTK_POS_RIGHT:
            dx = jump;
            break;
          case GTK_POS_TOP:
          default:
            dy = -jump;
            break;
          }

        cairo_save (cr);
        cairo_translate (cr, cx + dx, cy + dy);
        cairo_scale (cr, self->current_scale, self->current_scale);
        cairo_translate (cr, -cx, -cy);
        GTK_WIDGET_CLASS (mocka_dock_button_parent_class)->draw (widget, cr);
        cairo_restore (cr);
      }
    else
      {
        GTK_WIDGET_CLASS (mocka_dock_button_parent_class)->draw (widget, cr);
      }
  }

  n_windows = mocka_dock_app_get_windows (self->app)->len;
  if (n_windows > 0)
    draw_indicators (self, cr, &color, n_windows);

  return FALSE;
}

/* The icon pulses or bounces while the app starts (SPEC section 7). */
static gboolean
on_pulse_tick (GtkWidget *widget, GdkFrameClock *clock, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);
  gint64 now = gdk_frame_clock_get_frame_time (clock);
  gdouble phase;

  if (self->pulse_start == 0)
    self->pulse_start = now;

  if (self->launch_animation == MOCKA_LAUNCH_BOUNCE)
    {
      phase = (gdouble)((now - self->pulse_start) % BOUNCE_PERIOD) / BOUNCE_PERIOD;
      self->bounce_offset = sin (G_PI * phase);
      gtk_widget_set_opacity (self->image, 1.0);
      gtk_widget_queue_draw (widget);
    }
  else
    {
      phase = (gdouble)((now - self->pulse_start) % PULSE_PERIOD) / PULSE_PERIOD;
      self->bounce_offset = 0.0;
      gtk_widget_set_opacity (self->image, 0.65 + 0.35 * cos (2 * G_PI * phase));
    }

  return G_SOURCE_CONTINUE;
}

static void
sync_launch_tick (MockaDockButton *self)
{
  gboolean should_run = self->launching && self->launch_animation != MOCKA_LAUNCH_NONE;

  if (should_run && self->pulse_id == 0)
    {
      self->pulse_start = 0;
      self->pulse_id = gtk_widget_add_tick_callback (GTK_WIDGET (self), on_pulse_tick, NULL, NULL);
    }
  else if (!should_run && self->pulse_id != 0)
    {
      gtk_widget_remove_tick_callback (GTK_WIDGET (self), self->pulse_id);
      self->pulse_id = 0;
      self->bounce_offset = 0.0;
      gtk_widget_set_opacity (self->image, 1.0);
      gtk_widget_queue_draw (GTK_WIDGET (self));
    }
}

/*
 * Animates the icon while the app is starting (SPEC section 7). The
 * animation runs only then, so the dock stays idle otherwise.
 */
void
mocka_dock_button_set_launching (MockaDockButton *self, gboolean launching)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  self->launching = launching;
  sync_launch_tick (self);
}

/* Sets where popups open: the side of the button facing away from the panel. */
void
mocka_dock_button_set_popup_side (MockaDockButton *self, GtkPositionType side)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  self->popup_side = side;
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
mocka_dock_button_set_indicator_style (MockaDockButton *self, MockaIndicatorStyle style)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->indicator_style == style)
    return;

  self->indicator_style = style;
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
mocka_dock_button_set_indicator_per_window (MockaDockButton *self, gboolean per_window)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->indicator_per_window == per_window)
    return;

  self->indicator_per_window = per_window;
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
mocka_dock_button_set_hover_zoom (MockaDockButton *self, gboolean enabled)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->hover_zoom == enabled)
    return;

  self->hover_zoom = enabled;
  if (gtk_widget_get_mapped (GTK_WIDGET (self)))
    ensure_anim_tick (self);
  else
    self->current_scale = target_scale (self);
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
mocka_dock_button_set_hover_zoom_scale (MockaDockButton *self, gdouble scale)
{
  gdouble clamped = CLAMP (scale, 1.05, 1.60);

  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (fabs (self->hover_zoom_scale - clamped) < 0.001)
    return;

  self->hover_zoom_scale = clamped;
  if (self->hover_zoom)
    {
      if (gtk_widget_get_mapped (GTK_WIDGET (self)))
        ensure_anim_tick (self);
      else
        self->current_scale = target_scale (self);
      gtk_widget_queue_draw (GTK_WIDGET (self));
    }
}

void
mocka_dock_button_set_launch_animation (MockaDockButton *self, MockaLaunchAnimation animation)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->launch_animation == animation)
    return;

  self->launch_animation = animation;
  self->bounce_offset = 0.0;
  gtk_widget_set_opacity (self->image, 1.0);
  sync_launch_tick (self);
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

void
mocka_dock_button_set_smooth_transitions (MockaDockButton *self, gboolean enabled)
{
  g_return_if_fail (MOCKA_IS_DOCK_BUTTON (self));

  if (self->smooth_transitions == enabled)
    return;

  self->smooth_transitions = enabled;
  if (!enabled)
    {
      self->hover_alpha = 0.0;
      self->active_alpha = 0.0;
      gtk_widget_queue_draw (GTK_WIDGET (self));
    }
  else
    {
      self->active_alpha = is_active_app (self) ? 1.0 : 0.0;
      if (self->hovered)
        ensure_anim_tick (self);
    }
}

/* Brings a window forward, switching to its workspace first if needed. */
static void
activate_window (WnckWindow *window, guint32 time)
{
  WnckWorkspace *workspace = wnck_window_get_workspace (window);
  WnckScreen *screen = wnck_window_get_screen (window);

  if (workspace != NULL && workspace != wnck_screen_get_active_workspace (screen))
    wnck_workspace_activate (workspace, time);

  wnck_window_activate (window, time);
}

/*
 * The most recently active of these windows: the highest in the stacking
 * order, since the window manager raises a window when it is activated.
 */
static WnckWindow *
most_recent_window (GPtrArray *windows)
{
  WnckScreen *screen = wnck_window_get_screen (g_ptr_array_index (windows, 0));
  GList *l;

  for (l = g_list_last (wnck_screen_get_windows_stacked (screen)); l != NULL; l = l->prev)
    if (g_ptr_array_find (windows, l->data, NULL))
      return l->data;

  return g_ptr_array_index (windows, windows->len - 1);
}

/* SPEC section 7: activate the window, or minimize it when it is focused. */
void
mocka_dock_toggle_window (WnckWindow *window, guint32 time)
{
  /* Minimized windows have no contents to read: keep how it looked (SPEC section 8). */
  if (wnck_window_is_active (window))
    {
      mocka_window_take_snapshot (window);
      wnck_window_minimize (window);
    }
  else
    activate_window (window, time);
}

static gboolean
destroy_menu (gpointer menu)
{
  gtk_widget_destroy (menu);
  return G_SOURCE_REMOVE;
}

static void
on_menu_deactivate (GtkMenuShell *menu, gpointer user_data)
{
  /*
   * Items are activated after the menu deactivates, so destroy it later.
   * Hold a reference: the button, and the menu with it, may already be
   * destroyed by then, for example after unpinning an app that is not
   * running.
   */
  g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, destroy_menu, g_object_ref (menu), g_object_unref);
}

/*
 * Opens a menu on the side of the button facing away from the panel. The
 * menu's items must be shown already: the window menu hides the ones that
 * do not apply to the window, such as moves to workspaces that do not exist.
 */
static void
popup_menu (MockaDockButton *self, GtkWidget *menu)
{
  GdkGravity button_anchor, menu_anchor;

  switch (self->popup_side)
    {
    case GTK_POS_BOTTOM:
      button_anchor = GDK_GRAVITY_SOUTH_WEST;
      menu_anchor = GDK_GRAVITY_NORTH_WEST;
      break;
    case GTK_POS_LEFT:
      button_anchor = GDK_GRAVITY_NORTH_WEST;
      menu_anchor = GDK_GRAVITY_NORTH_EAST;
      break;
    case GTK_POS_RIGHT:
      button_anchor = GDK_GRAVITY_NORTH_EAST;
      menu_anchor = GDK_GRAVITY_NORTH_WEST;
      break;
    case GTK_POS_TOP:
    default:
      button_anchor = GDK_GRAVITY_NORTH_WEST;
      menu_anchor = GDK_GRAVITY_SOUTH_WEST;
      break;
    }

  gtk_menu_attach_to_widget (GTK_MENU (menu), GTK_WIDGET (self), NULL);
  g_object_set (menu, "anchor-hints", GDK_ANCHOR_FLIP | GDK_ANCHOR_SLIDE | GDK_ANCHOR_RESIZE, NULL);
  g_signal_connect (menu, "deactivate", G_CALLBACK (on_menu_deactivate), NULL);
  gtk_menu_popup_at_widget (GTK_MENU (menu), GTK_WIDGET (self), button_anchor, menu_anchor, NULL);
}

/*
 * Window menu (SPEC section 9.2): the standard one for the app's most
 * recently active window. A pinned app running only on other workspaces
 * uses those windows, as a click does. NULL when the app has no windows.
 */
static GtkWidget *
window_menu_new (MockaDockButton *self)
{
  GPtrArray *windows = mocka_dock_app_get_windows (self->app);

  if (windows->len == 0)
    windows = mocka_dock_app_get_all_windows (self->app);
  if (windows->len == 0)
    return NULL;

  return wnck_action_menu_new (most_recent_window (windows));
}

/*
 * Right click opens the app menu (SPEC section 9.1) and Shift + right click
 * the window menu, or the app menu when the app is not running. Ctrl + right
 * click goes on to the panel's menu (SPEC section 9.3).
 */
static gboolean
on_button_press (GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);
  GdkModifierType mods = event->state & gtk_accelerator_get_default_mod_mask ();
  GtkWidget *menu = NULL;

  if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY)
    return FALSE;

  if (mods == GDK_SHIFT_MASK)
    menu = window_menu_new (self);
  else if (mods != 0)
    return FALSE;

  if (menu == NULL)
    menu = mocka_app_menu_new (self);
  if (menu == NULL)
    return FALSE;

  popup_menu (self, menu);
  return TRUE;
}

/* The button's position on the screen, in logical pixels. */
gboolean
mocka_dock_button_get_screen_rect (MockaDockButton *self, GdkRectangle *rect)
{
  GtkWidget *widget = GTK_WIDGET (self);
  GtkWidget *toplevel = gtk_widget_get_toplevel (widget);
  gint x, y, origin_x, origin_y;

  g_return_val_if_fail (MOCKA_IS_DOCK_BUTTON (self), FALSE);

  if (!gtk_widget_get_mapped (widget) || !gtk_widget_translate_coordinates (widget, toplevel, 0, 0, &x, &y))
    return FALSE;

  gdk_window_get_origin (gtk_widget_get_window (toplevel), &origin_x, &origin_y);
  rect->x = origin_x + x;
  rect->y = origin_y + y;
  rect->width = gtk_widget_get_allocated_width (widget);
  rect->height = gtk_widget_get_allocated_height (widget);

  return TRUE;
}

/*
 * Asks for a new instance of the app through the "launch" signal; the
 * applet launches it, so the dock can recognize its windows by startup ID.
 * Apps using the class fallback have no desktop entry and cannot be
 * launched (SPEC section 6, step 7).
 */
static void
launch_new_instance (MockaDockButton *self)
{
  if (mocka_dock_app_get_entry (self->app) != NULL)
    g_signal_emit (self, signals[SIGNAL_LAUNCH], 0, NULL, NULL);
}

/* NOLINTBEGIN(bugprone-easily-swappable-parameters) the signal fixes this signature */
static void
on_middle_click_released (GtkGestureMultiPress *gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
/* NOLINTEND(bugprone-easily-swappable-parameters) */
{
  GtkWidget *widget = GTK_WIDGET (user_data);

  /* Only when released over the button, like a normal click. */
  if (x >= 0 && y >= 0 && x < gtk_widget_get_allocated_width (widget) && y < gtk_widget_get_allocated_height (widget))
    launch_new_instance (MOCKA_DOCK_BUTTON (widget));
}

/*
 * Left click (SPEC section 7). An app that is not running is launched, one
 * running only on other workspaces is switched to, and
 * Shift + click launches a new instance. Ctrl + click comes in M5.
 */
static void
mocka_dock_button_clicked (GtkButton *button)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (button);
  GPtrArray *windows = mocka_dock_app_get_windows (self->app);
  /* NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange) GdkModifierType has no value for "no modifiers" */
  GdkModifierType state = 0;
  GdkModifierType mods;

  gtk_get_current_event_state (&state);
  mods = state & gtk_accelerator_get_default_mod_mask ();

  if (mods == GDK_SHIFT_MASK)
    {
      launch_new_instance (self);
      return;
    }

  if (mods != 0)
    return;

  if (windows->len == 0)
    {
      GPtrArray *all = mocka_dock_app_get_all_windows (self->app);

      /* Pinned app running only on other workspaces (SPEC section 5). */
      if (all->len > 0)
        activate_window (most_recent_window (all), gtk_get_current_event_time ());
      else
        launch_new_instance (self);
    }
  else if (windows->len == 1)
    mocka_dock_toggle_window (g_ptr_array_index (windows, 0), gtk_get_current_event_time ());
  else if (windows->len > 1)
    g_signal_emit (self, signals[SIGNAL_TOGGLE_THUMBNAILS], 0);
}

MockaDockApp *
mocka_dock_button_get_app (MockaDockButton *self)
{
  g_return_val_if_fail (MOCKA_IS_DOCK_BUTTON (self), NULL);

  return self->app;
}

static void
mocka_dock_button_scale_changed (GObject *object, GParamSpec *pspec, gpointer user_data)
{
  update_fallback_icon (MOCKA_DOCK_BUTTON (object));
}

static gboolean
on_button_enter (GtkWidget *widget, GdkEventCrossing *event, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);

  self->hovered = TRUE;
  if (self->hover_zoom || self->smooth_transitions)
    ensure_anim_tick (self);
  return FALSE;
}

static gboolean
on_button_leave (GtkWidget *widget, GdkEventCrossing *event, gpointer user_data)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (widget);

  self->hovered = FALSE;
  if (self->hover_zoom || self->smooth_transitions)
    ensure_anim_tick (self);
  return FALSE;
}

static void
mocka_dock_button_dispose (GObject *object)
{
  MockaDockButton *self = MOCKA_DOCK_BUTTON (object);

  if (self->pulse_id != 0)
    {
      gtk_widget_remove_tick_callback (GTK_WIDGET (self), self->pulse_id);
      self->pulse_id = 0;
    }
  if (self->anim_tick_id != 0)
    {
      gtk_widget_remove_tick_callback (GTK_WIDGET (self), self->anim_tick_id);
      self->anim_tick_id = 0;
    }

  set_icon_window (self, NULL);
  g_clear_object (&self->middle_click);
  if (self->app != NULL)
    g_signal_handlers_disconnect_by_data (self->app, self);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (mocka_dock_button_parent_class)->dispose (object);
}

static void
mocka_dock_button_class_init (MockaDockButtonClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);
  GtkButtonClass *button_class = GTK_BUTTON_CLASS (klass);

  object_class->dispose = mocka_dock_button_dispose;

  signals[SIGNAL_LAUNCH] = g_signal_new ("launch", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                         G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRV);
  signals[SIGNAL_PIN]
      = g_signal_new ("pin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_UNPIN]
      = g_signal_new ("unpin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  /* Left click on an app with several windows (SPEC section 7). */
  signals[SIGNAL_TOGGLE_THUMBNAILS] = g_signal_new ("toggle-thumbnails", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                                    0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  widget_class->draw = mocka_dock_button_draw;
  button_class->clicked = mocka_dock_button_clicked;
}

static void
mocka_dock_button_init (MockaDockButton *self)
{
  self->hover_zoom_scale = DEFAULT_HOVER_ZOOM_SCALE;
  self->current_scale = 1.0;

  gtk_button_set_relief (GTK_BUTTON (self), GTK_RELIEF_NONE);
  gtk_widget_set_can_focus (GTK_WIDGET (self), FALSE);
  gtk_style_context_add_class (gtk_widget_get_style_context (GTK_WIDGET (self)), "mocka-dock-button");

  self->image = gtk_image_new ();
  gtk_container_add (GTK_CONTAINER (self), self->image);

  self->middle_click = gtk_gesture_multi_press_new (GTK_WIDGET (self));
  gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (self->middle_click), GDK_BUTTON_MIDDLE);
  g_signal_connect (self->middle_click, "released", G_CALLBACK (on_middle_click_released), self);

  g_signal_connect (self, "notify::scale-factor", G_CALLBACK (mocka_dock_button_scale_changed), NULL);
  g_signal_connect_after (self, "size-allocate", G_CALLBACK (on_size_allocate), NULL);
  g_signal_connect_after (self, "map", G_CALLBACK (on_map), NULL);
  g_signal_connect (self, "button-press-event", G_CALLBACK (on_button_press), NULL);
  g_signal_connect (self, "enter-notify-event", G_CALLBACK (on_button_enter), NULL);
  g_signal_connect (self, "leave-notify-event", G_CALLBACK (on_button_leave), NULL);
}

static const GtkTargetEntry drag_targets[] = {
  { (gchar *)MOCKA_DOCK_APP_TARGET, GTK_TARGET_SAME_APP, 0 },
};

/* The dragged data is the app's desktop entry ID. */
/* NOLINTBEGIN(bugprone-easily-swappable-parameters) the signal fixes this signature */
static void
on_drag_data_get (GtkWidget *widget, GdkDragContext *context, GtkSelectionData *data, guint info, guint time,
                  gpointer user_data)
/* NOLINTEND(bugprone-easily-swappable-parameters) */
{
  MockaAppEntry *entry = mocka_dock_app_get_entry (MOCKA_DOCK_BUTTON (widget)->app);

  gtk_selection_data_set (data, gtk_selection_data_get_target (data), 8, (const guchar *)entry->id,
                          (gint)strlen (entry->id));
}

GtkWidget *
mocka_dock_button_new (MockaDockApp *app)
{
  MockaDockButton *self;
  MockaAppEntry *entry;

  g_return_val_if_fail (MOCKA_IS_DOCK_APP (app), NULL);

  self = g_object_new (MOCKA_TYPE_DOCK_BUTTON, NULL);
  self->app = g_object_ref (app);
  entry = mocka_dock_app_get_entry (app);

  if (entry != NULL)
    {
      g_autoptr (GIcon) icon = NULL;

      /* Icon may be a theme name or an absolute path. */
      if (entry->icon != NULL)
        icon = g_icon_new_for_string (entry->icon, NULL);
      if (icon == NULL)
        icon = g_themed_icon_new ("application-x-executable");

      gtk_image_set_from_gicon (GTK_IMAGE (self->image), icon, GTK_ICON_SIZE_BUTTON);
      gtk_widget_set_tooltip_text (GTK_WIDGET (self), entry->name);

      /* Dragging moves or pins the app (SPEC section 10). */
      gtk_drag_source_set (GTK_WIDGET (self), GDK_BUTTON1_MASK, drag_targets, G_N_ELEMENTS (drag_targets),
                           GDK_ACTION_MOVE);
      gtk_drag_source_set_icon_gicon (GTK_WIDGET (self), icon);
      g_signal_connect (self, "drag-data-get", G_CALLBACK (on_drag_data_get), NULL);
    }

  g_signal_connect (app, "windows-changed", G_CALLBACK (on_windows_changed), self);
  on_windows_changed (app, self);

  return GTK_WIDGET (self);
}