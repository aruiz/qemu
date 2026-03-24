/*
 * GTK4 UI
 *
 * Copyright IBM, Corp. 2012 (original GTK3 version)
 * GTK4 port: 2026
 *
 * Authors:
 *  Anthony Liguori   <aliguori@us.ibm.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 */

#define GETTEXT_PACKAGE "qemu"
#define LOCALEDIR "po"

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-control.h"
#include "qapi/qapi-commands-machine.h"
#include "qapi/qapi-commands-misc.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu-main.h"

#include "ui/console.h"
#include "ui/gtk4.h"

#include <glib/gi18n.h>
#include <locale.h>
#if defined(CONFIG_VTE)
#include <vte/vte.h>
#endif
#include <math.h>

#include "trace.h"
#include "ui/input.h"
#include "system/runstate.h"
#include "system/system.h"
#include "keymaps.h"
#include "qom/object.h"

#define VC_SCALE_MIN    0.25
#define VC_SCALE_MAX       4
#define VC_SCALE_STEP   0.25

#ifdef GDK_WINDOWING_X11
#include "x_keymap.h"
#endif

#define HOTKEY_MODIFIERS (GDK_CONTROL_MASK | GDK_ALT_MASK)

static const guint16 *keycode_map;
static size_t keycode_maplen;

static void gd4_add_shortcut(GtkWidget *widget, guint keyval,
                              GdkModifierType mods, const char *action);

bool gtk4_use_gl_area;

static struct touch_slot touch_slots[INPUT_EVENT_SLOTS_MAX];

/** Utility Functions **/

static VirtualConsole4 *gd4_vc_find_by_page(Gtk4DisplayState *s, gint page)
{
    VirtualConsole4 *vc;
    gint i, p;

    for (i = 0; i < s->nb_vcs; i++) {
        vc = &s->vc[i];
        p = gtk_notebook_page_num(GTK_NOTEBOOK(s->notebook), vc->tab_item);
        if (p == page) {
            return vc;
        }
    }
    return NULL;
}

static VirtualConsole4 *gd4_vc_find_current(Gtk4DisplayState *s)
{
    gint page;

    page = gtk_notebook_get_current_page(GTK_NOTEBOOK(s->notebook));
    return gd4_vc_find_by_page(s, page);
}

static void gd4_update_cursor(VirtualConsole4 *vc)
{
    Gtk4DisplayState *s = vc->s;

    if (vc->type != GD4_VC_GFX ||
        !qemu_console_is_graphic(vc->gfx.dcl.con)) {
        return;
    }

    if (!gtk_widget_get_realized(vc->gfx.drawing_area)) {
        return;
    }

    if (s->full_screen || qemu_input_is_absolute(vc->gfx.dcl.con) ||
        s->ptr_owner == vc) {
        gtk_widget_set_cursor(vc->gfx.drawing_area, s->null_cursor);
    } else {
        gtk_widget_set_cursor(vc->gfx.drawing_area, NULL);
    }
}

static void gd4_update_caption(Gtk4DisplayState *s)
{
    const char *status = "";
    gchar *prefix;
    gchar *title;
    const char *grab = "";
    bool is_paused = !runstate_is_running();
    int i;

    if (qemu_name) {
        prefix = g_strdup_printf("QEMU (%s)", qemu_name);
    } else {
        prefix = g_strdup_printf("QEMU");
    }

    if (s->ptr_owner != NULL &&
        s->ptr_owner->window == NULL) {
        grab = _(" - Press Ctrl+Alt+G to release grab");
    }

    if (is_paused) {
        status = _(" [Paused]");
    }
    s->external_pause_update = true;
    if (s->pause_action) {
        g_simple_action_set_state(s->pause_action,
                                  g_variant_new_boolean(is_paused));
    }
    s->external_pause_update = false;

    title = g_strdup_printf("%s%s%s", prefix, status, grab);
    gtk_window_set_title(GTK_WINDOW(s->window), title);
    g_free(title);

    for (i = 0; i < s->nb_vcs; i++) {
        VirtualConsole4 *vc = &s->vc[i];

        if (!vc->window) {
            continue;
        }
        title = g_strdup_printf("%s: %s%s%s", prefix, vc->label,
                                vc == s->kbd_owner ? " +kbd" : "",
                                vc == s->ptr_owner ? " +ptr" : "");
        gtk_window_set_title(GTK_WINDOW(vc->window), title);
        g_free(title);
    }

    g_free(prefix);
}

void gd4_update_windowsize(VirtualConsole4 *vc)
{
    Gtk4DisplayState *s = vc->s;

    if (vc->type == GD4_VC_GFX && !s->full_screen && !s->free_scale) {
        if (vc->gfx.ds) {
            int w = surface_width(vc->gfx.ds) * vc->gfx.scale_x;
            int h = surface_height(vc->gfx.ds) * vc->gfx.scale_y;
            gtk_widget_set_size_request(vc->gfx.drawing_area, w, h);
        }
    }
}

void gd4_update_scale(VirtualConsole4 *vc, int ww, int wh, int fbw, int fbh)
{
    if (!vc) {
        return;
    }

    if (vc->s->full_screen) {
        vc->gfx.scale_x = (double)ww / fbw;
        vc->gfx.scale_y = (double)wh / fbh;
    } else if (vc->s->free_scale) {
        double sx, sy;

        sx = (double)ww / fbw;
        sy = (double)wh / fbh;
        if (vc->s->keep_aspect_ratio) {
            vc->gfx.scale_x = vc->gfx.scale_y = MIN(sx, sy);
        } else {
            vc->gfx.scale_x = sx;
            vc->gfx.scale_y = sy;
        }
    }
}

void gd4_update_monitor_refresh_rate(VirtualConsole4 *vc, GtkWidget *widget)
{
    GdkSurface *gdk_surface = gtk_native_get_surface(
        gtk_widget_get_native(widget));
    int refresh_rate = 0;

    if (gdk_surface) {
        GdkDisplay *dpy = gtk_widget_get_display(widget);
        GdkMonitor *monitor = gdk_display_get_monitor_at_surface(dpy,
                                                                  gdk_surface);
        if (monitor) {
            refresh_rate = gdk_monitor_get_refresh_rate(monitor);
        }
    }

    if (!dpy_ui_info_supported(vc->gfx.dcl.con)) {
        return;
    }

    QemuUIInfo info = *dpy_get_ui_info(vc->gfx.dcl.con);
    info.refresh_rate = refresh_rate;
    dpy_set_ui_info(vc->gfx.dcl.con, &info, true);

    vc->gfx.dcl.update_interval = refresh_rate ?
        MIN(1000 * 1000 / refresh_rate, GUI_REFRESH_INTERVAL_DEFAULT) :
        GUI_REFRESH_INTERVAL_DEFAULT;
}

