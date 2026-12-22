#include "starredlist.h"
#include "stars.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMimeDatabase>
#include <QMutex>
#include <QThreadPool>
#include <QWaitCondition>
#include <climits>
#include <memory>
#include <unistd.h>

namespace {

// What one slow mount is asked, and has answered so far.
struct Check {
    QStringList paths;
    // Which askAgain() it was asked after.
    quint64 round = 0;
    QVector<FolderModel::Entry> found;
    bool finished = false;
    // A listing went without it.
    bool late = false;
};

// Never deleted, as a check stuck on a dead mount may outlive the app.
struct Checks {
    QMutex mutex;
    QWaitCondition answered;
    quint64 round = 0;
    // By mount: the one under way, or the last answer.
    QHash<QString, std::shared_ptr<Check>> byMount;
    QThreadPool threads;
};

Checks &checks() {
    static Checks *const all = [] {
        qAddPostRoutine([] { checks().threads.waitForDone(500); });
        auto *c = new Checks;
        // One a mount at most, and one stuck mustn't keep the others waiting.
        c->threads.setMaxThreadCount(32);
        return c;
    }();
    return *all;
}

void start(const std::shared_ptr<Check> &check, const std::function<void(const QString &)> &before) {
    checks().threads.start([check, before, paths = check->paths] {
        QMimeDatabase mimes;
        for (const QString &path : paths) {
            if (before)
                before(path);
            const QFileInfo info(path);
            if (!info.exists())
                continue;
            const FolderModel::Entry entry = FolderModel::entryFor(info, mimes);
            QMutexLocker locker(&checks().mutex);
            check->found.push_back(entry);
        }
        QMutexLocker locker(&checks().mutex);
        check->finished = true;
        checks().answered.wakeAll();
        if (check->late && QCoreApplication::instance())
            QMetaObject::invokeMethod(QCoreApplication::instance(), [] { emit Stars::instance()->answered(); },
                                      Qt::QueuedConnection);
    });
}

// The mount `path` is on, by name alone.
const StarredList::Mount *mountAt(const QString &path, const QList<StarredList::Mount> &mounts) {
    const StarredList::Mount *best = nullptr;
    for (const StarredList::Mount &mount : mounts) {
        const bool under = mount.root == QLatin1String("/") || path == mount.root
                           || (path.startsWith(mount.root) && path.at(mount.root.size()) == QLatin1Char('/'));
        // A later mount covers an earlier one at the same place.
        if (under && (!best || mount.root.size() >= best->root.size()))
            best = &mount;
    }
    return best;
}

} // namespace

void StarredList::askAgain() {
    QMutexLocker locker(&checks().mutex);
    ++checks().round;
}

QThreadPool &StarredList::pool() {
    static QThreadPool *const pool = [] {
        qAddPostRoutine([] { StarredList::pool().waitForDone(1000); });
        auto *p = new QThreadPool;
        p->setMaxThreadCount(1);
        return p;
    }();
    return *pool;
}

QList<StarredList::Mount> StarredList::parseMounts(const QByteArray &mountinfo) {
    static const QList<QByteArray> remote{"nfs", "nfs4", "cifs", "smb3", "smbfs", "9p", "ceph", "afs", "autofs"};
    QList<Mount> mounts;
    for (const QByteArray &line : mountinfo.split('\n')) {
        const qsizetype dash = line.indexOf(" - ");
        const QList<QByteArray> fields = line.left(dash).split(' ');
        if (dash < 0 || fields.size() < 5)
            continue;
        // Spaces and the like are written as \040.
        QByteArray root;
        const QByteArray &escaped = fields.at(4);
        for (qsizetype i = 0; i < escaped.size(); ++i) {
            bool octal = false;
            const int code = escaped.at(i) == '\\' ? escaped.mid(i + 1, 3).toInt(&octal, 8) : 0;
            root += octal ? char(code) : escaped.at(i);
            if (octal)
                i += 3;
        }
        const QByteArray type = line.mid(dash + 3).split(' ').first();
        mounts << Mount{QFile::decodeName(root), remote.contains(type) || type.startsWith("fuse."),
                        type == "fuse.gvfsd-fuse"};
    }
    return mounts;
}

