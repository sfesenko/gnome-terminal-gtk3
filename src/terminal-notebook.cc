/*
 * Copyright © 2001 Havoc Pennington
 * Copyright © 2002 Red Hat, Inc.
 * Copyright © 2008, 2010, 2011, 2012 Christian Persch
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 */

#include <config.h>

#include "terminal-notebook.hh"

#include <gtk/gtk.h>
#include <handy.h>
#include <glib/gi18n.h>
#include <stdio.h>

#include "terminal-debug.hh"
#include "terminal-app.hh"
#include "terminal-intl.hh"
#include "terminal-mdi-container.hh"
#include "terminal-screen-container.hh"
#include "terminal-tab-label.hh"
#include "terminal-schemas.hh"
#include "terminal-libgsystem.hh"

struct _TerminalNotebookPrivate
{
  HdyTabView *tab_view;
  TerminalScreen *active_screen;
  GtkPolicyType policy;
  gboolean removing;
};

static void terminal_notebook_mdi_iface_init (TerminalMdiContainerInterface *iface);

G_DEFINE_TYPE_WITH_CODE (TerminalNotebook, terminal_notebook, GTK_TYPE_BIN,
                         G_IMPLEMENT_INTERFACE (TERMINAL_TYPE_MDI_CONTAINER, terminal_notebook_mdi_iface_init))

static void
sync_page_title (TerminalScreen *screen,
                  HdyTabPage    *page)
{
  const char *title = terminal_screen_get_title (screen);
  hdy_tab_page_set_title (page, title && title[0] ? title : _("Terminal"));
  hdy_tab_page_set_tooltip (page, title && title[0] ? title : "");
}

static void
sync_page_icon (TerminalScreen *screen,
                 HdyTabPage    *page)
{
  GIcon *icon = terminal_screen_get_icon (screen);
  hdy_tab_page_set_icon (page, icon);
}

static void
screen_title_changed_cb (TerminalScreen *screen,
                         GParamSpec     *pspec,
                         gpointer        user_data)
{
  HdyTabPage *page = HDY_TAB_PAGE (user_data);
  sync_page_title (screen, page);
  (void) pspec;
}

static void
screen_icon_changed_cb (TerminalScreen *screen,
                        GParamSpec     *pspec,
                        gpointer        user_data)
{
  HdyTabPage *page = HDY_TAB_PAGE (user_data);
  sync_page_icon (screen, page);
  (void) pspec;
}

/* TerminalMdiContainer impl */

static HdyTabPage *
find_page_for_screen (TerminalNotebook *notebook,
                       TerminalScreen   *screen)
{
  TerminalScreenContainer *sc = terminal_screen_container_get_from_screen (screen);
  GtkWidget *child = GTK_WIDGET (sc);
  return hdy_tab_view_get_page (notebook->priv->tab_view, child);
}

static void
terminal_notebook_add_screen (TerminalMdiContainer *container,
                              TerminalScreen *screen,
                              int position)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  GtkWidget *screen_container;
  HdyTabPage *page;

  g_warn_if_fail (gtk_widget_get_parent (GTK_WIDGET (screen)) == nullptr);

  screen_container = terminal_screen_container_new (screen);
  gtk_widget_show (screen_container);

  if (position < 0)
    page = hdy_tab_view_append (view, screen_container);
  else
    page = hdy_tab_view_insert (view, screen_container, position);

  (void) page;
  (void) screen;
}

static void
terminal_notebook_remove_screen (TerminalMdiContainer *container,
                                 TerminalScreen *screen)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  TerminalScreenContainer *sc = terminal_screen_container_get_from_screen (screen);
  GtkWidget *child = GTK_WIDGET (sc);
  HdyTabPage *page = hdy_tab_view_get_page (view, child);

  if (page == nullptr) {
    g_signal_emit_by_name (container, "screen-removed", screen);
    return;
  }

  /* confirm close */
  notebook->priv->removing = TRUE;
  hdy_tab_view_close_page (view, page);
  hdy_tab_view_close_page_finish (view, page, TRUE);
  if (notebook->priv != nullptr)
    notebook->priv->removing = FALSE;
}

static TerminalScreen *
terminal_notebook_get_active_screen (TerminalMdiContainer *container)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  HdyTabPage *page = hdy_tab_view_get_selected_page (view);
  if (page == nullptr)
    return nullptr;
  GtkWidget *child = hdy_tab_page_get_child (page);
  return terminal_screen_container_get_screen (TERMINAL_SCREEN_CONTAINER (child));
}

static void
terminal_notebook_set_active_screen (TerminalMdiContainer *container,
                                     TerminalScreen *screen)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  HdyTabPage *page = find_page_for_screen (notebook, screen);
  if (page != nullptr)
    hdy_tab_view_set_selected_page (view, page);
}