static void gd4_set_ui_size(VirtualConsole4 *vc, gint width, gint height)
{
    QemuUIInfo info;

    if (!dpy_ui_info_supported(vc->gfx.dcl.con)) {
        return;
    }

    info = *dpy_get_ui_info(vc->gfx.dcl.con);
    info.width = width;
    info.height = height;
    dpy_set_ui_info(vc->gfx.dcl.con, &info, true);
}

/** Drawing **/

static void gd4_draw_func(GtkDrawingArea *area, cairo_t *cr,
                           int width, int height, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    int wx_offset, wy_offset;
    int ww_surface, wh_surface;
    int fbw, fbh;
    pixman_image_t *image;

    if (!vc->gfx.ds) {
        return;
    }

    gd4_update_monitor_refresh_rate(vc,
        vc->window ? vc->window : vc->s->window);

    image = vc->gfx.convert ? vc->gfx.convert : vc->gfx.ds->image;
    fbw = pixman_image_get_width(image);
    fbh = pixman_image_get_height(image);

    gd4_update_scale(vc, width, height, fbw, fbh);

    ww_surface = fbw * vc->gfx.scale_x;
    wh_surface = fbh * vc->gfx.scale_y;

    wx_offset = wy_offset = 0;
    if (width > ww_surface) {
        wx_offset = (width - ww_surface) / 2;
    }
    if (height > wh_surface) {
        wy_offset = (height - wh_surface) / 2;
    }

    cairo_rectangle(cr, 0, 0, width, height);
    cairo_rectangle(cr, wx_offset + ww_surface, wy_offset,
                    -1 * ww_surface, wh_surface);
    cairo_fill(cr);

    {
        cairo_surface_t *surf;

        surf = cairo_image_surface_create_for_data(
            (unsigned char *)pixman_image_get_data(image),
            CAIRO_FORMAT_RGB24,
            pixman_image_get_width(image),
            pixman_image_get_height(image),
            pixman_image_get_stride(image));

        cairo_scale(cr, vc->gfx.scale_x, vc->gfx.scale_y);
        cairo_set_source_surface(cr,
                                 surf,
                                 wx_offset / vc->gfx.scale_x,
                                 wy_offset / vc->gfx.scale_y);
        cairo_paint(cr);
        cairo_surface_destroy(surf);
    }
}

#if defined(CONFIG_OPENGL)

static gboolean gd4_render_event(GtkGLArea *area, GdkGLContext *context,
                                  void *opaque)
{
    VirtualConsole4 *vc = opaque;

    if (vc->gfx.gls) {
        gd4_gl_area_draw(vc);
    }
    return TRUE;
}

static void gd4_gl_resize_event(GtkGLArea *area,
                                 gint width, gint height, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    double pw = width, ph = height;
    double sx = vc->gfx.scale_x, sy = vc->gfx.scale_y;
    GdkSurface *surface = gtk_native_get_surface(
        gtk_widget_get_native(GTK_WIDGET(area)));
    const int gs = surface ? gdk_surface_get_scale_factor(surface) : 1;

    if (!vc->s->free_scale && !vc->s->full_screen) {
        pw /= sx;
        ph /= sy;
    }

    gd4_set_ui_size(vc, pw / gs, ph / gs);
}

#endif

/** DisplayState Callbacks **/

static void gd4_update(DisplayChangeListener *dcl,
                        int fbx, int fby, int fbw, int fbh)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);

    if (!gtk_widget_get_realized(vc->gfx.drawing_area)) {
        return;
    }

    if (vc->gfx.convert) {
        pixman_image_composite(PIXMAN_OP_SRC, vc->gfx.ds->image,
                               NULL, vc->gfx.convert,
                               fbx, fby, 0, 0, fbx, fby, fbw, fbh);
    }

    gtk_widget_queue_draw(vc->gfx.drawing_area);
}

static void gd4_refresh(DisplayChangeListener *dcl)
{
    graphic_hw_update(dcl->con);
}

static void gd4_mouse_set(DisplayChangeListener *dcl,
                           int x, int y, bool visible)
{
    /* GTK4 pointer warping is not supported on Wayland */
}

static void gd4_cursor_define(DisplayChangeListener *dcl,
                               QEMUCursor *c)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);
    GdkTexture *texture;
    GdkCursor *cursor;
    GBytes *bytes;

    if (!gtk_widget_get_realized(vc->gfx.drawing_area)) {
        return;
    }

    bytes = g_bytes_new(c->data, c->width * c->height * 4);
    texture = gdk_memory_texture_new(c->width, c->height,
                                     GDK_MEMORY_B8G8R8A8_PREMULTIPLIED,
                                     bytes, c->width * 4);
    g_bytes_unref(bytes);

    cursor = gdk_cursor_new_from_texture(texture, c->hot_x, c->hot_y, NULL);
    gtk_widget_set_cursor(vc->gfx.drawing_area, cursor);
    g_object_unref(cursor);
    g_object_unref(texture);
}

static void gd4_switch(DisplayChangeListener *dcl,
                        DisplaySurface *surface)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);
    bool resized = true;

    if (vc->gfx.convert) {
        pixman_image_unref(vc->gfx.convert);
        vc->gfx.convert = NULL;
    }

    if (vc->gfx.ds &&
        surface_width(vc->gfx.ds) == surface_width(surface) &&
        surface_height(vc->gfx.ds) == surface_height(surface)) {
        resized = false;
    }
    vc->gfx.ds = surface;

    if (surface_format(surface) != PIXMAN_x8r8g8b8) {
        vc->gfx.convert = pixman_image_create_bits(PIXMAN_x8r8g8b8,
                                                   surface_width(surface),
                                                   surface_height(surface),
                                                   NULL, 0);
        pixman_image_composite(PIXMAN_OP_SRC, vc->gfx.ds->image,
                               NULL, vc->gfx.convert,
                               0, 0, 0, 0, 0, 0,
                               pixman_image_get_width(vc->gfx.convert),
                               pixman_image_get_height(vc->gfx.convert));
    }

    if (resized) {
        gd4_update_windowsize(vc);
    } else {
        gtk_widget_queue_draw(vc->gfx.drawing_area);
    }
}

