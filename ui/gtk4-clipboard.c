/*
 * GTK4 UI -- clipboard support
 *
 * Copyright (C) 2021 Gerd Hoffmann <kraxel@redhat.com>
 * GTK4 port: 2026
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

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"

#include "ui/gtk4.h"

static QemuClipboardSelection gd4_find_selection(Gtk4DisplayState *gd,
                                                  GdkClipboard *clipboard)
{
    QemuClipboardSelection s;

    for (s = 0; s < QEMU_CLIPBOARD_SELECTION__COUNT; s++) {
        if (gd->gdkcb[s] == clipboard) {
            return s;
        }
    }
    return QEMU_CLIPBOARD_SELECTION_CLIPBOARD;
}

static void gd4_clipboard_read_done(GObject *source_object,
                                     GAsyncResult *res,
                                     gpointer data)
{
    GdkClipboard *clipboard = GDK_CLIPBOARD(source_object);
    Gtk4DisplayState *gd = data;
    QemuClipboardSelection s = gd4_find_selection(gd, clipboard);
    QemuClipboardInfo *info;
    char *text;

    text = gdk_clipboard_read_text_finish(clipboard, res, NULL);
    if (!text) {
        return;
    }

    info = qemu_clipboard_info_new(&gd->cbpeer, s);
    info->types[QEMU_CLIPBOARD_TYPE_TEXT].available = true;
    qemu_clipboard_set_data(&gd->cbpeer, info, QEMU_CLIPBOARD_TYPE_TEXT,
                            strlen(text), text, true);
    qemu_clipboard_update(info);
    qemu_clipboard_info_unref(info);
    g_free(text);
}

static void gd4_clipboard_update_info(Gtk4DisplayState *gd,
                                       QemuClipboardInfo *info)
{
    QemuClipboardSelection s = info->selection;
    bool self_update = info->owner == &gd->cbpeer;

    if (info != qemu_clipboard_info(s)) {
        gd->cbpending[s] = 0;
        if (!self_update && gd->gdkcb[s]) {
            if (info->types[QEMU_CLIPBOARD_TYPE_TEXT].available) {
                GdkContentProvider *provider;

                provider = gdk_content_provider_new_typed(
                    G_TYPE_STRING, "");
                gd->cbowner[s] = true;
                gdk_clipboard_set_content(gd->gdkcb[s], provider);
                g_object_unref(provider);
            } else {
                gdk_clipboard_set_content(gd->gdkcb[s], NULL);
            }
        }
        return;
    }

    if (self_update) {
        return;
    }
}

static void gd4_clipboard_notify(Notifier *notifier, void *data)
{
    Gtk4DisplayState *gd =
        container_of(notifier, Gtk4DisplayState, cbpeer.notifier);
    QemuClipboardNotify *notify = data;

    switch (notify->type) {
    case QEMU_CLIPBOARD_UPDATE_INFO:
        gd4_clipboard_update_info(gd, notify->info);
        return;
    case QEMU_CLIPBOARD_RESET_SERIAL:
        return;
    }
}

static void gd4_clipboard_request(QemuClipboardInfo *info,
                                   QemuClipboardType type)
{
    Gtk4DisplayState *gd =
        container_of(info->owner, Gtk4DisplayState, cbpeer);

    switch (type) {
    case QEMU_CLIPBOARD_TYPE_TEXT:
        if (gd->gdkcb[info->selection]) {
            gdk_clipboard_read_text_async(gd->gdkcb[info->selection],
                                          NULL,
                                          gd4_clipboard_read_done, gd);
        }
        break;
    default:
        break;
    }
}

static void gd4_clipboard_changed(GdkClipboard *clipboard, gpointer data)
{
    Gtk4DisplayState *gd = data;
    QemuClipboardSelection s = gd4_find_selection(gd, clipboard);
    QemuClipboardInfo *info;
    GdkContentFormats *formats;

    if (gd->cbowner[s]) {
        gd->cbowner[s] = false;
        return;
    }

    formats = gdk_clipboard_get_formats(clipboard);
    if (gdk_content_formats_contain_gtype(formats, G_TYPE_STRING)) {
        info = qemu_clipboard_info_new(&gd->cbpeer, s);
        info->types[QEMU_CLIPBOARD_TYPE_TEXT].available = true;
        qemu_clipboard_update(info);
        qemu_clipboard_info_unref(info);
    } else {
        qemu_clipboard_peer_release(&gd->cbpeer, s);
    }
}

void gd4_clipboard_init(Gtk4DisplayState *gd)
{
    GdkDisplay *display = gdk_display_get_default();

    gd->cbpeer.name = "gtk4";
    gd->cbpeer.notifier.notify = gd4_clipboard_notify;
    gd->cbpeer.request = gd4_clipboard_request;
    qemu_clipboard_peer_register(&gd->cbpeer);

    gd->gdkcb[QEMU_CLIPBOARD_SELECTION_CLIPBOARD] =
        gdk_display_get_clipboard(display);
    gd->gdkcb[QEMU_CLIPBOARD_SELECTION_PRIMARY] =
        gdk_display_get_primary_clipboard(display);

    if (gd->gdkcb[QEMU_CLIPBOARD_SELECTION_CLIPBOARD]) {
        g_signal_connect(gd->gdkcb[QEMU_CLIPBOARD_SELECTION_CLIPBOARD],
                         "changed", G_CALLBACK(gd4_clipboard_changed), gd);
    }
    if (gd->gdkcb[QEMU_CLIPBOARD_SELECTION_PRIMARY]) {
        g_signal_connect(gd->gdkcb[QEMU_CLIPBOARD_SELECTION_PRIMARY],
                         "changed", G_CALLBACK(gd4_clipboard_changed), gd);
    }
}
