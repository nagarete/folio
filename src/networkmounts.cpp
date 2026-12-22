#include "networkmounts.h"

#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <memory>

// GIO's headers use `signals` as a struct member, which Qt defines as a
// keyword.
#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS

namespace {

// How long a server gets to let go, or to say what it shares; and how long
// GVfs gets to be done with one that's gone, waiting out all that was still
// asked of it first.
constexpr int patience = 20000, forcedPatience = 180000;

QString owned(char *text) {
    const QString out = QString::fromUtf8(text ? text : "");
    g_free(text);
    return out;
}

QString mountUri(GMount *mount) {
    GFile *root = g_mount_get_root(mount);
    const QString uri = owned(g_file_get_uri(root));
    g_object_unref(root);
    return uri;
}

// What a request in flight reports back to. The window can close first, or
// the wait be given up, and GIO calls back regardless.
struct Pending {
    Pending(NetworkMounts *mounts, QString address, quint64 id)
        : owner(mounts), uri(std::move(address)), request(id), cancellable(g_cancellable_new()),
          operation(g_mount_operation_new()) {}
    ~Pending() {
        g_object_unref(cancellable);
        g_object_unref(operation);
    }
    Pending(const Pending &) = delete;
    Pending &operator=(const Pending &) = delete;

    // Cancelled once it has taken too long. GIO then answers "cancelled" at
    // once, whatever the server does.
    void limit(int time = patience) {
        QTimer::singleShot(time, owner.data(), [cancel = std::shared_ptr<GCancellable>(
                                                        G_CANCELLABLE(g_object_ref(cancellable)), g_object_unref)] {
            g_cancellable_cancel(cancel.get());
        });
    }
    QString problem(GError *error) const {
        if (!error)
            return {};
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return NetworkMounts::tr("it didn't answer");
        return QString::fromUtf8(error->message);
    }

    QPointer<NetworkMounts> owner;
    QString uri;
    quint64 request;
    GCancellable *cancellable;
    GMountOperation *operation;
    QList<NetworkMounts::Share> shares;
};

} // namespace

struct NetworkMountsCallbacks {
    static void changed(GVolumeMonitor *, gpointer, gpointer data) {
        emit static_cast<NetworkMounts *>(data)->changed();
    }

    static void unmounted(GObject *source, GAsyncResult *result, gpointer data) {
        const std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        GError *error = nullptr;
        g_mount_unmount_with_operation_finish(G_MOUNT(source), result, &error);
        const QString problem = pending->problem(error);
        g_clear_error(&error);
        if (pending->owner)
            emit pending->owner->unmounted(pending->request, pending->uri, problem);
    }

    static void listed(std::unique_ptr<Pending> pending, GError *error) {
        const QString problem = pending->problem(error);
        g_clear_error(&error);
        if (pending->owner)
            emit pending->owner->listed(pending->request, pending->uri, pending->shares, problem);
    }

    static void opened(GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        GError *error = nullptr;
        GFileEnumerator *files = g_file_enumerate_children_finish(G_FILE(source), result, &error);
        if (!files) {
            listed(std::move(pending), error);
            return;
        }
        next(files, std::move(pending));
        // The reading holds its own reference.
        g_object_unref(files);
    }

    static void next(GFileEnumerator *files, std::unique_ptr<Pending> pending) {
        GCancellable *cancellable = pending->cancellable;
        g_file_enumerator_next_files_async(files, 100, G_PRIORITY_DEFAULT, cancellable, read, pending.release());
    }

    static void read(GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        auto *files = G_FILE_ENUMERATOR(source);
        GError *error = nullptr;
        GList *infos = g_file_enumerator_next_files_finish(files, result, &error);
        if (!infos) {
            listed(std::move(pending), error);
            return;
        }
        for (GList *l = infos; l; l = l->next) {
            auto *info = G_FILE_INFO(l->data);
            const char *shown = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME);
            const char *target = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
            const QString name = QString::fromUtf8(shown ? shown : "");
            // Windows's own administrative shares (C$, IPC$).
            if (name.isEmpty() || name.endsWith('$') || !target)
                continue;
            pending->shares << NetworkMounts::Share{name, QString::fromUtf8(target)};
        }
        g_list_free_full(infos, g_object_unref);
        next(files, std::move(pending));
    }
};

NetworkMounts::NetworkMounts(QObject *parent) : QObject(parent) {
    // Qt runs on GLib's main loop on Linux, so the monitor's signals arrive
    // on the UI thread like any other event.
    m_monitor = g_volume_monitor_get();
    for (const char *signal : {"mount-added", "mount-removed", "mount-changed"})
        g_signal_connect(m_monitor, signal, G_CALLBACK(NetworkMountsCallbacks::changed), this);
}

NetworkMounts::~NetworkMounts() {
    if (!m_monitor)
        return;
    g_signal_handlers_disconnect_by_data(m_monitor, this);
    g_object_unref(m_monitor);
}

bool NetworkMounts::isServer(const QString &uri) {
    static const QStringList schemes{"smb", "sftp", "ftp", "ftps", "ftpis", "nfs", "dav", "davs", "dav+sd", "davs+sd", "afp"};
    return schemes.contains(QUrl(uri).scheme());
}

QList<NetworkMounts::Mount> NetworkMounts::mounts() const {
    QList<Mount> found;
    GList *mounts = g_volume_monitor_get_mounts(m_monitor);
    for (GList *l = mounts; l; l = l->next) {
        auto *mount = G_MOUNT(l->data);
        const QString uri = mountUri(mount);
        if (g_mount_is_shadowed(mount) || !isServer(uri))
            continue;
        GFile *root = g_mount_get_root(mount);
        const QString path = owned(g_file_get_path(root));
        g_object_unref(root);
        // A Windows host's list of shares is a mount too, with no folder.
        if (!path.isEmpty())
            found << Mount{owned(g_mount_get_name(mount)), uri, path, bool(g_mount_can_unmount(mount))};
    }
    g_list_free_full(mounts, g_object_unref);
    return found;
}

void NetworkMounts::unmount(const QString &uri, quint64 request, bool force) {
    GMount *found = nullptr;
    GList *mounts = g_volume_monitor_get_mounts(m_monitor);
    for (GList *l = mounts; l; l = l->next)
        if (!found && mountUri(G_MOUNT(l->data)) == uri)
            found = G_MOUNT(g_object_ref(l->data));
    g_list_free_full(mounts, g_object_unref);
    if (!found) {
        // Unmounted already, which is what was wanted.
        emit unmounted(request, uri, {});
        return;
    }
    auto *pending = new Pending(this, uri, request);
    pending->limit(force ? forcedPatience : patience);
    g_mount_unmount_with_operation(found, force ? G_MOUNT_UNMOUNT_FORCE : G_MOUNT_UNMOUNT_NONE, pending->operation, pending->cancellable,
                                   NetworkMountsCallbacks::unmounted, pending);
    g_object_unref(found);
}

void NetworkMounts::listShares(const QString &uri, quint64 request) {
    auto *pending = new Pending(this, uri, request);
    pending->limit();
    GFile *host = g_file_new_for_uri(uri.toUtf8().constData());
    g_file_enumerate_children_async(host,
                                    G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME "," G_FILE_ATTRIBUTE_STANDARD_TARGET_URI,
                                    G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT, pending->cancellable,
                                    NetworkMountsCallbacks::opened, pending);
    g_object_unref(host);
}