static const DisplayChangeListenerOps dcl4_ops = {
    .dpy_name             = "gtk4",
    .dpy_gfx_update       = gd4_update,
    .dpy_gfx_switch       = gd4_switch,
    .dpy_gfx_check_format = qemu_pixman_check_format,
    .dpy_refresh          = gd4_refresh,
    .dpy_mouse_set        = gd4_mouse_set,
    .dpy_cursor_define    = gd4_cursor_define,
};

#if defined(CONFIG_OPENGL)

static bool gd4_has_dmabuf(DisplayChangeListener *dcl)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);

    if (gtk4_use_gl_area && !gtk_widget_get_realized(vc->gfx.drawing_area)) {
        return true;
    }

    return vc->gfx.has_dmabuf;
}

static void gd4_gl_release_dmabuf(DisplayChangeListener *dcl,
                                   QemuDmaBuf *dmabuf)
{
#ifdef CONFIG_GBM
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);

    egl_dmabuf_release_texture(dmabuf);
    if (vc->gfx.guest_fb.dmabuf == dmabuf) {
        vc->gfx.guest_fb.dmabuf = NULL;
    }
#endif
}

void gd4_hw_gl_flushed(void *vcon)
{
    VirtualConsole4 *vc = vcon;
    QemuDmaBuf *dmabuf = vc->gfx.guest_fb.dmabuf;
    int fence_fd;

    fence_fd = qemu_dmabuf_get_fence_fd(dmabuf);
    if (fence_fd >= 0) {
        qemu_set_fd_handler(fence_fd, NULL, NULL, NULL);
        close(fence_fd);
        qemu_dmabuf_set_fence_fd(dmabuf, -1);
        graphic_hw_gl_block(vc->gfx.dcl.con, false);
    }
}

static const DisplayChangeListenerOps dcl4_gl_area_ops = {
    .dpy_name             = "gtk4-gl",
    .dpy_gfx_update       = gd4_gl_area_update,
    .dpy_gfx_switch       = gd4_gl_area_switch,
    .dpy_gfx_check_format = console_gl_check_format,
    .dpy_refresh          = gd4_gl_area_refresh,
    .dpy_mouse_set        = gd4_mouse_set,
    .dpy_cursor_define    = gd4_cursor_define,

    .dpy_gl_scanout_texture  = gd4_gl_area_scanout_texture,
    .dpy_gl_scanout_disable  = gd4_gl_area_scanout_disable,
    .dpy_gl_update           = gd4_gl_area_scanout_flush,
    .dpy_gl_scanout_dmabuf   = gd4_gl_area_scanout_dmabuf,
    .dpy_gl_release_dmabuf   = gd4_gl_release_dmabuf,
    .dpy_has_dmabuf          = gd4_has_dmabuf,
};

static bool
gd4_gl_area_is_compatible_dcl(DisplayGLCtx *dgc,
                              DisplayChangeListener *dcl)
{
    return dcl->ops == &dcl4_gl_area_ops
#if defined(CONFIG_GBM)
        || dcl->ops == &dcl4_dmabuf_ops
#endif
        ;
}

static const DisplayGLCtxOps gl4_area_ctx_ops = {
    .dpy_gl_ctx_is_compatible_dcl = gd4_gl_area_is_compatible_dcl,
    .dpy_gl_ctx_create       = gd4_gl_area_create_context,
    .dpy_gl_ctx_destroy      = gd4_gl_area_destroy_context,
    .dpy_gl_ctx_make_current = gd4_gl_area_make_current,
};

#endif /* CONFIG_OPENGL */

/** QEMU Events **/

static void gd4_change_runstate(void *opaque, bool running, RunState state)
{
    Gtk4DisplayState *s = opaque;
    gd4_update_caption(s);
}

static void gd4_mouse_mode_change(Notifier *notify, void *data)
{
    Gtk4DisplayState *s;
    int i;

    s = container_of(notify, Gtk4DisplayState, mouse_mode_notifier);
    if (s->ptr_owner && qemu_input_is_absolute(s->ptr_owner->gfx.dcl.con)) {
        s->ptr_owner = NULL;
    }
    for (i = 0; i < s->nb_vcs; i++) {
        VirtualConsole4 *vc = &s->vc[i];
        gd4_update_cursor(vc);
    }
}

/** GTK4 Input **/

static int gd4_map_keycode(int scancode)
{
    if (!keycode_map) {
        return 0;
    }
    if (scancode > (int)keycode_maplen) {
        return 0;
    }
    return keycode_map[scancode];
}

static void gd4_release_modifiers(Gtk4DisplayState *s)
{
    VirtualConsole4 *vc = s->kbd_owner;
    if (vc && vc->gfx.kbd) {
        qkbd_state_lift_all_keys(vc->gfx.kbd);
    }
}

static gboolean gd4_grab_on_hover(Gtk4DisplayState *s)
{
    return s->grab_on_hover_action &&
        g_variant_get_boolean(
            g_action_get_state(G_ACTION(s->grab_on_hover_action)));
}

static void gd4_grab_update(VirtualConsole4 *vc, bool kbd, bool ptr)
{
    GdkSurface *surface = gtk_native_get_surface(
        gtk_widget_get_native(vc->gfx.drawing_area));
    if (!surface) {
        return;
    }

    GdkToplevel *toplevel = GDK_TOPLEVEL(surface);
    if (kbd || ptr) {
        gdk_toplevel_inhibit_system_shortcuts(toplevel, NULL);
    } else {
        gdk_toplevel_restore_system_shortcuts(toplevel);
    }

    if (ptr) {
        gtk_widget_set_cursor(vc->gfx.drawing_area, vc->s->null_cursor);
    } else {
        gtk_widget_set_cursor(vc->gfx.drawing_area, NULL);
    }
}

static void gd4_grab_keyboard(VirtualConsole4 *vc, const char *reason)
{
    if (vc->s->kbd_owner) {
        if (vc->s->kbd_owner == vc) {
            return;
        } else {
            gd4_grab_update(vc->s->kbd_owner,
                            false, vc->s->ptr_owner == vc->s->kbd_owner);
            vc->s->kbd_owner = NULL;
        }
    }

    gd4_grab_update(vc, true, vc->s->ptr_owner == vc);
    vc->s->kbd_owner = vc;
    gd4_update_caption(vc->s);
}

