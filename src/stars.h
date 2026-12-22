#pragma once

#include "itemmove.h"

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <functional>

// The files and folders the user starred, kept in a file of Folio's own,
// starred.json in its data folder: an array of file:// addresses, in the
// order they were starred. One on a drive or a phone that's away keeps its
// star and shows again when it's back. Every window and process shares the
// file, so it's watched, and read again under a lock before each change.
class Stars : public QObject {
    Q_OBJECT
    // Changes with the stars, for a binding on has() to be read again.
    Q_PROPERTY(int revision READ revision NOTIFY changed)

public:
    // `file` is for tests; without one it's Folio's own.
    explicit Stars(const QString &file = {}, QObject *parent = nullptr);
    static Stars *instance();
    static void registerQml();
    static QString defaultFile();
    // The starred paths in `file`, in the order they were starred, there or
    // not. `ok` is false when there is a file but it can't be understood.
    static QStringList read(const QString &file, bool *ok = nullptr);

    int revision() const { return m_revision; }
    Q_INVOKABLE bool has(const QString &path) const { return m_paths.contains(path); }
    Q_INVOKABLE bool hasAll(const QStringList &paths) const;
    // Stars them all, or, when all are starred already, takes their stars
    // away. Returns why it couldn't, or an empty string.
    Q_INVOKABLE QString toggle(const QStringList &paths);

    // Items went elsewhere: their stars, and those of what's in them, go
    // with them, in one write. Returns why it couldn't, or an empty string.
    QString moved(const ItemMoves &moves);

signals:
    void changed();
    // A server or phone that kept Starred waiting has answered since.
    void answered();

private:
    void reload();
    void watch();
    // Reads the file, lets `edit` change what it lists, and writes it back,
    // with other Folios kept from writing in between.
    bool change(const std::function<void(QStringList &)> &edit);
    // The folders whose star went to the one they were merged into, and
    // whether that had one of its own, which it keeps when they're parted.
    using Merges = QHash<std::pair<QString, QString>, bool>;
    static bool carry(QStringList &starred, const ItemMoves &moves, Merges &merges);
    QString problem() const;

    QString m_file;
    QSet<QString> m_paths;
    Merges m_merges;
    int m_revision = 0;
    QFileSystemWatcher m_watcher;
};
