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

static void gd4_clipboard_notify(Notifier *notifier, void *data)
{
    /* TODO: implement clipboard sync for GTK4 GdkClipboard */
}

static void gd4_clipboard_request(QemuClipboardInfo *info,
                                   QemuClipboardType type)
{
    /* TODO: implement clipboard request for GTK4 GdkClipboard */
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
}