static void gd4_ungrab_keyboard(Gtk4DisplayState *s)
{
    VirtualConsole4 *vc = s->kbd_owner;
    if (!vc) {
        return;
    }
    s->kbd_owner = NULL;

    gd4_grab_update(vc, false, s->ptr_owner == vc);
    gd4_update_caption(s);
}

static void gd4_grab_pointer(VirtualConsole4 *vc, const char *reason)
{
    if (vc->s->ptr_owner) {
        if (vc->s->ptr_owner == vc) {
            return;
        } else {
            gd4_grab_update(vc->s->ptr_owner,
                            vc->s->kbd_owner == vc->s->ptr_owner, false);
            vc->s->ptr_owner = NULL;
        }
    }

    gd4_grab_update(vc, vc->s->kbd_owner == vc, true);
    vc->s->ptr_owner = vc;
    gd4_update_caption(vc->s);
}

static void gd4_ungrab_pointer(Gtk4DisplayState *s)
{
    VirtualConsole4 *vc = s->ptr_owner;
    if (!vc) {
        return;
    }
    s->ptr_owner = NULL;

    gd4_grab_update(vc, s->kbd_owner == vc, false);
    gd4_update_caption(s);
}

static gboolean G_GNUC_UNUSED gd4_is_grab_active(Gtk4DisplayState *s)
{
    return s->grab_action &&
        g_variant_get_boolean(
            g_action_get_state(G_ACTION(s->grab_action)));
}

static gboolean gd4_key_pressed(GtkEventControllerKey *ctrl, guint keyval,
                                 guint keycode, GdkModifierType state,
                                 gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    int qcode;

    if (keyval == GDK_KEY_Pause) {
        qkbd_state_key_event(vc->gfx.kbd, Q_KEY_CODE_PAUSE, true);
        return TRUE;
    }

    qcode = gd4_map_keycode(keycode);
    qkbd_state_key_event(vc->gfx.kbd, qcode, true);
    return TRUE;
}

static void gd4_key_released(GtkEventControllerKey *ctrl, guint keyval,
                              guint keycode, GdkModifierType state,
                              gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    int qcode;

    if (keyval == GDK_KEY_Pause) {
        qkbd_state_key_event(vc->gfx.kbd, Q_KEY_CODE_PAUSE, false);
        return;
    }

    qcode = gd4_map_keycode(keycode);
    qkbd_state_key_event(vc->gfx.kbd, qcode, false);
}

static void gd4_motion(GtkEventControllerMotion *ctrl,
                        double x, double y, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    Gtk4DisplayState *s = vc->s;
    int fbx, fby;
    int wx_offset, wy_offset;
    int wh_surface, ww_surface;
    int ww_widget, wh_widget;

    if (!vc->gfx.ds) {
        return;
    }

    ww_surface = surface_width(vc->gfx.ds) * vc->gfx.scale_x;
    wh_surface = surface_height(vc->gfx.ds) * vc->gfx.scale_y;
    ww_widget = gtk_widget_get_width(vc->gfx.drawing_area);
    wh_widget = gtk_widget_get_height(vc->gfx.drawing_area);

    wx_offset = wy_offset = 0;
    if (ww_widget > ww_surface) {
        wx_offset = (ww_widget - ww_surface) / 2;
    }
    if (wh_widget > wh_surface) {
        wy_offset = (wh_widget - wh_surface) / 2;
    }

    fbx = (x - wx_offset) / vc->gfx.scale_x;
    fby = (y - wy_offset) / vc->gfx.scale_y;

    if (qemu_input_is_absolute(vc->gfx.dcl.con)) {
        if (fbx < 0 || fby < 0 ||
            fbx >= surface_width(vc->gfx.ds) ||
            fby >= surface_height(vc->gfx.ds)) {
            return;
        }
        qemu_input_queue_abs(vc->gfx.dcl.con, INPUT_AXIS_X, fbx,
                             0, surface_width(vc->gfx.ds));
        qemu_input_queue_abs(vc->gfx.dcl.con, INPUT_AXIS_Y, fby,
                             0, surface_height(vc->gfx.ds));
        qemu_input_event_sync();
    } else if (s->last_set && s->ptr_owner == vc) {
        qemu_input_queue_rel(vc->gfx.dcl.con, INPUT_AXIS_X,
                             fbx - s->last_x);
        qemu_input_queue_rel(vc->gfx.dcl.con, INPUT_AXIS_Y,
                             fby - s->last_y);
        qemu_input_event_sync();
    }
    s->last_x = fbx;
    s->last_y = fby;
    s->last_set = TRUE;
}

static void gd4_motion_enter(GtkEventControllerMotion *ctrl,
                              double x, double y, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    Gtk4DisplayState *s = vc->s;

    if (gd4_grab_on_hover(s)) {
        gd4_grab_keyboard(vc, "grab-on-hover");
    }
}

static void gd4_motion_leave(GtkEventControllerMotion *ctrl,
                              gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    Gtk4DisplayState *s = vc->s;

    if (gd4_grab_on_hover(s)) {
        gd4_ungrab_keyboard(s);
    }
}

static void gd4_button_pressed(GtkGestureClick *gesture, int n_press,
                                double x, double y, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    Gtk4DisplayState *s = vc->s;
    guint button = gtk_gesture_single_get_current_button(
        GTK_GESTURE_SINGLE(gesture));
    InputButton btn;

    if (button == 1 && !qemu_input_is_absolute(vc->gfx.dcl.con) &&
        s->ptr_owner != vc) {
        gd4_grab_pointer(vc, "relative-mode-click");
        return;
    }

    if (button == 1) {
        btn = INPUT_BUTTON_LEFT;
    } else if (button == 2) {
        btn = INPUT_BUTTON_MIDDLE;
    } else if (button == 3) {
        btn = INPUT_BUTTON_RIGHT;
    } else if (button == 8) {
        btn = INPUT_BUTTON_SIDE;
    } else if (button == 9) {
        btn = INPUT_BUTTON_EXTRA;
    } else {
        return;
    }

    qemu_input_queue_btn(vc->gfx.dcl.con, btn, true);
    qemu_input_event_sync();
}

