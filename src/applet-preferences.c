/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 The Mocka Desktop Project
 */

/*
 * Preferences window for the Mocka Dock MATE panel applet (SPEC section 16).
 * All controls are bound live to the applet's GSettings instance, including
 * optional macOS-style animations (hover zoom, launch bounce, smooth fades).
 */

#include "config.h"

#include "applet-preferences.h"

#include <glib/gi18n-lib.h>

struct _MockaAppletPreferences
{
  GtkDialog parent_instance;

  GSettings *settings;
  GtkWidget *per_window_switch;
  GtkWidget *zoom_scale;
};

G_DEFINE_TYPE (MockaAppletPreferences, mocka_applet_preferences, GTK_TYPE_DIALOG)

static void
add_section_header (GtkGrid *grid, gint row, const gchar *title)
{
  GtkWidget *label = gtk_label_new (NULL);
  g_autofree gchar *markup = g_markup_printf_escaped ("<b>%s</b>", title);

  gtk_label_set_markup (GTK_LABEL (label), markup);
  gtk_widget_set_halign (label, GTK_ALIGN_START);
  if (row > 0)
    gtk_widget_set_margin_top (label, 10);
  gtk_grid_attach (grid, label, 0, row, 2, 1);
}

static void
add_row (GtkGrid *grid, gint row, const gchar *label_text, GtkWidget *control)
{
  GtkWidget *label = gtk_label_new_with_mnemonic (label_text);

  gtk_widget_set_halign (label, GTK_ALIGN_END);
  gtk_widget_set_margin_start (label, 12);
  gtk_label_set_mnemonic_widget (GTK_LABEL (label), control);

  if (GTK_IS_SWITCH (control))
    gtk_widget_set_halign (control, GTK_ALIGN_START);
  else
    gtk_widget_set_hexpand (control, TRUE);

  gtk_grid_attach (grid, label, 0, row, 1, 1);
  gtk_grid_attach (grid, control, 1, row, 1, 1);
}

static void
update_indicator_sensitivity (MockaAppletPreferences *self)
{
  g_autofree gchar *style = g_settings_get_string (self->settings, "indicator-style");

  gtk_widget_set_sensitive (self->per_window_switch, !g_str_equal (style, "none"));
}

static void
update_zoom_sensitivity (MockaAppletPreferences *self)
{
  gboolean enabled = g_settings_get_boolean (self->settings, "hover-zoom");

  gtk_widget_set_sensitive (self->zoom_scale, enabled);
}

static gchar *
format_zoom_value (GtkScale *scale, gdouble value, gpointer user_data)
{
  return g_strdup_printf ("%.0f%%", value * 100.0);
}

static void
on_reset_clicked (GtkButton *button, gpointer user_data)
{
  static const gchar *const keys[] = {
    "indicator-style",
    "indicator-per-window",
    "icon-spacing",
    "show-all-workspaces",
    "hover-zoom",
    "hover-zoom-scale",
    "launch-animation",
    "smooth-transitions",
  };
  MockaAppletPreferences *self = MOCKA_APPLET_PREFERENCES (user_data);
  gsize i;

  for (i = 0; i < G_N_ELEMENTS (keys); i++)
    g_settings_reset (self->settings, keys[i]);
}

static void
on_dialog_response (GtkDialog *dialog, gint response_id, gpointer user_data)
{
  if (response_id == GTK_RESPONSE_CLOSE || response_id == GTK_RESPONSE_DELETE_EVENT)
    gtk_widget_destroy (GTK_WIDGET (dialog));
}

static void
mocka_applet_preferences_dispose (GObject *object)
{
  MockaAppletPreferences *self = MOCKA_APPLET_PREFERENCES (object);

  g_clear_object (&self->settings);
  G_OBJECT_CLASS (mocka_applet_preferences_parent_class)->dispose (object);
}

static void
mocka_applet_preferences_class_init (MockaAppletPreferencesClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = mocka_applet_preferences_dispose;
}

static void
mocka_applet_preferences_init (MockaAppletPreferences *self)
{
  gtk_window_set_title (GTK_WINDOW (self), _ ("Mocka Dock Preferences"));
  gtk_window_set_icon_name (GTK_WINDOW (self), "preferences-desktop");
  gtk_window_set_resizable (GTK_WINDOW (self), FALSE);
  gtk_window_set_position (GTK_WINDOW (self), GTK_WIN_POS_CENTER);
}