static GList *
terminal_notebook_list_screen_containers (TerminalMdiContainer *container)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  GListModel *pages = hdy_tab_view_get_pages (view);
  GList *list = nullptr;
  guint n = g_list_model_get_n_items (pages);
  for (guint i = 0; i < n; i++) {
    HdyTabPage *page = HDY_TAB_PAGE (g_list_model_get_item (pages, i));
    GtkWidget *child = hdy_tab_page_get_child (page);
    list = g_list_append (list, child);
    g_object_unref (page);
  }
  return list;
}

static GList *
terminal_notebook_list_screens (TerminalMdiContainer *container)
{
  GList *list = terminal_notebook_list_screen_containers (container);
  GList *l;
  for (l = list; l != nullptr; l = l->next)
    l->data = terminal_screen_container_get_screen ((TerminalScreenContainer *) l->data);
  return list;
}

static int
terminal_notebook_get_n_screens (TerminalMdiContainer *container)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  return hdy_tab_view_get_n_pages (notebook->priv->tab_view);
}

static int
terminal_notebook_get_active_screen_num (TerminalMdiContainer *container)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  HdyTabPage *page = hdy_tab_view_get_selected_page (view);
  if (page == nullptr)
    return -1;
  return hdy_tab_view_get_page_position (view, page);
}

static void
terminal_notebook_set_active_screen_num (TerminalMdiContainer *container,
                                         int position)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  HdyTabPage *page = hdy_tab_view_get_nth_page (view, position);
  if (page != nullptr)
    hdy_tab_view_set_selected_page (view, page);
}

static void
terminal_notebook_reorder_screen (TerminalMdiContainer *container,
                                  TerminalScreen *screen,
                                  int new_position)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (container);
  HdyTabView *view = notebook->priv->tab_view;
  HdyTabPage *page = find_page_for_screen (notebook, screen);
  if (page == nullptr)
    return;
  int pos = hdy_tab_view_get_page_position (view, page);
  int n = hdy_tab_view_get_n_pages (view);
  pos += new_position;
  if (pos < 0) pos = n - 1;
  if (pos >= n) pos = 0;
  hdy_tab_view_reorder_page (view, page, pos);
}

static void
terminal_notebook_mdi_iface_init (TerminalMdiContainerInterface *iface)
{
  iface->add_screen = terminal_notebook_add_screen;
  iface->remove_screen = terminal_notebook_remove_screen;
  iface->get_active_screen = terminal_notebook_get_active_screen;
  iface->set_active_screen = terminal_notebook_set_active_screen;
  iface->list_screens = terminal_notebook_list_screens;
  iface->list_screen_containers = terminal_notebook_list_screen_containers;
  iface->get_n_screens = terminal_notebook_get_n_screens;
  iface->get_active_screen_num = terminal_notebook_get_active_screen_num;
  iface->set_active_screen_num = terminal_notebook_set_active_screen_num;
  iface->reorder_screen = terminal_notebook_reorder_screen;
}

/* selected page tracking */
static void
selected_page_changed (GObject    *object,
                       GParamSpec *pspec,
                       gpointer    user_data)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (user_data);
  if (notebook->priv == nullptr)
    return;
  TerminalNotebookPrivate *priv = notebook->priv;
  HdyTabView *view = HDY_TAB_VIEW (object);
  HdyTabPage *page = hdy_tab_view_get_selected_page (view);
  TerminalScreen *screen = nullptr;
  TerminalScreen *old = priv->active_screen;

  if (page != nullptr) {
    GtkWidget *child = hdy_tab_page_get_child (page);
    screen = terminal_screen_container_get_screen (TERMINAL_SCREEN_CONTAINER (child));
  }

  /* update active flags */
  if (old != nullptr && old != screen) {
    terminal_screen_container_set_active (terminal_screen_container_get_from_screen (old), FALSE);
  }
  if (screen != nullptr) {
    terminal_screen_container_set_active (terminal_screen_container_get_from_screen (screen), TRUE);
  }

  priv->active_screen = screen;
  if (screen != old) {
    g_signal_emit_by_name (notebook, "screen-switched", old, screen);
    g_object_notify (G_OBJECT (notebook), "active-screen");
  }
  (void) pspec;
}

static void
page_attached_cb (HdyTabView *view,
                   HdyTabPage *page,
                   gint        position,
                   gpointer    user_data)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (user_data);
  if (notebook->priv == nullptr)
    return;
  GtkWidget *child = hdy_tab_page_get_child (page);
  if (child == nullptr)
    return;
  TerminalScreen *screen = terminal_screen_container_get_screen (TERMINAL_SCREEN_CONTAINER (child));
  sync_page_title (screen, page);
  sync_page_icon (screen, page);
  g_signal_connect (screen, "notify::title",
                    G_CALLBACK (screen_title_changed_cb), page);
  g_signal_connect (screen, "notify::icon",
                    G_CALLBACK (screen_icon_changed_cb), page);
  g_signal_emit_by_name (notebook, "screen-added", screen);
  (void) view; (void) position;
}