static void gd4_button_released(GtkGestureClick *gesture, int n_press,
                                 double x, double y, gpointer opaque)
{
    guint button = gtk_gesture_single_get_current_button(
        GTK_GESTURE_SINGLE(gesture));
    VirtualConsole4 *vc = opaque;
    InputButton btn;

    if (button == 1) {
        btn = INPUT_BUTTON_LEFT;
    } else if (button == 2) {
        btn = INPUT_BUTTON_MIDDLE;
    } else if (button == 3) {
        btn = INPUT_BUTTON_RIGHT;
    } else if (button == 8) {
        btn = INPUT_BUTTON_SIDE;
    } else if (button == 9) {
        btn = INPUT_BUTTON_EXTRA;
    } else {
        return;
    }

    qemu_input_queue_btn(vc->gfx.dcl.con, btn, false);
    qemu_input_event_sync();
}

static gboolean gd4_scroll(GtkEventControllerScroll *ctrl,
                            double dx, double dy, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    InputButton btn;

    if (dy > 0) {
        btn = INPUT_BUTTON_WHEEL_DOWN;
    } else if (dy < 0) {
        btn = INPUT_BUTTON_WHEEL_UP;
    } else if (dx > 0) {
        btn = INPUT_BUTTON_WHEEL_RIGHT;
    } else if (dx < 0) {
        btn = INPUT_BUTTON_WHEEL_LEFT;
    } else {
        return FALSE;
    }

    qemu_input_queue_btn(vc->gfx.dcl.con, btn, true);
    qemu_input_event_sync();
    qemu_input_queue_btn(vc->gfx.dcl.con, btn, false);
    qemu_input_event_sync();
    return TRUE;
}

static void gd4_focus_enter(GtkEventControllerFocus *ctrl, gpointer opaque)
{
    (void)opaque;
}

static void gd4_focus_leave(GtkEventControllerFocus *ctrl, gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    gd4_release_modifiers(vc->s);
}

static void gd4_resize(GtkDrawingArea *area, gint width, gint height,
                        gpointer opaque)
{
    VirtualConsole4 *vc = opaque;
    gd4_set_ui_size(vc, width, height);
}

static void gd4_setup_input_controllers(VirtualConsole4 *vc)
{
    GtkWidget *da = vc->gfx.drawing_area;
    GtkEventController *ctrl;
    GtkGesture *gesture;

    /* Keyboard */
    ctrl = gtk_event_controller_key_new();
    g_signal_connect(ctrl, "key-pressed",
                     G_CALLBACK(gd4_key_pressed), vc);
    g_signal_connect(ctrl, "key-released",
                     G_CALLBACK(gd4_key_released), vc);
    gtk_widget_add_controller(da, ctrl);

    /* Motion (also handles enter/leave) */
    ctrl = gtk_event_controller_motion_new();
    g_signal_connect(ctrl, "motion", G_CALLBACK(gd4_motion), vc);
    g_signal_connect(ctrl, "enter", G_CALLBACK(gd4_motion_enter), vc);
    g_signal_connect(ctrl, "leave", G_CALLBACK(gd4_motion_leave), vc);
    gtk_widget_add_controller(da, ctrl);

    /* Mouse buttons — allow all buttons */
    gesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), 0);
    g_signal_connect(gesture, "pressed",
                     G_CALLBACK(gd4_button_pressed), vc);
    g_signal_connect(gesture, "released",
                     G_CALLBACK(gd4_button_released), vc);
    gtk_widget_add_controller(da, GTK_EVENT_CONTROLLER(gesture));

    /* Scroll */
    ctrl = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES |
        GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
    g_signal_connect(ctrl, "scroll", G_CALLBACK(gd4_scroll), vc);
    gtk_widget_add_controller(da, ctrl);

    /* Focus */
    ctrl = gtk_event_controller_focus_new();
    g_signal_connect(ctrl, "enter", G_CALLBACK(gd4_focus_enter), vc);
    g_signal_connect(ctrl, "leave", G_CALLBACK(gd4_focus_leave), vc);
    gtk_widget_add_controller(da, ctrl);

    /* Resize (for non-GL drawing areas) */
    if (GTK_IS_DRAWING_AREA(da) && !GTK_IS_GL_AREA(da)) {
        g_signal_connect(da, "resize", G_CALLBACK(gd4_resize), vc);
    }
}

/** Keycode mapping **/

static const guint16 *gd4_get_keymap(size_t *maplen)
{
    GdkDisplay *dpy = gdk_display_get_default();

#ifdef GDK_WINDOWING_X11
    if (GDK_IS_X11_DISPLAY(dpy)) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
        return qemu_xkeymap_mapping_table(
            gdk_x11_display_get_xdisplay(dpy), maplen);
#pragma GCC diagnostic pop
    }
#endif

#ifdef GDK_WINDOWING_WAYLAND
    if (GDK_IS_WAYLAND_DISPLAY(dpy)) {
        *maplen = qemu_input_map_xorgevdev_to_qcode_len;
        return qemu_input_map_xorgevdev_to_qcode;
    }
#endif

    return NULL;
}

/** Window Menu Actions **/

static void gd4_action_pause(GSimpleAction *action, GVariant *param,
                              gpointer opaque)
{
    Gtk4DisplayState *s = opaque;

    if (s->external_pause_update) {
        return;
    }
    if (runstate_is_running()) {
        qmp_stop(NULL);
    } else {
        qmp_cont(NULL);
    }
}

static void gd4_action_reset(GSimpleAction *action, GVariant *param,
                              gpointer opaque)
{
    qmp_system_reset(NULL);
}

static void gd4_action_powerdown(GSimpleAction *action, GVariant *param,
                                  gpointer opaque)
{
    qmp_system_powerdown(NULL);
}

static void gd4_action_quit(GSimpleAction *action, GVariant *param,
                             gpointer opaque)
{
    qmp_quit(NULL);
}

static void gd4_action_fullscreen(GSimpleAction *action, GVariant *param,
                                   gpointer opaque)
{
    Gtk4DisplayState *s = opaque;

    if (!s->full_screen) {
        gtk_window_fullscreen(GTK_WINDOW(s->window));
        s->full_screen = TRUE;
    } else {
        gtk_window_unfullscreen(GTK_WINDOW(s->window));
        s->full_screen = FALSE;
    }
}

static void gd4_action_zoom_in(GSimpleAction *action, GVariant *param,
                                gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    VirtualConsole4 *vc = gd4_vc_find_current(s);
    if (!vc) {
        return;
    }

    vc->gfx.scale_x += VC_SCALE_STEP;
    vc->gfx.scale_y += VC_SCALE_STEP;
    gd4_update_windowsize(vc);
}

