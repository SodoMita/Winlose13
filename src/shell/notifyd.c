// org.freedesktop.Notifications service on the session bus.
#include <dbus/dbus.h>
#include <stdio.h>
#include <string.h>

#include "shell.h"

#define NAME "org.freedesktop.Notifications"
#define PATH "/org/freedesktop/Notifications"

static DBusConnection *conn;

static const char *introspection =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node><interface name=\"org.freedesktop.Notifications\">"
    "<method name=\"Notify\">"
    "<arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"u\"/><arg direction=\"in\" type=\"s\"/>"
    "<arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"as\"/>"
    "<arg direction=\"in\" type=\"a{sv}\"/><arg direction=\"in\" type=\"i\"/>"
    "<arg direction=\"out\" type=\"u\"/></method>"
    "<method name=\"CloseNotification\"><arg direction=\"in\" type=\"u\"/></method>"
    "<method name=\"GetCapabilities\"><arg direction=\"out\" type=\"as\"/></method>"
    "<method name=\"GetServerInformation\"><arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/>"
    "<arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/></method>"
    "<signal name=\"NotificationClosed\"><arg type=\"u\"/><arg type=\"u\"/></signal>"
    "<signal name=\"ActionInvoked\"><arg type=\"u\"/><arg type=\"s\"/></signal>"
    "</interface></node>\n";

// Drop markup and decode the handful of entities notification bodies use.
static void plain(char *dst, size_t n, const char *src)
{
    size_t j = 0;
    for (const char *p = src; *p && j + 4 < n; p++) {
        if (*p == '<') {
            const char *end = strchr(p, '>');
            if (end) {
                p = end;
                continue;
            }
        }
        if (*p == '&') {
            static const struct { const char *e, *r; } map[] = {
                { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" },
            };
            bool hit = false;
            for (int i = 0; i < 5; i++)
                if (!strncmp(p, map[i].e, strlen(map[i].e))) {
                    dst[j++] = map[i].r[0];
                    p += strlen(map[i].e) - 1;
                    hit = true;
                    break;
                }
            if (hit) continue;
        }
        dst[j++] = *p;
    }
    dst[j] = 0;
}

static void send_and_unref(DBusMessage *m)
{
    if (!m) return;
    dbus_connection_send(conn, m, NULL);
    dbus_message_unref(m);
}

static void notify(DBusMessage *m)
{
    DBusMessageIter it, sub;
    const char *app = "", *icon = "", *summary = "", *body = "", *image = NULL, *entry = NULL;
    dbus_uint32_t replaces = 0;
    dbus_int32_t timeout = -1;
    bool has_default = false;
    int urgency = 1;

    if (!dbus_message_iter_init(m, &it) || strcmp(dbus_message_get_signature(m), "susssasa{sv}i")) {
        send_and_unref(dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad signature"));
        return;
    }
    dbus_message_iter_get_basic(&it, &app);
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &replaces);
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &icon);
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &summary);
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &body);
    dbus_message_iter_next(&it);

    dbus_message_iter_recurse(&it, &sub); // actions: key, label pairs
    for (int i = 0; dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRING; i++) {
        const char *s;
        dbus_message_iter_get_basic(&sub, &s);
        if (i % 2 == 0 && !strcmp(s, "default")) has_default = true;
        dbus_message_iter_next(&sub);
    }
    dbus_message_iter_next(&it);

    dbus_message_iter_recurse(&it, &sub); // hints
    while (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter kv, var;
        const char *key;
        dbus_message_iter_recurse(&sub, &kv);
        dbus_message_iter_get_basic(&kv, &key);
        dbus_message_iter_next(&kv);
        dbus_message_iter_recurse(&kv, &var);
        int type = dbus_message_iter_get_arg_type(&var);
        if (type == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&var, &v);
            if (!strcmp(key, "image-path") || !strcmp(key, "image_path")) image = v;
            if (!strcmp(key, "desktop-entry")) entry = v;
        } else if (type == DBUS_TYPE_BYTE && !strcmp(key, "urgency")) {
            unsigned char v;
            dbus_message_iter_get_basic(&var, &v);
            urgency = v;
        }
        dbus_message_iter_next(&sub);
    }
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &timeout);

    char clean_summary[160], clean_body[512];
    plain(clean_summary, sizeof clean_summary, summary);
    plain(clean_body, sizeof clean_body, body);
    const char *use_icon = image ? image : icon[0] ? icon : entry ? entry : "";
    dbus_uint32_t id = note_add(replaces, app[0] ? app : entry, use_icon, clean_summary, clean_body,
                                urgency >= 2 ? 0 : timeout, has_default, urgency >= 2);
    DBusMessage *reply = dbus_message_new_method_return(m);
    dbus_message_append_args(reply, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
    send_and_unref(reply);
}

