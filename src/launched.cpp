#include "launched.h"

#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS
#include <atomic>

#include "instance.h"

static std::atomic_bool s_scopes = false;

void Launched::useScopes() {
    s_scopes = true;
}

QString Launched::scopeName(qint64 pid, const QString &name) {
    // As systemd-escape does, and short enough for a unit name when every
    // byte needs it.
    QString escaped;
    for (const char c : name.toUtf8().first(qMin(name.toUtf8().size(), 50))) {
        if (g_ascii_isalnum(c) || c == '_' || c == ':' || (c == '.' && !escaped.isEmpty()))
            escaped += QLatin1Char(c);
        else
            escaped += QStringLiteral("\\x%1").arg(uchar(c), 2, 16, QLatin1Char('0'));
    }
    return QStringLiteral("%1-%2-%3.scope").arg(Instance::appId("app-folio"), escaped).arg(pid);
}

void Launched::toScope(qint64 pid, const QString &name) {
    if (!s_scopes || pid <= 0)
        return;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus)
        return;
    const guint32 pids[] = {guint32(pid)};
    GVariantBuilder properties;
    g_variant_builder_init(&properties, G_VARIANT_TYPE("a(sv)"));
    g_variant_builder_add(&properties, "(sv)", "PIDs",
                          g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32, pids, 1, sizeof(guint32)));
    g_variant_builder_add(&properties, "(sv)", "Slice", g_variant_new_string("app-graphical.slice"));
    g_variant_builder_add(&properties, "(sv)", "CollectMode", g_variant_new_string("inactive-or-failed"));
    // Not waited for: the app is running either way.
    g_dbus_connection_call(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                           "org.freedesktop.systemd1.Manager", "StartTransientUnit",
                           g_variant_new("(ssa(sv)a(sa(sv)))", scopeName(pid, name).toUtf8().constData(), "fail",
                                         &properties, nullptr),
                           nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, nullptr, nullptr, nullptr);
    g_object_unref(bus);
}