static void gd4_action_zoom_out(GSimpleAction *action, GVariant *param,
                                 gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    VirtualConsole4 *vc = gd4_vc_find_current(s);
    if (!vc) {
        return;
    }

    vc->gfx.scale_x -= VC_SCALE_STEP;
    vc->gfx.scale_y -= VC_SCALE_STEP;
    vc->gfx.scale_x = MAX(vc->gfx.scale_x, VC_SCALE_MIN);
    vc->gfx.scale_y = MAX(vc->gfx.scale_y, VC_SCALE_MIN);
    gd4_update_windowsize(vc);
}

static void gd4_action_zoom_fixed(GSimpleAction *action, GVariant *param,
                                   gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    VirtualConsole4 *vc = gd4_vc_find_current(s);
    if (!vc) {
        return;
    }

    vc->gfx.scale_x = vc->gfx.preferred_scale;
    vc->gfx.scale_y = vc->gfx.preferred_scale;
    gd4_update_windowsize(vc);
}

static void gd4_action_zoom_fit(GSimpleAction *action, GVariant *state,
                                 gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    VirtualConsole4 *vc = gd4_vc_find_current(s);
    gboolean val = g_variant_get_boolean(state);

    g_simple_action_set_state(action, state);

    if (val) {
        s->free_scale = TRUE;
    } else {
        s->free_scale = FALSE;
        if (vc) {
            vc->gfx.scale_x = vc->gfx.preferred_scale;
            vc->gfx.scale_y = vc->gfx.preferred_scale;
        }
    }
    if (vc) {
        gd4_update_windowsize(vc);
        gtk_widget_queue_draw(vc->gfx.drawing_area);
    }
}

static void gd4_action_grab_input(GSimpleAction *action, GVariant *state,
                                   gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    VirtualConsole4 *vc = gd4_vc_find_current(s);

    g_simple_action_set_state(action, state);
    gboolean val = g_variant_get_boolean(state);

    if (!vc || vc->type != GD4_VC_GFX) {
        return;
    }

    if (val) {
        gd4_grab_keyboard(vc, "user-request-main-window");
        gd4_grab_pointer(vc, "user-request-main-window");
    } else {
        gd4_ungrab_keyboard(s);
        gd4_ungrab_pointer(s);
    }
    gd4_update_cursor(vc);
}

static void gd4_action_show_tabs(GSimpleAction *action, GVariant *state,
                                  gpointer opaque)
{
    Gtk4DisplayState *s = opaque;

    g_simple_action_set_state(action, state);
    gboolean val = g_variant_get_boolean(state);
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(s->notebook), val);
}

static void gd4_action_show_menubar(GSimpleAction *action, GVariant *state,
                                     gpointer opaque)
{
    Gtk4DisplayState *s = opaque;

    g_simple_action_set_state(action, state);
    gboolean val = g_variant_get_boolean(state);
    gtk_widget_set_visible(s->machine_btn, val);
    gtk_widget_set_visible(s->view_btn, val);
}

static void gd4_change_page(GtkNotebook *nb, GtkWidget *child, guint page,
                             gpointer data)
{
    Gtk4DisplayState *s = data;
    VirtualConsole4 *vc;

    if (!gtk_widget_get_realized(s->notebook)) {
        return;
    }

    vc = gd4_vc_find_by_page(s, page);
    if (!vc) {
        return;
    }

    gtk_widget_grab_focus(vc->focus);
    gd4_update_windowsize(vc);
    gd4_update_cursor(vc);
}

static void gd4_action_switch_vc(GSimpleAction *action, GVariant *param,
                                  gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    const char *name = g_action_get_name(G_ACTION(action));
    int idx = name[strlen("switch-vc")] - '0';

    if (idx >= 0 && idx < s->nb_vcs) {
        gtk_notebook_set_current_page(GTK_NOTEBOOK(s->notebook), idx);
    }
}

/** Console initialization **/

static bool gd4_scale_valid(double scale)
{
    return scale >= VC_SCALE_MIN && scale <= VC_SCALE_MAX;
}

static void gd4_vc_gfx_init(Gtk4DisplayState *s, VirtualConsole4 *vc,
                              QemuConsole *con, int idx)
{
    bool zoom_to_fit = false;
    int i;

    vc->label = qemu_console_get_label(con);
    vc->s = s;
    vc->gfx.preferred_scale = 1.0;
    if (s->opts->u.gtk.has_scale) {
        if (gd4_scale_valid(s->opts->u.gtk.scale)) {
            vc->gfx.preferred_scale = s->opts->u.gtk.scale;
        } else {
            error_report("Invalid scale value %lf given, being ignored",
                         s->opts->u.gtk.scale);
            s->opts->u.gtk.has_scale = false;
        }
    }
    vc->gfx.scale_x = vc->gfx.preferred_scale;
    vc->gfx.scale_y = vc->gfx.preferred_scale;

#if defined(CONFIG_OPENGL)
    if (display_opengl) {
        if (gtk4_use_gl_area) {
            vc->gfx.drawing_area = gtk_gl_area_new();
#if defined(CONFIG_GBM)
            vc->gfx.dcl.ops = &dcl4_dmabuf_ops;
#else
            vc->gfx.dcl.ops = &dcl4_gl_area_ops;
#endif
            vc->gfx.dgc.ops = &gl4_area_ctx_ops;
        } else {
            vc->gfx.drawing_area = gtk_drawing_area_new();
            vc->gfx.dcl.ops = &dcl4_ops;
        }
    } else
#endif
    {
        vc->gfx.drawing_area = gtk_drawing_area_new();
        vc->gfx.dcl.ops = &dcl4_ops;
    }

    gtk_widget_set_focusable(vc->gfx.drawing_area, TRUE);

#if defined(CONFIG_OPENGL)
    if (display_opengl && gtk4_use_gl_area) {
        g_signal_connect(vc->gfx.drawing_area, "render",
                         G_CALLBACK(gd4_render_event), vc);
        g_signal_connect(vc->gfx.drawing_area, "resize",
                         G_CALLBACK(gd4_gl_resize_event), vc);
    } else
#endif
    {
        gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(vc->gfx.drawing_area),
            (GtkDrawingAreaDrawFunc)gd4_draw_func, vc, NULL);
    }

    vc->type = GD4_VC_GFX;
    vc->focus = vc->gfx.drawing_area;

