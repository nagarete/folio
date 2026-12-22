#pragma once

#include <QList>
#include <QObject>
#include <QString>

typedef struct _GVolumeMonitor GVolumeMonitor;

// The shares and servers GVfs has mounted (by Folio or any other app), as
// GIO's volume monitor lists them. It says when one comes or goes, so
// nothing polls, and nothing here waits for a server: what has to ask one
// answers later, by signal, or gives up.
class NetworkMounts : public QObject {
    Q_OBJECT

public:
    struct Mount {
        // What GVfs calls it ("media on nas").
        QString name;
        // Its address (smb://nas/media/), and its folder under GVfs.
        QString uri;
        QString path;
        bool canUnmount = false;
    };
    // A folder a Windows host shares, and its address.
    struct Share {
        QString name;
        QString uri;
    };

    explicit NetworkMounts(QObject *parent = nullptr);
    ~NetworkMounts() override;

    virtual QList<Mount> mounts() const;

    // Whether GVfs reaches `uri` over the network: a server, not a phone,
    // a drive or one of GVfs's own lists (network://, trash://).
    static bool isServer(const QString &uri);

    // Unmounts the server at `uri`; `unmounted` carries the caller's
    // `request`, and why it couldn't, if it couldn't. `force` does it even
    // while something still uses the server, or waits for one that's gone.
    virtual void unmount(const QString &uri, quint64 request, bool force);
    // Reads what the connected Windows host at `uri` shares.
    virtual void listShares(const QString &uri, quint64 request);

signals:
    void changed();
    void unmounted(quint64 request, const QString &uri, const QString &error);
    void listed(quint64 request, const QString &uri, const QList<NetworkMounts::Share> &shares, const QString &error);

protected:
    // A stand-in's (in tests), which watches nothing and reaches no GIO.
    struct Unwatched {};
    NetworkMounts(Unwatched, QObject *parent) : QObject(parent) {}

private:
    // GIO's C callbacks, in networkmounts.cpp.
    friend struct NetworkMountsCallbacks;
    GVolumeMonitor *m_monitor = nullptr;
};
