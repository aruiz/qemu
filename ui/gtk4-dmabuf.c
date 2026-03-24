/*
 * GTK4 UI -- DMA-BUF zero-copy scanout via GtkGraphicsOffload
 *
 * Uses GdkDmabufTextureBuilder (GTK 4.14+) to wrap guest DMA-BUFs
 * as GdkTextures, displayed through a GtkPicture inside a
 * GtkGraphicsOffload widget. On Wayland compositors that support
 * direct scanout, this achieves true zero-copy presentation.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"

#include "ui/console.h"
#include "ui/gtk4.h"
#include "ui/dmabuf.h"

#ifdef CONFIG_GBM
#include <drm_fourcc.h>
#endif

typedef struct {
    QemuDmaBuf *dmabuf;
    int duped_fds[4];
    int num_fds;
} Gtk4DmabufTextureData;

static void gd4_dmabuf_texture_released(gpointer data)
{
    Gtk4DmabufTextureData *td = data;
    int i, fence_fd;

    for (i = 0; i < td->num_fds; i++) {
        if (td->duped_fds[i] >= 0) {
            close(td->duped_fds[i]);
        }
    }

    fence_fd = qemu_dmabuf_get_fence_fd(td->dmabuf);
    if (fence_fd >= 0) {
        close(fence_fd);
        qemu_dmabuf_set_fence_fd(td->dmabuf, -1);
    }

    g_free(td);
}

static GdkTexture *gd4_dmabuf_build_texture(VirtualConsole4 *vc,
                                              QemuDmaBuf *dmabuf)
{
#ifdef CONFIG_GBM
    GdkDmabufTextureBuilder *builder;
    GdkTexture *texture;
    GError *error = NULL;
    uint32_t width, height, fourcc, num_planes;
    uint64_t modifier;
    const int *fds;
    const uint32_t *strides, *offsets;
    int nfds, nstrides, noffsets;
    unsigned int i;
    GdkDisplay *display;

    width = qemu_dmabuf_get_width(dmabuf);
    height = qemu_dmabuf_get_height(dmabuf);
    fourcc = qemu_dmabuf_get_fourcc(dmabuf);
    modifier = qemu_dmabuf_get_modifier(dmabuf);
    num_planes = qemu_dmabuf_get_num_planes(dmabuf);
    fds = qemu_dmabuf_get_fds(dmabuf, &nfds);
    strides = qemu_dmabuf_get_strides(dmabuf, &nstrides);
    offsets = qemu_dmabuf_get_offsets(dmabuf, &noffsets);

    Gtk4DmabufTextureData *td;

    if (!fds || nfds == 0) {
        error_report("gtk4-dmabuf: no fds available");
        return NULL;
    }

    /*
     * udmabuf creates linear buffers but reports DRM_FORMAT_MOD_INVALID;
     * GDK rejects that, so map it to LINEAR.
     */
    if (modifier == DRM_FORMAT_MOD_INVALID) {
        modifier = DRM_FORMAT_MOD_LINEAR;
    }

    td = g_new0(Gtk4DmabufTextureData, 1);
    td->dmabuf = dmabuf;
    td->num_fds = MIN(num_planes, (unsigned)nfds);

    display = gtk_widget_get_display(vc->gfx.drawing_area);

    builder = gdk_dmabuf_texture_builder_new();
    gdk_dmabuf_texture_builder_set_display(builder, display);
    gdk_dmabuf_texture_builder_set_width(builder, width);
    gdk_dmabuf_texture_builder_set_height(builder, height);
    gdk_dmabuf_texture_builder_set_fourcc(builder, fourcc);
    gdk_dmabuf_texture_builder_set_modifier(builder, modifier);
    gdk_dmabuf_texture_builder_set_n_planes(builder, num_planes);

    for (i = 0; i < num_planes && (int)i < nfds; i++) {
        td->duped_fds[i] = dup(fds[i]);
        if (td->duped_fds[i] < 0) {
            error_report("gtk4-dmabuf: dup fd %d failed: %s",
                         fds[i], strerror(errno));
            for (int j = 0; j < (int)i; j++) {
                close(td->duped_fds[j]);
            }
            g_free(td);
            return NULL;
        }
        gdk_dmabuf_texture_builder_set_fd(builder, i, td->duped_fds[i]);
        if ((int)i < nstrides) {
            gdk_dmabuf_texture_builder_set_stride(builder, i, strides[i]);
        }
        if ((int)i < noffsets) {
            gdk_dmabuf_texture_builder_set_offset(builder, i, offsets[i]);
        }
    }

    texture = gdk_dmabuf_texture_builder_build(builder,
                                                gd4_dmabuf_texture_released,
                                                td,
                                                &error);
    g_object_unref(builder);

    if (!texture) {
        error_report("gtk4-dmabuf: failed to build texture: %s",
                     error ? error->message : "unknown");
        g_clear_error(&error);
        for (i = 0; i < (unsigned)td->num_fds; i++) {
            close(td->duped_fds[i]);
        }
        g_free(td);
        return NULL;
    }

    return texture;
