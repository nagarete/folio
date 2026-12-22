#include "mounter.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QMutex>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include <memory>
#include <unistd.h>

// GIO's headers use `signals` as a struct member, which Qt defines as a
// keyword.
#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS

namespace {
// Whose mount an answer from GIO is for.
struct Pending {
    QPointer<Mounter> mounter;
    quint64 request;
};
}

struct MounterCallbacks {
    // GMountOperation's own handlers run after these and answer
    // "unhandled" at once, which GVfs reports as a cancelled login; stopping
    // the emission leaves the operation waiting for the user's reply.

    // GVfs's SFTP backend asks two questions, about a host seen for the
    // first time and about a host whose key differs from the key for its IP
    // address, and both list "Log In Anyway" first. A verified machine (one
    // on a tailnet, reached over WireGuard and already authenticated by
    // Tailscale) gets yes. A changed key for a known machine never gets
    // here: ssh refuses it outright. Any other server's questions (a WebDAV
    // server's certificate that can't be verified, too) are the user's.
    static void question(GMountOperation *op, const char *message, const char **choices, gpointer data) {
        g_signal_stop_emission_by_name(op, "ask-question");
        auto *self = static_cast<Mounter *>(data);
        if (self->m_verified) {
            g_mount_operation_set_choice(op, 0);
            g_mount_operation_reply(op, G_MOUNT_OPERATION_HANDLED);
            return;
        }
        self->m_prompt = QString::fromUtf8(message).trimmed();
        self->m_choices.clear();
        for (const char **choice = choices; choice && *choice; ++choice)
            self->m_choices << QString::fromUtf8(*choice);
        self->setAsking(true);
    }

    static void password(GMountOperation *op, const char *message, const char *user, const char *domain,
                         GAskPasswordFlags flags, gpointer data) {
        g_signal_stop_emission_by_name(op, "ask-password");
        auto *self = static_cast<Mounter *>(data);
        self->m_prompt = QString::fromUtf8(message).trimmed();
        self->m_user = QString::fromUtf8(user ? user : "");
        self->m_needsDomain = (flags & G_ASK_PASSWORD_NEED_DOMAIN) != 0;
        self->m_domain = QString::fromUtf8(domain ? domain : "");
        self->m_guestAllowed = (flags & G_ASK_PASSWORD_ANONYMOUS_SUPPORTED) != 0;
        self->m_canRemember = (flags & G_ASK_PASSWORD_SAVING_SUPPORTED) != 0;
        self->m_choices.clear();
        self->setAsking(true);
    }

    // GVfs gave up waiting for an answer.
    static void aborted(GMountOperation *, gpointer data) {
        static_cast<Mounter *>(data)->setAsking(false);
    }

    static void mounted(GObject *source, GAsyncResult *result, gpointer data) {
        const std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        Mounter *self = pending->mounter.data();
        GError *error = nullptr;
        const bool ok = g_file_mount_enclosing_volume_finish(G_FILE(source), result, &error);
        // One given up on (cancelled, or too slow) has been reported already.
        if (self && self->m_request == pending->request) {
            // Mounted earlier (by Folio or another app) is as good as now.
            const bool already = error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED);
            if (ok || already) {
                char *path = g_file_get_path(G_FILE(source));
                const QString local = QString::fromUtf8(path ? path : "");
                g_free(path);
                // Where GVfs put it, for the address it was asked for: only
                // SFTP's folder can be worked out ahead of time.
                if (local.startsWith(Mounter::root() + "/"))
                    Mounter::known()[self->m_url] = local;
                const QString url = self->m_url;
                self->finish();
                if (local.isEmpty() && Mounter::isHost(url))
                    emit self->hostMounted(url);
                else if (local.isEmpty())
                    emit self->failed(QObject::tr("GVfs gave no local folder for the mount"));
                else
                    emit self->mounted(local);
            } else {
                const bool cancelled = error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED);
                const QString message = cancelled ? QString() : QString::fromUtf8(error ? error->message : "");
                self->finish();
                emit self->failed(message);
            }
        }
        if (error)
            g_error_free(error);
    }
};