static void handle(DBusMessage *m)
{
    if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL) return;
    if (dbus_message_is_method_call(m, NAME, "Notify")) {
        notify(m);
    } else if (dbus_message_is_method_call(m, NAME, "CloseNotification")) {
        dbus_uint32_t id = 0;
        dbus_message_get_args(m, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
        send_and_unref(dbus_message_new_method_return(m));
        note_remove(id, 3);
    } else if (dbus_message_is_method_call(m, NAME, "GetCapabilities")) {
        DBusMessage *reply = dbus_message_new_method_return(m);
        DBusMessageIter it, arr;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
        const char *caps[] = { "body", "actions", "persistence" };
        for (int i = 0; i < 3; i++) dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &caps[i]);
        dbus_message_iter_close_container(&it, &arr);
        send_and_unref(reply);
    } else if (dbus_message_is_method_call(m, NAME, "GetServerInformation")) {
        const char *name = "Winlose13", *vendor = "winlose13", *version = "1.0", *spec = "1.2";
        DBusMessage *reply = dbus_message_new_method_return(m);
        dbus_message_append_args(reply, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &vendor, DBUS_TYPE_STRING,
                                 &version, DBUS_TYPE_STRING, &spec, DBUS_TYPE_INVALID);
        send_and_unref(reply);
    } else if (dbus_message_is_method_call(m, "org.freedesktop.DBus.Introspectable", "Introspect")) {
        DBusMessage *reply = dbus_message_new_method_return(m);
        dbus_message_append_args(reply, DBUS_TYPE_STRING, &introspection, DBUS_TYPE_INVALID);
        send_and_unref(reply);
    } else if (dbus_message_is_method_call(m, "org.freedesktop.DBus.Peer", "Ping")) {
        send_and_unref(dbus_message_new_method_return(m));
    } else
        send_and_unref(dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_METHOD, "unknown method"));
}

void notifyd_init(void)
{
    DBusError err;
    dbus_error_init(&err);
    conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!conn) {
        fprintf(stderr, "winlose: no session bus, notifications from apps are disabled (%s)\n", err.message);
        dbus_error_free(&err);
        return;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    int r = dbus_bus_request_name(conn, NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "winlose: another notification daemon owns " NAME "\n");
        dbus_error_free(&err);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        conn = NULL;
        return;
    }
    dbus_connection_flush(conn);
}

int notifyd_fd(void)
{
    int fd = -1;
    if (conn) dbus_connection_get_unix_fd(conn, &fd);
    return fd;
}

void notifyd_pump(void)
{
    if (!conn) return;
    dbus_connection_read_write(conn, 0);
    DBusMessage *m;
    while ((m = dbus_connection_pop_message(conn))) {
        handle(m);
        dbus_message_unref(m);
    }
    dbus_connection_flush(conn);
    if (!dbus_connection_get_is_connected(conn)) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        conn = NULL;
    }
}

static void signal_emit(const char *name, dbus_uint32_t id, int type, const void *value)
{
    if (!conn) return;
    DBusMessage *m = dbus_message_new_signal(PATH, NAME, name);
    if (!m) return;
    dbus_message_append_args(m, DBUS_TYPE_UINT32, &id, type, value, DBUS_TYPE_INVALID);
    send_and_unref(m);
    dbus_connection_flush(conn);
}

void notifyd_closed(uint32_t id, uint32_t reason) { signal_emit("NotificationClosed", id, DBUS_TYPE_UINT32, &reason); }

void notifyd_action(uint32_t id, const char *key) { signal_emit("ActionInvoked", id, DBUS_TYPE_STRING, &key); }
