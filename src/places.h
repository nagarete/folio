#pragma once

#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

#include "network.h"
#include "phones.h"

struct Disk;

struct FolioBookmark {
    QString uri;
    QString localPath;
    QString label;
};

// The sidebar's own rows: Folio's places (Home, Recents, Starred, Trash), pinned
// folders and drives (plugins add the rest). Each list is small, so it is handed to QML
// as plain maps rather than a model.
class Places : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString home READ home CONSTANT)
    Q_PROPERTY(QVariantList places READ places CONSTANT)
    Q_PROPERTY(QVariantList pinned READ pinned NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(Network *network READ network CONSTANT)
    Q_PROPERTY(QVariantMap mounting READ mounting NOTIFY mountingChanged)

public:
    // `home` is overridable for tests; the real home also consults the XDG
    // user-dirs, so renamed or translated folders are found.
    explicit Places(const QString &home = {}, QObject *parent = nullptr);

    QString home() const { return m_home; }
    QVariantList places() const { return m_places; }
    QVariantList pinned() const { return m_pinned; }
    QVariantList devices() const { return m_devices; }
    QVariantMap mounting() const;
    // The servers the Network view lists.
    Network *network() const { return m_network; }

    Q_INVOKABLE void refresh();
    // While no window is open nothing is polled.
    void rest();
    void wake();

    // Pins live in Folio's own JSON bookmark file. On first use, existing GTK
    // bookmarks are imported without changing the source. Returns an empty
    // string, or why it couldn't be pinned. Unpinning emits `failed` if Folio's
    // bookmark file couldn't be saved.
    Q_INVOKABLE QString pin(const QString &path);
    Q_INVOKABLE void unpin(const QString &path);
    Q_INVOKABLE bool isPinned(const QString &path) const;
    // Moves a pin to the row occupied by another pin.
    Q_INVOKABLE bool movePin(const QString &path, const QString &destination);

    // A folder renamed: its pin (and pins under it) follows it to its new
    // name. Saving that failing says so (failed).
    Q_INVOKABLE void renamed(const QString &from, const QString &to);

    // Lets go of the drive at `path`: ejects it when it can be (so a stick
    // or card is safe to pull out), otherwise unmounts it. Off the UI
    // thread, through UDisks; `failed` says why when it can't.
    Q_INVOKABLE void eject(const QString &path, const QString &expectedIdentity);
    // Whatever shows a folder on the drive mounted at `root` leaves it,
    // before the drive is let go of or changed.
    Q_INVOKABLE void leave(const QString &root);
    // Mounts the drive that's listed but not mounted yet (its row's "volume",
    // its udisks filesystem object path). Off the UI thread, through UDisks,
    // which asks polkit for a password when the drive needs one; `mounted`
    // says where it landed, `failed` why it couldn't.
    Q_INVOKABLE void mount(const QString &volume, const QString &expectedIdentity = {},
                           const QString &expectedVolumeKey = {});

    struct Mount {
        Mount() = default;
        Mount(QString rootPath, QString devicePath, QString filesystemType, QString displayLabel)
            : root(std::move(rootPath)), device(std::move(devicePath)), type(std::move(filesystemType)),
              label(std::move(displayLabel)) {}

        QString root;
        QString device;
        QString type;
        QString label;
        // What UDisks can do with it and the bytes left on it for the user;
        // -1 when that isn't known.
        bool canEject = false;
        bool canUnmount = false;
        qint64 free = -1;
        QString identity;
        QString disk;
        QString filesystem;
        QString volumeKey;
        QStringList mounts;
    };
    // Combines UDisks disks with mounted filesystem details (free space, type,
    // device path), skipping system and ignored disks/partitions while keeping
    // eligible unmatched local block mounts (such as LVM volumes) navigable.
    static QList<Mount> mountsForDisks(const QList<Disk> &disks, const QList<Mount> &mounted,
                                       const QString &systemDevice = {});
    // The physical drives among the mounts, one entry per partition:
    // removable and extra internal disks, never the system's own partitions.
    // Mounted drives say how they're let go of ("release": "eject", "unmount",
    // or empty when they can't be) and how much is free; unmounted filesystems
    // follow with an empty path, no release, and their UDisks "volume" to mount.
    static QVariantList physicalDrives(const QList<Mount> &mounts);
    // Phones and cameras, after the drives. Each is known by its GVfs
    // address ("identity"); one not mounted yet has that address as its
    // "volume" to mount, like an unmounted drive, and one mounted opens at
    // its GVfs folder and is released through GIO. "phone" marks them.
    static QVariantList phoneRows(const QList<Phones::Device> &phones);

signals:
    void changed();
    // A drive is about to be let go of: whatever shows a folder on it
    // leaves, so Folio itself doesn't keep it busy.
    void releasing(const QString &root);
    void failed(const QString &message);
    void mountingChanged();
    // The drive on `volume` (with `identity` and `volumeKey`) finished mounting:
    // `root` is where it landed, or empty if mounting didn't complete with a mount point.
    void mounted(const QString &volume, const QString &root, const QString &identity,
                 const QString &volumeKey);

private:
    friend class PlacesDisksTests;
    void refreshDevices();
    // Every mount and its free space, read off the UI thread: reading them
    // asks each filesystem, and a network one (an NFS or SMB server that's
    // gone away) can take its time answering, or never answer.
    static QList<Mount> readMounts();
    void mountsRead();
    // The drives and the phones together are the sidebar's devices.
    void showDevices();
    // Watches `phones` for the sidebar (GIO's, or a test's stand-in).
    void watchPhones(Phones *phones);
    QVariantMap phoneRow(const QString &uri) const;
    void refreshPhones();
    void phoneMounted(quint64 request, const QString &uri, const QString &path, const QString &error);
    void phoneReleased(quint64 request, const QString &uri, const QString &error);
    void mountPhone(const QString &uri);
    void releasePhone(const QVariantMap &phone);
    void refreshPinned();
    QString bookmarksPath() const;
    QString legacyBookmarksPath() const;
    QString configPath() const;
    QHash<QString, QString> folderIcons() const;
    QList<FolioBookmark> readBookmarks(bool *ok = nullptr, bool *fromLegacy = nullptr) const;
    bool writeBookmarks(const QList<FolioBookmark> &bookmarks);
    QString userDirectory(int location, const QString &fallback) const;

    QString m_home;
    bool m_realHome;
    Network *m_network = nullptr;
    QVariantList m_places, m_pinned, m_devices;
    QVariantList m_drives, m_phones;
    // GIO's phones and cameras, watched only for the real home; tests
    // hand in a stand-in.
    Phones *m_phoneMonitor = nullptr;
    // Phones being released, by address: the folder each was at, and the
    // request its answer must carry to count.
    struct ReleasingPhone {
        QString root;
        quint64 request = 0;
    };
    QHash<QString, ReleasingPhone> m_releasingPhones;
    // The last phone request made; each gets the next number.
    quint64 m_phoneRequests = 0;
    bool m_bookmarkImportFailureReported = false;
    QTimer m_poll;
    bool m_resting = false;
    QFutureWatcher<QList<Mount>> m_mounts;
    // Another refresh was asked for while one was reading.
    bool m_rereadMounts = false;
    QSet<QString> m_releasingRoots;
    // Drives with a release in flight, so sibling partition rows of the
    // same disk can't start a second one while the first is pending.
    QSet<QString> m_releasingIdentities;
    // Unmounted filesystems (block object path -> {disk identity, volume key})
    // whose mount is currently in flight, so repeat clicks don't stack.
    struct MountingEntry {
        QString identity;
        QString volumeKey;
        // A phone's mount request (0 for a drive's), which its answer must
        // carry to count.
        quint64 request = 0;
    };
    QHash<QString, MountingEntry> m_mounting;
};
