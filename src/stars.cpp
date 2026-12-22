#include "stars.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>
#include <qqml.h>

Stars::Stars(const QString &file, QObject *parent)
    : QObject(parent), m_file(file.isEmpty() ? defaultFile() : file) {
    // The file is replaced when it's written, so its folder is watched too.
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Stars::reload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &Stars::reload);
    reload();
}

Stars *Stars::instance() {
    static QPointer<Stars> s_instance;
    if (!s_instance)
        s_instance = new Stars({}, QCoreApplication::instance());
    return s_instance;
}

void Stars::registerQml() {
    qmlRegisterSingletonType<Stars>("Folio", 1, 0, "Stars", [](QQmlEngine *, QJSEngine *) -> QObject * {
        Stars *stars = instance();
        QJSEngine::setObjectOwnership(stars, QJSEngine::CppOwnership);
        return stars;
    });
}

QString Stars::defaultFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/folio/starred.json");
}

QStringList Stars::read(const QString &file, bool *ok) {
    if (ok)
        *ok = true;
    QFile in(file);
    if (!in.exists())
        return {};
    QJsonDocument document;
    if (in.open(QIODevice::ReadOnly))
        document = QJsonDocument::fromJson(in.readAll());
    if (!document.isArray()) {
        if (ok)
            *ok = false;
        return {};
    }
    QStringList paths;
    for (const QJsonValue &value : document.array())
        if (const QString path = QUrl(value.toString()).toLocalFile(); !path.isEmpty())
            paths << path;
    return paths;
}

void Stars::watch() {
    const QString folder = QFileInfo(m_file).absolutePath();
    if (!m_watcher.directories().contains(folder) && QFileInfo::exists(folder))
        m_watcher.addPath(folder);
    if (!m_watcher.files().contains(m_file) && QFileInfo::exists(m_file))
        m_watcher.addPath(m_file);
}

void Stars::reload() {
    watch();
    bool ok = false;
    const QStringList listed = read(m_file, &ok);
    const QSet<QString> paths(listed.begin(), listed.end());
    // A file that can't be understood leaves the stars as they were.
    if (!ok || paths == m_paths)
        return;
    m_paths = paths;
    ++m_revision;
    emit changed();
}

bool Stars::change(const std::function<void(QStringList &)> &edit) {
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QLockFile lock(m_file + QStringLiteral(".lock"));
    if (!lock.tryLock(1000))
        return false;
    bool ok = false;
    QStringList paths = read(m_file, &ok);
    if (!ok)
        return false;
    edit(paths);
    QJsonArray array;
    for (const QString &path : std::as_const(paths))
        array << QString::fromLatin1(QUrl::fromLocalFile(path).toEncoded());
    QSaveFile out(m_file);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.write(QJsonDocument(array).toJson());
    if (!out.commit())
        return false;
    reload();
    return true;
}

bool Stars::hasAll(const QStringList &paths) const {
    return !paths.isEmpty() && std::all_of(paths.begin(), paths.end(), [&](const QString &path) { return has(path); });
}

QString Stars::toggle(const QStringList &paths) {
    if (paths.isEmpty())
        return {};
    const bool unstar = hasAll(paths);
    const bool saved = change([&](QStringList &starred) {
        for (const QString &path : paths) {
            if (unstar)
                starred.removeAll(path);
            else if (!starred.contains(path))
                starred << path;
        }
    });
    return saved ? QString() : tr("Couldn't save the stars to %1.").arg(m_file);
}

void Stars::moved(const QString &from, const QString &to) {
    const QString inside = from + QLatin1Char('/');
    if (std::none_of(m_paths.cbegin(), m_paths.cend(),
                     [&](const QString &path) { return path == from || path.startsWith(inside); }))
        return;
    change([&](QStringList &starred) {
        // What was at `to` before isn't there any more.
        starred.removeAll(to);
        for (QString &path : starred)
            if (path == from || path.startsWith(inside))
                path = to + path.mid(from.size());
    });
}