#if defined(CONFIG_OPENGL) && defined(CONFIG_GBM)
    if (display_opengl) {
        GtkWidget *overlay = gtk_overlay_new();
        gtk_overlay_set_child(GTK_OVERLAY(overlay), vc->gfx.drawing_area);

        gd4_dmabuf_init_offload(vc);
        vc->gfx.has_dmabuf = true;

        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), vc->gfx.offload);
        gtk_widget_set_visible(vc->gfx.offload, FALSE);

        vc->tab_item = overlay;
    } else
#endif
    {
        vc->tab_item = vc->gfx.drawing_area;
    }
    gtk_notebook_append_page(GTK_NOTEBOOK(s->notebook),
                             vc->tab_item, gtk_label_new(vc->label));

    vc->gfx.kbd = qkbd_state_init(con);
    vc->gfx.dcl.con = con;

    if (display_opengl) {
        qemu_console_set_display_gl_ctx(con, &vc->gfx.dgc);
    }
    register_displaychangelistener(&vc->gfx.dcl);

    gd4_setup_input_controllers(vc);

    if (idx < 10) {
        char action_name[32];
        snprintf(action_name, sizeof(action_name), "display.switch-vc%d", idx);
        gd4_add_shortcut(s->window, GDK_KEY_1 + idx, HOTKEY_MODIFIERS,
                          action_name);
    }

    if (dpy_ui_info_supported(vc->gfx.dcl.con)) {
        zoom_to_fit = true;
    }
    if (s->opts->u.gtk.has_zoom_to_fit) {
        zoom_to_fit = s->opts->u.gtk.zoom_to_fit;
    }
    if (zoom_to_fit) {
        s->free_scale = true;
        if (s->zoom_fit_action) {
            g_simple_action_set_state(s->zoom_fit_action,
                                      g_variant_new_boolean(TRUE));
        }
    }

    s->keep_aspect_ratio = true;
    if (s->opts->u.gtk.has_keep_aspect_ratio) {
        s->keep_aspect_ratio = s->opts->u.gtk.keep_aspect_ratio;
    }

    for (i = 0; i < INPUT_EVENT_SLOTS_MAX; i++) {
        struct touch_slot *slot = &touch_slots[i];
        slot->tracking_id = -1;
    }
}

/** Menu creation **/

static void gd4_create_menus(Gtk4DisplayState *s)
{
    GSimpleActionGroup *actions;

    static const GActionEntry entries[] = {
        { "pause",      gd4_action_pause, NULL, "false", NULL },
        { "reset",      gd4_action_reset },
        { "powerdown",  gd4_action_powerdown },
        { "quit",       gd4_action_quit },
        { "fullscreen", gd4_action_fullscreen },
        { "zoom-in",    gd4_action_zoom_in },
        { "zoom-out",   gd4_action_zoom_out },
        { "zoom-fixed", gd4_action_zoom_fixed },
        { "zoom-fit",   NULL, NULL, "false", gd4_action_zoom_fit },
        { "grab-input",     NULL, NULL, "false", gd4_action_grab_input },
        { "grab-on-hover",  NULL, NULL, "false", NULL },
        { "show-tabs",  NULL, NULL, "false", gd4_action_show_tabs },
        { "show-menubar", NULL, NULL, "true", gd4_action_show_menubar },
    };

    actions = g_simple_action_group_new();
    g_action_map_add_action_entries(G_ACTION_MAP(actions), entries,
                                    G_N_ELEMENTS(entries), s);
    gtk_widget_insert_action_group(s->window, "display", G_ACTION_GROUP(actions));

    s->pause_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "pause"));
    s->zoom_fit_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "zoom-fit"));
    s->grab_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "grab-input"));
    s->grab_on_hover_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "grab-on-hover"));
    s->show_tabs_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "show-tabs"));
    s->show_menubar_action = G_SIMPLE_ACTION(
        g_action_map_lookup_action(G_ACTION_MAP(actions), "show-menubar"));

    /* Machine menu */
    s->machine_menu = g_menu_new();
    g_menu_append(s->machine_menu, _("_Pause"), "display.pause");
    g_menu_append(s->machine_menu, _("_Reset"), "display.reset");
    g_menu_append(s->machine_menu, _("Power _Down"), "display.powerdown");
    g_menu_append(s->machine_menu, _("_Quit"), "display.quit");

    /* View menu */
    s->view_menu = g_menu_new();
    g_menu_append(s->view_menu, _("_Fullscreen"), "display.fullscreen");

    GMenu *zoom_section = g_menu_new();
    g_menu_append(zoom_section, _("Zoom _In"), "display.zoom-in");
    g_menu_append(zoom_section, _("Zoom _Out"), "display.zoom-out");
    g_menu_append(zoom_section, _("Best _Fit"), "display.zoom-fixed");
    g_menu_append(zoom_section, _("Zoom To _Fit"), "display.zoom-fit");
    g_menu_append_section(s->view_menu, NULL, G_MENU_MODEL(zoom_section));

    GMenu *grab_section = g_menu_new();
    g_menu_append(grab_section, _("_Grab Input"), "display.grab-input");
    g_menu_append(grab_section, _("Grab On _Hover"), "display.grab-on-hover");
    g_menu_append_section(s->view_menu, NULL, G_MENU_MODEL(grab_section));

    GMenu *tabs_section = g_menu_new();
    g_menu_append(tabs_section, _("Show _Tabs"), "display.show-tabs");
    g_menu_append_section(s->view_menu, NULL, G_MENU_MODEL(tabs_section));

    /* Header bar with popover menu buttons */
    s->header_bar = gtk_header_bar_new();

    s->machine_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(s->machine_btn),
                                  "system-shutdown-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(s->machine_btn),
                                   G_MENU_MODEL(s->machine_menu));

    s->view_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(s->view_btn),
                                  "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(s->view_btn),
                                   G_MENU_MODEL(s->view_menu));

    gtk_header_bar_pack_start(GTK_HEADER_BAR(s->header_bar), s->machine_btn);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(s->header_bar), s->view_btn);

    s->action_group = actions;

    g_object_unref(zoom_section);
    g_object_unref(grab_section);
    g_object_unref(tabs_section);
}

static void gd4_add_shortcut(GtkWidget *widget, guint keyval,
                              GdkModifierType mods, const char *action)
{
    GtkShortcut *shortcut;
    GtkShortcutTrigger *trigger;
    GtkShortcutAction *act;

    trigger = gtk_keyval_trigger_new(keyval, mods);
    act = gtk_named_action_new(action);
    shortcut = gtk_shortcut_new(trigger, act);

    GtkEventController *controller = gtk_shortcut_controller_new();
    gtk_shortcut_controller_set_scope(
        GTK_SHORTCUT_CONTROLLER(controller), GTK_SHORTCUT_SCOPE_GLOBAL);
    gtk_shortcut_controller_add_shortcut(
        GTK_SHORTCUT_CONTROLLER(controller), shortcut);
    gtk_widget_add_controller(widget, controller);
}