Mounter::Mounter(QObject *parent) : QObject(parent) {
    m_patience.setSingleShot(true);
    m_patience.setInterval(30000);
    connect(&m_patience, &QTimer::timeout, this, [this] {
        abandon();
        emit failed(tr("it didn't answer"));
    });
}

Mounter::~Mounter() {
    // A prompt nobody will answer any more would keep GVfs waiting.
    abandon();
}

// By the mounts each asks, under poolsMutex(). Never deleted: see pool().
static QHash<QString, QThreadPool *> &allPools() {
    static auto *const pools = new QHash<QString, QThreadPool *>;
    return *pools;
}

static QMutex &poolsMutex() {
    static auto *const mutex = new QMutex;
    return *mutex;
}

bool Mounter::isHost(const QString &url) {
    const QUrl parsed(url);
    return parsed.scheme() == "smb" && !parsed.host().isEmpty() && (parsed.path().isEmpty() || parsed.path() == "/");
}

QString Mounter::root() {
    return testRoot.isEmpty() ? QStringLiteral("/run/user/%1/gvfs").arg(getuid()) : testRoot;
}

QString Mounter::mountOf(const QString &path) {
    const QString under = root() + '/';
    return path.startsWith(under) ? under + path.mid(under.size()).section('/', 0, 0) : path.section('/', 0, 5);
}

QThreadPool *Mounter::pool(const QStringList &paths) {
    // What answers while Folio quits is waited for a moment, not cut off.
    [[maybe_unused]] static const bool waited = [] {
        qAddPostRoutine([] {
            const QDeadlineTimer limit(500);
            QMutexLocker locker(&poolsMutex());
            const QList<QThreadPool *> pools = allPools().values();
            locker.unlock();
            for (QThreadPool *threads : pools)
                threads->waitForDone(limit);
        });
        return true;
    }();
    // What's between two machines waits on either, so it's apart from what
    // only asks one.
    QStringList mounts;
    for (const QString &path : paths)
        if (const QString mount = mountOf(path); remote(path) && !mounts.contains(mount))
            mounts << mount;
    mounts.sort();
    const QMutexLocker locker(&poolsMutex());
    QThreadPool *&threads = allPools()[mounts.join('\n')];
    if (!threads) {
        threads = new QThreadPool;
        threads->setMaxThreadCount(8);
    }
    return threads;
}

QHash<QString, QString> &Mounter::known() {
    static QHash<QString, QString> roots;
    return roots;
}

QString Mounter::folderFor(const QString &url) {
    const QUrl parsed(url);
    if (parsed.scheme() != "sftp" || parsed.host().isEmpty())
        return mountOf(known().value(url));
    // GVfs keeps a mount's parts sorted by key: host, port, user.
    return root() + "/sftp:host=" + parsed.host() + (parsed.port() < 0 ? QString() : ",port=" + QString::number(parsed.port()))
           + (parsed.userName().isEmpty() ? QString() : ",user=" + parsed.userName());
}

QString Mounter::destinationFor(const QString &url) {
    if (known().contains(url))
        return known().value(url);
    const QString mount = folderFor(url);
    // The address's path is read from the server's top, where ".." goes no
    // higher, as GVfs reads it. Joined first and cleaned after, it would
    // climb out of the mount to a local folder ("sftp://nas/../../tmp");
    // QDir::cleanPath keeps a leading "..", so the steps are taken here.
    if (mount.isEmpty())
        return {};
    QStringList parts;
    for (const QString &part : QUrl(url).path().split('/', Qt::SkipEmptyParts)) {
        if (part == "..") {
            if (!parts.isEmpty())
                parts.removeLast();
        } else if (part != ".") {
            parts << part;
        }
    }
    return parts.isEmpty() ? mount : mount + '/' + parts.join('/');
}

