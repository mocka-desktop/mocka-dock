/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 The Mocka Desktop Project
 */

#pragma once

#include <gtk/gtk.h>

#define WNCK_I_KNOW_THIS_IS_UNSTABLE
#include <libwnck/libwnck.h>

#include "dock-model.h"

G_BEGIN_DECLS

/* Drag target of a dock button: the app's desktop entry ID. */
#define MOCKA_DOCK_APP_TARGET "application/x-mocka-dock-app"

typedef enum
{
  MOCKA_INDICATOR_BAR = 0,
  MOCKA_INDICATOR_DOTS = 1,
  MOCKA_INDICATOR_NONE = 2,
} MockaIndicatorStyle;

typedef enum
{
  MOCKA_LAUNCH_PULSE = 0,
  MOCKA_LAUNCH_BOUNCE = 1,
  MOCKA_LAUNCH_NONE = 2,
} MockaLaunchAnimation;

#define MOCKA_TYPE_DOCK_BUTTON (mocka_dock_button_get_type ())
G_DECLARE_FINAL_TYPE (MockaDockButton, mocka_dock_button, MOCKA, DOCK_BUTTON, GtkButton)

GtkWidget *mocka_dock_button_new (MockaDockApp *app);
MockaDockApp *mocka_dock_button_get_app (MockaDockButton *self);
void mocka_dock_button_set_size (MockaDockButton *self, gint size);
void mocka_dock_button_set_popup_side (MockaDockButton *self, GtkPositionType side);
void mocka_dock_button_set_indicator_style (MockaDockButton *self, MockaIndicatorStyle style);
void mocka_dock_button_set_indicator_per_window (MockaDockButton *self, gboolean per_window);
void mocka_dock_button_set_hover_zoom (MockaDockButton *self, gboolean enabled);
void mocka_dock_button_set_hover_zoom_scale (MockaDockButton *self, gdouble scale);
void mocka_dock_button_set_launch_animation (MockaDockButton *self, MockaLaunchAnimation animation);
void mocka_dock_button_set_smooth_transitions (MockaDockButton *self, gboolean enabled);
gboolean mocka_dock_button_get_screen_rect (MockaDockButton *self, GdkRectangle *rect);
void mocka_dock_button_set_launching (MockaDockButton *self, gboolean launching);

void mocka_dock_toggle_window (WnckWindow *window, guint32 time);

G_END_DECLS