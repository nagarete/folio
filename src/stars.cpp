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
#include <map>
#include <vector>
#include <qqml.h>

Stars::Stars(const QString &file, QObject *parent)
    : QObject(parent), m_file(file.isEmpty() ? defaultFile() : file) {
    // The file is replaced when it's written, so its folder is watched too,
    // made now for another Folio's first star to be seen.
    QDir().mkpath(QFileInfo(m_file).absolutePath());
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

QString Stars::problem() const {
    return tr("Couldn't save the stars to %1.").arg(m_file);
}

QString Stars::toggle(const QStringList &paths) {
    if (paths.isEmpty())
        return {};
    const bool unstar = hasAll(paths);
    const bool saved = change([&](QStringList &starred) {
        if (unstar) {
            const QSet<QString> gone(paths.begin(), paths.end());
            starred.removeIf([&](const QString &path) { return gone.contains(path); });
            return;
        }
        QSet<QString> have(starred.begin(), starred.end());
        for (const QString &path : paths)
            if (!have.contains(path)) {
                have.insert(path);
                starred << path;
            }
    });
    return saved ? QString() : problem();
}

// Takes the stars in `starred` along with `moves`. Returns whether any went.
bool Stars::carry(QStringList &starred, const ItemMoves &moves, Merges &merges) {
    // Each star's place in the list by its path, sorted, so what's in a
    // folder is together: a move costs a search, however many are starred.
    std::map<QString, qsizetype> places;
    for (const QString &path : std::as_const(starred))
        places.emplace(path, qsizetype(places.size()));
    qsizetype last = qsizetype(places.size());
    bool any = false;
    for (const ItemMove &move : moves) {
        const auto own = places.find(move.from);
        if (move.kind == ItemMove::Whole) {
            if (move.from == move.to)
                continue;
            std::vector<std::pair<QString, qsizetype>> going;
            if (own != places.end()) {
                going.emplace_back(move.to, own->second);
                places.erase(own);
            }
            const QString inside = move.from + QLatin1Char('/');
            for (auto it = places.lower_bound(inside); it != places.end() && it->first.startsWith(inside);
                 it = places.erase(it))
                going.emplace_back(move.to + it->first.mid(move.from.size()), it->second);
            if (going.empty())
                continue;
            // What was there before isn't any more.
            places.erase(move.to);
            for (const auto &[path, place] : going)
                places.insert_or_assign(path, place);
            any = true;
            continue;
        }
        // A merge takes only the folder's own star, and gives it back only
        // if it had one.
        const bool merging = move.kind == ItemMove::Merged;
        const auto pair = merging ? std::pair(move.from, move.to) : std::pair(move.to, move.from);
        const bool took = merges.contains(pair);
        const bool stays = merges.take(pair);
        if (own == places.end() || !(merging || took))
            continue;
        if (merging)
            merges.insert(pair, places.count(move.to) > 0);
        if (!merging && stays) {
            places.emplace(move.to, last++);
        } else {
            places.emplace(move.to, own->second);
            places.erase(own);
        }
        any = true;
    }
    if (!any)
        return false;
    std::vector<std::pair<qsizetype, QString>> order;
    order.reserve(places.size());
    for (const auto &[path, place] : places)
        order.emplace_back(place, path);
    std::sort(order.begin(), order.end());
    starred.clear();
    for (const auto &[place, path] : order)
        starred << path;
    return true;
}

QString Stars::moved(const ItemMoves &moves) {
    // As the file has them now: another Folio may have starred one of these
    // a moment ago.
    bool ok = false;
    QStringList starred = read(m_file, &ok);
    if (!ok)
        starred = m_paths.values();
    Merges merges = m_merges;
    if (!carry(starred, moves, merges)) {
        m_merges = merges;
        return {};
    }
    const bool saved = change([&](QStringList &now) {
        merges = m_merges;
        carry(now, moves, merges);
    });
    if (!saved)
        return problem();
    m_merges = merges;
    return {};
}