static void
page_detached_cb (HdyTabView *view,
                   HdyTabPage *page,
                   gint        position,
                   gpointer    user_data)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (user_data);
  if (notebook->priv == nullptr)
    return;
  GtkWidget *child = hdy_tab_page_get_child (page);
  if (child != nullptr) {
    TerminalScreen *screen = terminal_screen_container_get_screen (TERMINAL_SCREEN_CONTAINER (child));
    if (screen != nullptr) {
      g_signal_handlers_disconnect_by_data (screen, page);
      g_signal_emit_by_name (notebook, "screen-removed", screen);
    }
  }
  (void) view; (void) position;
}

static gboolean
close_page_cb (HdyTabView *view,
                HdyTabPage *page,
                gpointer    user_data)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (user_data);
  if (notebook->priv == nullptr)
    return GDK_EVENT_STOP;
  if (!notebook->priv->removing) {
    GtkWidget *child = hdy_tab_page_get_child (page);
    TerminalScreen *screen = terminal_screen_container_get_screen (TERMINAL_SCREEN_CONTAINER (child));
    g_signal_emit_by_name (notebook, "screen-close-request", screen);
  }
  (void) view;
  return GDK_EVENT_STOP;
}

/* GObject init */

static void
terminal_notebook_init (TerminalNotebook *notebook)
{
  TerminalNotebookPrivate *priv;
  notebook->priv = priv = g_new0 (TerminalNotebookPrivate, 1);
  priv->policy = GTK_POLICY_AUTOMATIC;
  priv->removing = FALSE;
  priv->tab_view = HDY_TAB_VIEW (hdy_tab_view_new ());
  gtk_widget_show (GTK_WIDGET (priv->tab_view));
  gtk_container_add (GTK_CONTAINER (notebook), GTK_WIDGET (priv->tab_view));
  gtk_widget_show (GTK_WIDGET (notebook));

  g_signal_connect (priv->tab_view, "notify::selected-page",
                    G_CALLBACK (selected_page_changed), notebook);
  g_signal_connect (priv->tab_view, "close-page",
                    G_CALLBACK (close_page_cb), notebook);
  g_signal_connect (priv->tab_view, "page-attached",
                    G_CALLBACK (page_attached_cb), notebook);
  g_signal_connect (priv->tab_view, "page-detached",
                    G_CALLBACK (page_detached_cb), notebook);
}

static void
terminal_notebook_get_property (GObject    *object,
                               guint       prop_id,
                               GValue     *value,
                               GParamSpec *pspec)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (object);
  switch (prop_id) {
  case 1: /* active-screen */
    g_value_set_object (value, terminal_notebook_get_active_screen (TERMINAL_MDI_CONTAINER (notebook)));
    break;
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    break;
  }
}

static void
terminal_notebook_set_property (GObject      *object,
                               guint         prop_id,
                               const GValue *value,
                               GParamSpec   *pspec)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (object);
  switch (prop_id) {
  case 1: /* active-screen */
    terminal_notebook_set_active_screen (TERMINAL_MDI_CONTAINER (notebook),
                                        TERMINAL_SCREEN (g_value_get_object (value)));
    break;
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    break;
  }
}

static void
terminal_notebook_dispose (GObject *object)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (object);
  TerminalNotebookPrivate *priv = notebook->priv;
  if (priv) {
    g_clear_object (&priv->tab_view);
    g_free (priv);
    notebook->priv = nullptr;
  }
  G_OBJECT_CLASS (terminal_notebook_parent_class)->dispose (object);
}

static void
terminal_notebook_grab_focus (GtkWidget *widget)
{
  TerminalNotebook *notebook = TERMINAL_NOTEBOOK (widget);
  if (notebook->priv == nullptr)
    return;
  TerminalScreen *screen = terminal_notebook_get_active_screen (TERMINAL_MDI_CONTAINER (notebook));
  if (screen != nullptr)
    gtk_widget_grab_focus (GTK_WIDGET (screen));
  else
    GTK_WIDGET_CLASS (terminal_notebook_parent_class)->grab_focus (widget);
}

static void
terminal_notebook_class_init (TerminalNotebookClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);
  object_class->get_property = terminal_notebook_get_property;
  object_class->set_property = terminal_notebook_set_property;
  object_class->dispose = terminal_notebook_dispose;
  widget_class->grab_focus = terminal_notebook_grab_focus;
  g_object_class_override_property (object_class, 1, "active-screen");
}

GtkWidget *
terminal_notebook_new (void)
{
  return GTK_WIDGET (g_object_new (TERMINAL_TYPE_NOTEBOOK, nullptr));
}

HdyTabView *
terminal_notebook_get_tab_view (TerminalNotebook *notebook)
{
  if (notebook == nullptr || notebook->priv == nullptr)
    return nullptr;
  return notebook->priv->tab_view;
}

