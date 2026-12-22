#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

#include "networkmounts.h"

// The Network view: the servers connected to now, those connected to
// before (kept in Folio's own list), and the hosts in ~/.ssh/config, each
// known by its address. Nothing looks for machines on the network by
// itself, and nothing here waits for one.
class Network : public QObject {
    Q_OBJECT
    // The view's items, as a plugin's view lists its own: connected first,
    // then the latest used, then SSH's hosts.
    Q_PROPERTY(QVariantList servers READ servers NOTIFY changed)
    // What each Windows host asked shares, as items, by the host's address.
    Q_PROPERTY(QVariantMap shares READ shares NOTIFY sharesChanged)

public:
    // `mounts` is GIO's, or a test's stand-in; none, for a home that isn't
    // the real one.
    Network(const QString &file, const QString &sshConfig, QObject *parent = nullptr);
    void watch(NetworkMounts *mounts);

    QVariantList servers() const;
    QVariantMap shares() const { return m_shares; }

    // An item of the view: `connected` and `removable` say what its menu
    // offers. Empty when nothing is listed at that address.
    Q_INVOKABLE QVariantMap server(const QString &uri) const;
    // Disconnects from the server, telling panes to leave it first. Asked
    // again soon after it couldn't, it's forced: a server that went away
    // stays busy with whatever still waits for it.
    Q_INVOKABLE void disconnectFrom(const QString &uri);
    // Takes a server off the list of those used before.
    Q_INVOKABLE void forget(const QString &uri);
    // Reads SSH's hosts again, which can have changed.
    Q_INVOKABLE void refresh();
    // Puts a server connected to at the top of those used before.
    void remember(const QString &uri);
    // Asks a connected Windows host what it shares.
    Q_INVOKABLE void loadShares(const QString &uri);

    // What GVfs calls the server mounted at `folder`; empty when none is.
    QString nameAt(const QString &folder) const;
    bool isMounted(const QString &folder) const;

    // The hosts an SSH config names: no patterns, and none that only take
    // git. Reads the files it includes.
    static QStringList sshHosts(const QString &file);

signals:
    void changed();
    void sharesChanged();
    // What the Windows host at `uri` shares was read.
    void sharesListed(const QString &uri);
    void failed(const QString &message);
    // What the Windows host at `uri` shares couldn't be read, and why.
    void sharesFailed(const QString &uri, const QString &message);
    // A server is about to be disconnected: whatever shows a folder on it
    // leaves.
    void leaving(const QString &folder);

private:
    struct Known {
        QString uri;
        QString name;
    };
    void read();
    // Changes the servers used before in the file as it's now: another Folio
    // (a file chooser's is its own) may have added to it since it was read.
    void change(const std::function<void()> &edit);
    void mountsChanged();
    void unmounted(quint64 request, const QString &uri, const QString &error);
    void listed(quint64 request, const QString &uri, const QList<NetworkMounts::Share> &shares, const QString &error);
    // What a server that isn't connected is called.
    static QString nameFor(const QString &uri);

    QString m_file, m_sshConfig;
    NetworkMounts *m_monitor = nullptr;
    QList<NetworkMounts::Mount> m_mounts;
    QList<Known> m_known;
    QStringList m_sshHosts;
    QVariantMap m_shares;
    // The requests in flight, by address; an answer to an older one is
    // ignored.
    QHash<QString, quint64> m_unmounting, m_listing;
    quint64 m_requests = 0;
    // The servers that wouldn't disconnect, and until when asking again
    // forces them.
    QHash<QString, QDeadlineTimer> m_refused;
};