static void gd4_setup_shortcuts(Gtk4DisplayState *s)
{
    GtkWidget *win = s->window;

    gd4_add_shortcut(win, GDK_KEY_f, HOTKEY_MODIFIERS, "display.fullscreen");
    gd4_add_shortcut(win, GDK_KEY_plus, HOTKEY_MODIFIERS, "display.zoom-in");
    gd4_add_shortcut(win, GDK_KEY_equal, HOTKEY_MODIFIERS, "display.zoom-in");
    gd4_add_shortcut(win, GDK_KEY_minus, HOTKEY_MODIFIERS, "display.zoom-out");
    gd4_add_shortcut(win, GDK_KEY_0, HOTKEY_MODIFIERS, "display.zoom-fixed");
    gd4_add_shortcut(win, GDK_KEY_q, HOTKEY_MODIFIERS, "display.quit");
    gd4_add_shortcut(win, GDK_KEY_m, HOTKEY_MODIFIERS, "display.show-menubar");
    gd4_add_shortcut(win, GDK_KEY_g, HOTKEY_MODIFIERS, "display.grab-input");
}

/** Window close handler **/

static gboolean gd4_window_close(GtkWindow *window, gpointer opaque)
{
    Gtk4DisplayState *s = opaque;
    bool allow_close = true;

    if (s->opts->has_window_close && !s->opts->window_close) {
        allow_close = false;
    }

    if (allow_close) {
        qmp_quit(NULL);
    }

    return TRUE;
}

/** Main init **/

static gboolean gtkinit;

static void gtk4_display_init(DisplayState *ds, DisplayOptions *opts)
{
    Gtk4DisplayState *s;
    QemuConsole *con;
    int idx;

    if (!gtkinit) {
        fprintf(stderr, "gtk4 initialization failed\n");
        exit(1);
    }
    assert(opts->type == DISPLAY_TYPE_GTK);
    s = g_malloc0(sizeof(*s));
    s->opts = opts;

    g_set_prgname("qemu");

    s->window = gtk_window_new();
    s->vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    s->notebook = gtk_notebook_new();
    s->free_scale = FALSE;

    setlocale(LC_MESSAGES, "");
    setlocale(LC_CTYPE, "C.UTF-8");
    char *dir = get_relocated_path(CONFIG_QEMU_LOCALEDIR);
    bindtextdomain("qemu", dir);
    g_free(dir);
    bind_textdomain_codeset("qemu", "UTF-8");
    textdomain("qemu");

    if (s->opts->has_show_cursor && s->opts->show_cursor) {
        s->null_cursor = NULL;
    } else {
        s->null_cursor = gdk_cursor_new_from_name("none", NULL);
    }

    s->mouse_mode_notifier.notify = gd4_mouse_mode_change;
    qemu_add_mouse_mode_change_notifier(&s->mouse_mode_notifier);
    qemu_add_vm_change_state_handler(gd4_change_runstate, s);

    gd4_create_menus(s);
    gd4_setup_shortcuts(s);

    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(s->notebook), FALSE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(s->notebook), FALSE);

    /* Create console tabs and register per-VC switch actions */
    for (idx = 0;; idx++) {
        con = qemu_console_lookup_by_index(idx);
        if (!con) {
            break;
        }
        gd4_vc_gfx_init(s, &s->vc[idx], con, idx);
        s->nb_vcs++;

        if (idx < 10) {
            char action_name[32];
            snprintf(action_name, sizeof(action_name), "switch-vc%d", idx);
            GSimpleAction *swa = g_simple_action_new(action_name, NULL);
            g_signal_connect(swa, "activate",
                             G_CALLBACK(gd4_action_switch_vc), s);
            g_action_map_add_action(G_ACTION_MAP(s->action_group),
                                    G_ACTION(swa));
            g_object_unref(swa);
        }
    }

    g_signal_connect(s->notebook, "switch-page",
                     G_CALLBACK(gd4_change_page), s);

    gd4_update_caption(s);

    gtk_window_set_titlebar(GTK_WINDOW(s->window), s->header_bar);

    gtk_box_append(GTK_BOX(s->vbox), s->notebook);
    gtk_widget_set_vexpand(s->notebook, TRUE);

    gtk_window_set_child(GTK_WINDOW(s->window), s->vbox);

    g_signal_connect(s->window, "close-request",
                     G_CALLBACK(gd4_window_close), s);

    gtk_window_present(GTK_WINDOW(s->window));

    if (opts->u.gtk.has_show_menubar && !opts->u.gtk.show_menubar) {
        gtk_widget_set_visible(s->machine_btn, FALSE);
        gtk_widget_set_visible(s->view_btn, FALSE);
    }

    if (opts->has_full_screen && opts->full_screen) {
        gtk_window_fullscreen(GTK_WINDOW(s->window));
        s->full_screen = TRUE;
    }

    if (opts->u.gtk.has_show_tabs && opts->u.gtk.show_tabs) {
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(s->notebook), TRUE);
    }

#ifdef CONFIG_GTK_CLIPBOARD
    gd4_clipboard_init(s);
#endif

    qemu_main = NULL;
}

static void early_gtk4_display_init(DisplayOptions *opts)
{
    gtkinit = gtk_init_check();
    if (!gtkinit) {
        return;
    }

    assert(opts->type == DISPLAY_TYPE_GTK);
    if (opts->has_gl && opts->gl != DISPLAY_GL_MODE_OFF) {
#if defined(CONFIG_OPENGL)
        gtk4_use_gl_area = true;
        gtk4_gl_area_init();
#endif
    }

    keycode_map = gd4_get_keymap(&keycode_maplen);
}

static QemuDisplay qemu_display_gtk4 = {
    .type       = DISPLAY_TYPE_GTK,
    .early_init = early_gtk4_display_init,
    .init       = gtk4_display_init,
    .vc         = "vc",
};

static void register_gtk4(void)
{
    qemu_display_register(&qemu_display_gtk4);
}

type_init(register_gtk4);

#ifdef CONFIG_OPENGL
module_dep("ui-opengl");
#endif