GtkWidget *
mocka_applet_preferences_new (GSettings *settings)
{
  MockaAppletPreferences *self;
  GtkWidget *content;
  GtkWidget *grid;
  GtkWidget *indicator_combo;
  GtkWidget *spacing_spin;
  GtkWidget *workspaces_switch;
  GtkWidget *hover_zoom_switch;
  GtkWidget *launch_combo;
  GtkWidget *smooth_switch;
  GtkWidget *reset_button;
  gint row = 0;

  g_return_val_if_fail (G_IS_SETTINGS (settings), NULL);

  self = g_object_new (MOCKA_TYPE_APPLET_PREFERENCES, NULL);
  self->settings = g_object_ref (settings);

  content = gtk_dialog_get_content_area (GTK_DIALOG (self));
  grid = gtk_grid_new ();
  gtk_container_set_border_width (GTK_CONTAINER (grid), 16);
  gtk_grid_set_row_spacing (GTK_GRID (grid), 10);
  gtk_grid_set_column_spacing (GTK_GRID (grid), 16);

  /* Appearance & Indicators */
  add_section_header (GTK_GRID (grid), row++, _ ("Appearance"));

  indicator_combo = gtk_combo_box_text_new ();
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (indicator_combo), "bar", _ ("Bar"));
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (indicator_combo), "dots", _ ("Dots (macOS style)"));
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (indicator_combo), "none", _ ("None"));
  g_settings_bind (self->settings, "indicator-style", indicator_combo, "active-id", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Running _indicator:"), indicator_combo);

  self->per_window_switch = gtk_switch_new ();
  g_settings_bind (self->settings, "indicator-per-window", self->per_window_switch, "active", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("One mark _per window:"), self->per_window_switch);

  spacing_spin = gtk_spin_button_new_with_range (0, 32, 1);
  g_settings_bind (self->settings, "icon-spacing", spacing_spin, "value", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Icon _spacing (px):"), spacing_spin);

  g_signal_connect_object (self->settings, "changed::indicator-style", G_CALLBACK (update_indicator_sensitivity), self,
                           G_CONNECT_SWAPPED);
  update_indicator_sensitivity (self);

  /* Behavior */
  add_section_header (GTK_GRID (grid), row++, _ ("Behavior"));

  workspaces_switch = gtk_switch_new ();
  g_settings_bind (self->settings, "show-all-workspaces", workspaces_switch, "active", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Show windows from all _workspaces:"), workspaces_switch);

  /* Animations */
  add_section_header (GTK_GRID (grid), row++, _ ("Animations"));

  hover_zoom_switch = gtk_switch_new ();
  g_settings_bind (self->settings, "hover-zoom", hover_zoom_switch, "active", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Smooth _zoom on hover:"), hover_zoom_switch);

  self->zoom_scale = gtk_scale_new_with_range (GTK_ORIENTATION_HORIZONTAL, 1.05, 1.60, 0.05);
  gtk_scale_set_digits (GTK_SCALE (self->zoom_scale), 2);
  gtk_scale_set_value_pos (GTK_SCALE (self->zoom_scale), GTK_POS_RIGHT);
  g_signal_connect (self->zoom_scale, "format-value", G_CALLBACK (format_zoom_value), NULL);
  g_settings_bind (self->settings, "hover-zoom-scale",
                   gtk_range_get_adjustment (GTK_RANGE (self->zoom_scale)), "value", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Zoom _size:"), self->zoom_scale);

  g_signal_connect_object (self->settings, "changed::hover-zoom", G_CALLBACK (update_zoom_sensitivity), self,
                           G_CONNECT_SWAPPED);
  update_zoom_sensitivity (self);

  launch_combo = gtk_combo_box_text_new ();
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (launch_combo), "pulse", _ ("Pulse"));
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (launch_combo), "bounce", _ ("Bounce (macOS style)"));
  gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (launch_combo), "none", _ ("None"));
  g_settings_bind (self->settings, "launch-animation", launch_combo, "active-id", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("_Launch animation:"), launch_combo);

  smooth_switch = gtk_switch_new ();
  g_settings_bind (self->settings, "smooth-transitions", smooth_switch, "active", G_SETTINGS_BIND_DEFAULT);
  add_row (GTK_GRID (grid), row++, _ ("Smooth _fade transitions:"), smooth_switch);

  gtk_box_pack_start (GTK_BOX (content), grid, TRUE, TRUE, 0);

  reset_button = gtk_button_new_with_mnemonic (_ ("_Reset Defaults"));
  g_signal_connect (reset_button, "clicked", G_CALLBACK (on_reset_clicked), self);
  gtk_dialog_add_action_widget (GTK_DIALOG (self), reset_button, GTK_RESPONSE_NONE);
  gtk_dialog_add_button (GTK_DIALOG (self), _ ("_Close"), GTK_RESPONSE_CLOSE);
  g_signal_connect (self, "response", G_CALLBACK (on_dialog_response), NULL);

  gtk_widget_show_all (GTK_WIDGET (self));
  return GTK_WIDGET (self);
}
