/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 The Mocka Desktop Project
 */

#pragma once

#include <gio/gio.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

#define MOCKA_TYPE_APPLET_PREFERENCES (mocka_applet_preferences_get_type ())
G_DECLARE_FINAL_TYPE (MockaAppletPreferences, mocka_applet_preferences, MOCKA, APPLET_PREFERENCES, GtkDialog)

GtkWidget *mocka_applet_preferences_new (GSettings *settings);

G_END_DECLS
