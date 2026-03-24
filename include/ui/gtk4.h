#ifndef UI_GTK4_H
#define UI_GTK4_H

#include <gtk/gtk.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#include <X11/XKBlib.h>
#endif

#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif

#include "ui/clipboard.h"
#include "ui/console.h"
#include "ui/kbd-state.h"
#if defined(CONFIG_OPENGL)
#include "ui/egl-helpers.h"
#include "ui/egl-context.h"
#endif
#ifdef CONFIG_VTE
#include "qemu/fifo8.h"
#endif

#define MAX_VCS 10

typedef struct Gtk4DisplayState Gtk4DisplayState;

typedef struct VirtualGfxConsole4 {
    GtkWidget *drawing_area;
    GtkWidget *picture;
    GtkWidget *offload;
    DisplayGLCtx dgc;
    DisplayChangeListener dcl;
    QKbdState *kbd;
    DisplaySurface *ds;
    pixman_image_t *convert;
    double preferred_scale;
    double scale_x;
    double scale_y;
#if defined(CONFIG_OPENGL)
    QemuGLShader *gls;
    EGLContext ectx;
    EGLSurface esurface;
    int glupdates;
    int x, y, w, h;
    egl_fb guest_fb;
    egl_fb win_fb;
    egl_fb cursor_fb;
    int cursor_x;
    int cursor_y;
    bool y0_top;
    bool scanout_mode;
    bool has_dmabuf;
#endif
} VirtualGfxConsole4;

#if defined(CONFIG_VTE)
typedef struct VirtualVteConsole4 {
    GtkWidget *box;
    GtkWidget *scrollbar;
    GtkWidget *terminal;
    Chardev *chr;
    Fifo8 out_fifo;
    bool echo;
} VirtualVteConsole4;
#endif

typedef enum VirtualConsoleType4 {
    GD4_VC_GFX,
    GD4_VC_VTE,
} VirtualConsoleType4;

typedef struct VirtualConsole4 {
    Gtk4DisplayState *s;
    char *label;
    GtkWidget *window;
    GtkWidget *tab_item;
    GtkWidget *focus;
    VirtualConsoleType4 type;
    union {
        VirtualGfxConsole4 gfx;
#if defined(CONFIG_VTE)
        VirtualVteConsole4 vte;
#endif
    };
} VirtualConsole4;

struct Gtk4DisplayState {
    GtkWidget *window;
    GtkWidget *header_bar;
    GtkWidget *machine_btn;
    GtkWidget *view_btn;

    GMenu *machine_menu;
    GMenu *view_menu;

    GSimpleAction *pause_action;
    GSimpleAction *zoom_fit_action;
    GSimpleAction *grab_action;
    GSimpleAction *grab_on_hover_action;
    GSimpleAction *show_tabs_action;
    GSimpleAction *show_menubar_action;

    GSimpleActionGroup *action_group;

    int nb_vcs;
    VirtualConsole4 vc[MAX_VCS];

    GtkWidget *vbox;
    GtkWidget *notebook;
    int button_mask;
    gboolean last_set;
    int last_x;
    int last_y;
    double grab_x_root;
    double grab_y_root;
    VirtualConsole4 *kbd_owner;
    VirtualConsole4 *ptr_owner;

    gboolean full_screen;

    GdkCursor *null_cursor;
    Notifier mouse_mode_notifier;
    gboolean free_scale;
    gboolean keep_aspect_ratio;

    bool external_pause_update;

    QemuClipboardPeer cbpeer;
    uint32_t cbpending[QEMU_CLIPBOARD_SELECTION__COUNT];
    GdkClipboard *gdkcb[QEMU_CLIPBOARD_SELECTION__COUNT];
    bool cbowner[QEMU_CLIPBOARD_SELECTION__COUNT];

    DisplayOptions *opts;
};

extern bool gtk4_use_gl_area;

/* ui/gtk4.c */
void gd4_update_windowsize(VirtualConsole4 *vc);
void gd4_update_monitor_refresh_rate(VirtualConsole4 *vc, GtkWidget *widget);
void gd4_hw_gl_flushed(void *vc);
void gd4_update_scale(VirtualConsole4 *vc, int ww, int wh, int fbw, int fbh);

/* ui/gtk4-gl-area.c */
void gd4_gl_area_draw(VirtualConsole4 *vc);
void gd4_gl_area_update(DisplayChangeListener *dcl,
                        int x, int y, int w, int h);
void gd4_gl_area_refresh(DisplayChangeListener *dcl);
void gd4_gl_area_switch(DisplayChangeListener *dcl,
                        DisplaySurface *surface);
QEMUGLContext gd4_gl_area_create_context(DisplayGLCtx *dgc,
                                         QEMUGLParams *params);
void gd4_gl_area_destroy_context(DisplayGLCtx *dgc,
                                 QEMUGLContext ctx);
void gd4_gl_area_scanout_dmabuf(DisplayChangeListener *dcl,
                                QemuDmaBuf *dmabuf);
void gd4_gl_area_scanout_texture(DisplayChangeListener *dcl,
                                 uint32_t backing_id,
                                 bool backing_y_0_top,
                                 uint32_t backing_width,
                                 uint32_t backing_height,
                                 uint32_t x, uint32_t y,
                                 uint32_t w, uint32_t h,
                                 void *d3d_tex2d);
void gd4_gl_area_scanout_disable(DisplayChangeListener *dcl);
void gd4_gl_area_scanout_flush(DisplayChangeListener *dcl,
                               uint32_t x, uint32_t y,
                               uint32_t w, uint32_t h);
void gtk4_gl_area_init(void);
int gd4_gl_area_make_current(DisplayGLCtx *dgc,
                             QEMUGLContext ctx);

/* ui/gtk4-clipboard.c */
void gd4_clipboard_init(Gtk4DisplayState *gd);

/* ui/gtk4-dmabuf.c */
extern const DisplayChangeListenerOps dcl4_dmabuf_ops;
void gd4_dmabuf_init_offload(VirtualConsole4 *vc);
void gd4_dmabuf_scanout(DisplayChangeListener *dcl, QemuDmaBuf *dmabuf);
void gd4_dmabuf_scanout_flush(DisplayChangeListener *dcl,
                               uint32_t x, uint32_t y,
                               uint32_t w, uint32_t h);
void gd4_dmabuf_scanout_disable(DisplayChangeListener *dcl);

#endif /* UI_GTK4_H */