QString StarredList::slowMountOf(const QString &path, const QList<Mount> &mounts) {
    QString done;
    QStringList rest = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    int links = 0;
    while (!rest.isEmpty()) {
        const QString part = rest.takeFirst();
        if (part == QLatin1String("."))
            continue;
        if (part == QLatin1String("..")) {
            done.truncate(qMax<qsizetype>(0, done.lastIndexOf(QLatin1Char('/'))));
            continue;
        }
        const QString next = done + QLatin1Char('/') + part;
        if (const Mount *mount = mountAt(next, mounts); mount && mount->slow)
            return mount->shared && !rest.isEmpty() ? next + QLatin1Char('/') + rest.first() : mount->root;
        char target[PATH_MAX];
        const ssize_t length = ::readlink(QFile::encodeName(next).constData(), target, sizeof target);
        if (length <= 0) {
            done = next;
            continue;
        }
        if (++links > 40)
            return {}; // It loops, and leads nowhere.
        const QString to = QFile::decodeName(QByteArray(target, length));
        if (to.startsWith(QLatin1Char('/')))
            done.clear();
        rest = to.split(QLatin1Char('/'), Qt::SkipEmptyParts) + rest;
    }
    return {};
}

QVector<FolderModel::Entry> StarredList::read(const QStringList &paths, const std::function<bool()> &stop,
                                              const Options &options) {
    const auto stopped = [&] { return stop && stop(); };
    QList<Mount> mounts = options.mounts.value_or(QList<Mount>());
    if (!options.mounts)
        if (QFile file(QStringLiteral("/proc/self/mountinfo")); file.open(QIODevice::ReadOnly))
            mounts = parseMounts(file.readAll());

    QStringList here;
    QHash<QString, QStringList> bySlowMount;
    for (const QString &path : paths) {
        const QString mount = slowMountOf(path, mounts);
        (mount.isEmpty() ? here : bySlowMount[mount]) << path;
    }

    // Asked first, to answer while the rest is read.
    QVector<FolderModel::Entry> entries;
    QHash<QString, std::shared_ptr<Check>> asked;
    {
        QMutexLocker locker(&checks().mutex);
        // The answers of mounts that are gone, or have nothing starred.
        checks().byMount.removeIf([&](const auto &it) { return it.value()->finished && !bySlowMount.contains(it.key()); });
        for (auto it = bySlowMount.cbegin(); it != bySlowMount.cend(); ++it) {
            std::shared_ptr<Check> &check = checks().byMount[it.key()];
            const bool current = check && check->round == checks().round && check->paths == it.value();
            if (current)
                entries += check->found;
            if (check && !check->finished)
                check->late = true;
            if (current || (check && !check->finished))
                continue;
            check = std::make_shared<Check>();
            check->paths = it.value();
            check->round = checks().round;
            asked.insert(it.key(), check);
            start(check, options.before);
        }
    }

    QMimeDatabase mimes;
    for (const QString &path : std::as_const(here)) {
        if (stopped())
            break;
        const QFileInfo info(path);
        if (info.exists())
            entries.push_back(FolderModel::entryFor(info, mimes));
    }

    const QDeadlineTimer deadline(options.patience);
    QMutexLocker locker(&checks().mutex);
    for (auto it = asked.cbegin(); it != asked.cend(); ++it) {
        while (!it.value()->finished && !deadline.hasExpired() && !stopped())
            checks().answered.wait(&checks().mutex, QDeadlineTimer(qMin<qint64>(50, deadline.remainingTime())));
        entries += it.value()->found;
        if (!it.value()->finished)
            it.value()->late = true;
    }
    return entries;
}