void Mounter::mount(const QString &uri, bool verified) {
    if (m_operation)
        return;
    m_verified = verified;
    m_url = uri;
    GFile *file = g_file_new_for_uri(uri.toUtf8().constData());
    m_operation = g_mount_operation_new();
    m_cancellable = g_cancellable_new();
    g_signal_connect(m_operation, "ask-question", G_CALLBACK(MounterCallbacks::question), this);
    g_signal_connect(m_operation, "ask-password", G_CALLBACK(MounterCallbacks::password), this);
    g_signal_connect(m_operation, "aborted", G_CALLBACK(MounterCallbacks::aborted), this);
    // Qt runs on GLib's main loop on Linux, so the reply arrives on the UI
    // thread like any other event. The window can close before GVfs answers,
    // and GIO calls back regardless, so the callback gets a guard, not `this`.
    g_file_mount_enclosing_volume(file, G_MOUNT_MOUNT_NONE, m_operation, m_cancellable,
                                  MounterCallbacks::mounted, new Pending{this, ++m_request});
    m_patience.start();
    // The pending mount holds its own reference to the file.
    g_object_unref(file);
}

void Mounter::providePassword(const QString &user, const QString &password,
                              const QString &domain, bool remember) {
    if (!m_operation || !m_asking)
        return;
    const bool savePermanently = remember && m_canRemember;
    // GVfs asks again on the same operation after a failed login, so a
    // domain cleared since then is set empty rather than left as it was.
    const bool setDomain = m_needsDomain;
    setAsking(false);
    g_mount_operation_set_anonymous(m_operation, FALSE);
    if (!user.isEmpty())
        g_mount_operation_set_username(m_operation, user.toUtf8().constData());
    if (setDomain)
        g_mount_operation_set_domain(m_operation, domain.toUtf8().constData());
    g_mount_operation_set_password(m_operation, password.toUtf8().constData());
    g_mount_operation_set_password_save(m_operation,
                                        savePermanently ? G_PASSWORD_SAVE_PERMANENTLY
                                                        : G_PASSWORD_SAVE_FOR_SESSION);
    g_mount_operation_reply(m_operation, G_MOUNT_OPERATION_HANDLED);
}

void Mounter::connectAsGuest() {
    if (!m_operation || !m_asking || !m_guestAllowed)
        return;
    setAsking(false);
    g_mount_operation_set_anonymous(m_operation, TRUE);
    g_mount_operation_reply(m_operation, G_MOUNT_OPERATION_HANDLED);
}

void Mounter::choose(int choice) {
    if (!m_operation || !m_asking || choice < 0 || choice >= m_choices.size())
        return;
    setAsking(false);
    g_mount_operation_set_choice(m_operation, choice);
    g_mount_operation_reply(m_operation, G_MOUNT_OPERATION_HANDLED);
}

void Mounter::cancel() {
    if (!m_operation)
        return;
    if (m_asking) {
        setAsking(false);
        g_mount_operation_reply(m_operation, G_MOUNT_OPERATION_ABORTED);
        return;
    }
    abandon();
    emit failed({});
}

void Mounter::abandon() {
    if (!m_operation)
        return;
    ++m_request;
    const bool asked = m_asking;
    if (asked)
        setAsking(false);
    g_signal_handlers_disconnect_by_data(m_operation, this);
    if (asked)
        g_mount_operation_reply(m_operation, G_MOUNT_OPERATION_ABORTED);
    if (m_cancellable)
        g_cancellable_cancel(m_cancellable);
    finish();
}

void Mounter::setAsking(bool asking) {
    m_asking = asking;
    if (asking)
        m_patience.stop();
    else if (m_operation)
        m_patience.start();
    if (!asking) {
        m_prompt.clear();
        m_needsDomain = false;
        m_domain.clear();
        m_guestAllowed = false;
        m_canRemember = false;
        m_choices.clear();
    }
    emit askingChanged();
}

void Mounter::finish() {
    if (m_asking)
        setAsking(false);
    if (m_operation) {
        g_object_unref(m_operation);
        m_operation = nullptr;
    }
    g_clear_object(&m_cancellable);
    m_patience.stop();
}