#else
    return NULL;
#endif
}

void gd4_dmabuf_scanout(DisplayChangeListener *dcl, QemuDmaBuf *dmabuf)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);
    GdkTexture *texture;

    if (!dmabuf) {
        if (vc->gfx.picture) {
            gtk_picture_set_paintable(GTK_PICTURE(vc->gfx.picture), NULL);
        }
        if (vc->gfx.offload) {
            gtk_widget_set_visible(vc->gfx.offload, FALSE);
        }
        vc->gfx.scanout_mode = false;
        return;
    }

    texture = gd4_dmabuf_build_texture(vc, dmabuf);
    if (!texture) {
        return;
    }

    if (!vc->gfx.picture) {
        g_object_unref(texture);
        return;
    }

    gtk_picture_set_paintable(GTK_PICTURE(vc->gfx.picture),
                              GDK_PAINTABLE(texture));
    if (vc->gfx.offload) {
        gtk_widget_set_visible(vc->gfx.offload, TRUE);
    }
    vc->gfx.scanout_mode = true;

    g_object_unref(texture);
}

void gd4_dmabuf_scanout_flush(DisplayChangeListener *dcl,
                                uint32_t x, uint32_t y,
                                uint32_t w, uint32_t h)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);

    if (vc->gfx.picture) {
        gtk_widget_queue_draw(vc->gfx.picture);
    }
}

void gd4_dmabuf_scanout_disable(DisplayChangeListener *dcl)
{
    VirtualConsole4 *vc = container_of(dcl, VirtualConsole4, gfx.dcl);

    if (vc->gfx.picture) {
        gtk_picture_set_paintable(GTK_PICTURE(vc->gfx.picture), NULL);
    }
    if (vc->gfx.offload) {
        gtk_widget_set_visible(vc->gfx.offload, FALSE);
    }
    vc->gfx.scanout_mode = false;
}

static bool gd4_dmabuf_has_dmabuf(DisplayChangeListener *dcl)
{
    return true;
}

static void gd4_dmabuf_release(DisplayChangeListener *dcl,
                                QemuDmaBuf *dmabuf)
{
    /* Textures are cleaned up by their GDestroyNotify callback */
}

const DisplayChangeListenerOps dcl4_dmabuf_ops = {
    .dpy_name                = "gtk4-dmabuf",
    .dpy_gfx_update          = gd4_gl_area_update,
    .dpy_gfx_switch          = gd4_gl_area_switch,
    .dpy_gfx_check_format    = console_gl_check_format,
    .dpy_refresh             = gd4_gl_area_refresh,

    .dpy_gl_scanout_texture  = gd4_gl_area_scanout_texture,
    .dpy_gl_scanout_disable  = gd4_dmabuf_scanout_disable,
    .dpy_gl_update           = gd4_dmabuf_scanout_flush,
    .dpy_gl_scanout_dmabuf   = gd4_dmabuf_scanout,
    .dpy_gl_release_dmabuf   = gd4_dmabuf_release,
    .dpy_has_dmabuf          = gd4_dmabuf_has_dmabuf,
};

void gd4_dmabuf_init_offload(VirtualConsole4 *vc)
{
    vc->gfx.picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(vc->gfx.picture),
                                GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(vc->gfx.picture), TRUE);

    vc->gfx.offload = gtk_graphics_offload_new(vc->gfx.picture);
    gtk_graphics_offload_set_enabled(GTK_GRAPHICS_OFFLOAD(vc->gfx.offload),
                                     GTK_GRAPHICS_OFFLOAD_ENABLED);
    gtk_graphics_offload_set_black_background(
        GTK_GRAPHICS_OFFLOAD(vc->gfx.offload), TRUE);
}
