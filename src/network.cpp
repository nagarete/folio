#include "network.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>
#include <algorithm>

namespace {

constexpr int remembered = 30;

// Two spellings of one address: with the slash it ends in, or without.
QString bare(QString uri) {
    while (uri.endsWith('/') && !uri.endsWith("//"))
        uri.chop(1);
    return uri;
}
bool same(const QString &a, const QString &b) {
    return bare(a) == bare(b);
}

// `base` is ~/.ssh, which OpenSSH takes what an Include names from, wherever
// the file saying it is.
void readHosts(const QString &file, const QDir &base, int depth, QStringList &hosts) {
    QFile config(file);
    if (depth > 4 || !config.open(QIODevice::ReadOnly))
        return;
    QStringList block;
    const auto keep = [&] {
        for (const QString &host : std::as_const(block))
            if (!hosts.contains(host))
                hosts << host;
        block.clear();
    };
    while (!config.atEnd()) {
        // "Key value", "Key=value", with values that can be quoted.
        const QString line = QString::fromUtf8(config.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        static const QRegularExpression word(R"re("([^"]*)"|([^\s="]+))re");
        QStringList words;
        for (auto it = word.globalMatch(line); it.hasNext();) {
            const auto match = it.next();
            // The rest is a comment.
            if (match.captured(2).startsWith('#'))
                break;
            words << (match.hasCaptured(2) ? match.captured(2) : match.captured(1));
        }
        const QString key = words.isEmpty() ? QString() : words.takeFirst().toLower();
        if (key == "host" || key == "match") {
            keep();
            if (key == "host")
                for (const QString &host : std::as_const(words))
                    if (!host.isEmpty() && !host.contains(QRegularExpression("[*?!/@]")))
                        block << host;
        } else if (key == "user" && words.value(0) == "git") {
            // A place to push to, with no files to browse.
            block.clear();
        } else if (key == "include") {
            for (QString pattern : std::as_const(words)) {
                if (pattern.startsWith("~/"))
                    pattern = QDir::homePath() + pattern.mid(1);
                const QFileInfo at(base, pattern);
                const QDir folder = at.dir();
                for (const QString &name : folder.entryList({at.fileName()}, QDir::Files | QDir::Hidden, QDir::Name))
                    readHosts(folder.filePath(name), base, depth + 1, hosts);
            }
        }
    }
    keep();
}

} // namespace

Network::Network(const QString &file, const QString &sshConfig, QObject *parent)
    : QObject(parent), m_file(file), m_sshConfig(sshConfig) {
    read();
    m_sshHosts = sshHosts(m_sshConfig);
}

void Network::watch(NetworkMounts *mounts) {
    m_monitor = mounts;
    connect(mounts, &NetworkMounts::changed, this, &Network::mountsChanged);
    connect(mounts, &NetworkMounts::unmounted, this, &Network::unmounted);
    connect(mounts, &NetworkMounts::listed, this, &Network::listed);
    mountsChanged();
}

QStringList Network::sshHosts(const QString &file) {
    QStringList hosts;
    readHosts(file, QFileInfo(file).absoluteDir(), 0, hosts);
    return hosts;
}

QString Network::nameFor(const QString &uri) {
    const QUrl url(uri);
    const QString folder = url.path().section('/', -1, -1, QString::SectionSkipEmpty);
    const QString host = url.host().isEmpty() ? uri.section('/', 2, 2) : url.host();
    //: A folder on another machine, like "media on nas".
    return folder.isEmpty() ? host : tr("%1 on %2").arg(folder, host);
}

QVariantList Network::servers() const {
    QVariantList items;
    const auto listed = [&items](const QString &uri) {
        return std::any_of(items.cbegin(), items.cend(),
                           [&](const QVariant &item) { return same(item.toMap().value("path").toString(), uri); });
    };
    const auto add = [&](const QString &uri, const QString &name, const QString &status, bool removable,
                         const NetworkMounts::Mount *mount) {
        if (listed(uri))
            return;
        items << QVariantMap{{"id", uri}, {"path", uri}, {"name", name}, {"icon", "server"}, {"subtitle", status},
                             {"details", QVariantList{QVariantList{tr("Address"), QUrl(uri).toDisplayString()},
                                                      QVariantList{tr("Status"), status}}},
                             {"connected", mount && mount->canUnmount}, {"removable", removable},
                             {"folder", mount ? mount->path : QString()}};
    };
    const auto known = [&](const QString &uri) {
        return std::any_of(m_known.cbegin(), m_known.cend(), [&](const Known &k) { return same(k.uri, uri); });
    };
    for (const NetworkMounts::Mount &mount : m_mounts)
        add(mount.uri, mount.name.isEmpty() ? nameFor(mount.uri) : mount.name,
            m_unmounting.contains(bare(mount.uri)) ? tr("Disconnecting…") : tr("Connected"), known(mount.uri), &mount);
    for (const Known &k : m_known)
        add(k.uri, k.name.isEmpty() ? nameFor(k.uri) : k.name, tr("Not connected"), true, nullptr);
    for (const QString &host : m_sshHosts)
        add("sftp://" + host + "/", host, tr("From SSH"), false, nullptr);
    return items;
}

QVariantMap Network::server(const QString &uri) const {
    for (const QVariant &item : servers())
        if (same(item.toMap().value("path").toString(), uri))
            return item.toMap();
    return {};
}

void Network::refresh() {
    m_sshHosts = sshHosts(m_sshConfig);
    read();
    emit changed();
}

void Network::remember(const QString &uri) {
    change([&] {
        // The name GVfs gave it, if it's mounted by now, says the most.
        QString name;
        for (const NetworkMounts::Mount &mount : std::as_const(m_mounts))
            if (same(mount.uri, uri))
                name = mount.name;
        for (const Known &k : std::as_const(m_known))
            if (name.isEmpty() && same(k.uri, uri))
                name = k.name;
        m_known.removeIf([&](const Known &k) { return same(k.uri, uri); });
        m_known.prepend({uri, name});
        if (m_known.size() > remembered)
            m_known.resize(remembered);
    });
    emit changed();
}

void Network::forget(const QString &uri) {
    change([&] { m_known.removeIf([&](const Known &k) { return same(k.uri, uri); }); });
    emit changed();
}

void Network::read() {
    QFile file(m_file);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    // One that can't be understood leaves the list as it was.
    if (!document.isArray())
        return;
    m_known.clear();
    for (const QJsonValue &value : document.array()) {
        const QString uri = value["uri"].toString();
        if (NetworkMounts::isServer(uri) && m_known.size() < remembered)
            m_known << Known{uri, value["name"].toString()};
    }
}

void Network::change(const std::function<void()> &edit) {
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QLockFile lock(m_file + QStringLiteral(".lock"));
    const bool locked = lock.tryLock(1000);
    read();
    edit();
    if (!locked) {
        emit failed(tr("Couldn't save the servers to %1.").arg(m_file));
        return;
    }
    QJsonArray array;
    for (const Known &k : std::as_const(m_known))
        array << QJsonObject{{"uri", k.uri}, {"name", k.name}};
    QSaveFile file(m_file);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(array).toJson()) < 0 || !file.commit())
        emit failed(tr("Couldn't save the servers to %1.").arg(m_file));
}

void Network::mountsChanged() {
    m_mounts = m_monitor->mounts();
    // Named now by GVfs, those listed keep that name once disconnected.
    const auto rename = [this] {
        bool renamed = false;
        for (Known &k : m_known)
            for (const NetworkMounts::Mount &mount : std::as_const(m_mounts))
                if (same(k.uri, mount.uri) && !mount.name.isEmpty() && k.name != mount.name) {
                    k.name = mount.name;
                    renamed = true;
                }
        return renamed;
    };
    if (rename())
        change(rename);
    emit changed();
}

void Network::disconnectFrom(const QString &uri) {
    if (!m_monitor || m_unmounting.contains(bare(uri)))
        return;
    for (const NetworkMounts::Mount &mount : std::as_const(m_mounts)) {
        if (!same(mount.uri, uri))
            continue;
        const QString address = mount.uri, folder = mount.path;
        const quint64 request = ++m_requests;
        m_unmounting.insert(bare(address), request);
        emit changed();
        emit leaving(folder);
        const auto refused = m_refused.constFind(bare(address));
        m_monitor->unmount(address, request, refused != m_refused.cend() && !refused->hasExpired());
        return;
    }
}

void Network::unmounted(quint64 request, const QString &uri, const QString &error) {
    if (m_unmounting.value(bare(uri)) != request)
        return;
    m_unmounting.remove(bare(uri));
    m_refused.remove(bare(uri));
    emit changed();
    if (error.isEmpty())
        return;
    m_refused.insert(bare(uri), QDeadlineTimer(60000));
    emit failed(tr("%1 didn't disconnect. Disconnect again to force it. (%2)")
                    .arg(server(uri).value("name", nameFor(uri)).toString(), error));
}

void Network::loadShares(const QString &uri) {
    if (!m_monitor)
        return;
    const quint64 request = ++m_requests;
    m_listing.insert(uri, request);
    m_monitor->listShares(uri, request);
}

void Network::listed(quint64 request, const QString &uri, const QList<NetworkMounts::Share> &shares, const QString &error) {
    if (m_listing.value(uri) != request)
        return;
    m_listing.remove(uri);
    if (!error.isEmpty()) {
        // What it shared before may be gone: asked for again, it's connected
        // to again first.
        if (m_shares.remove(uri))
            emit sharesChanged();
        emit sharesFailed(uri, tr("Couldn't list the folders on %1: %2").arg(nameFor(uri), error));
        return;
    }
    QVariantList items;
    for (const NetworkMounts::Share &share : shares)
        items << QVariantMap{{"id", share.uri}, {"path", share.uri}, {"name", share.name}, {"icon", "folder"},
                             {"subtitle", tr("Shared folder")},
                             {"details", QVariantList{QVariantList{tr("Address"), QUrl(share.uri).toDisplayString()}}}};
    std::sort(items.begin(), items.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("name").toString().compare(b.toMap().value("name").toString(), Qt::CaseInsensitive) < 0;
    });
    m_shares.insert(uri, items);
    emit sharesChanged();
    emit sharesListed(uri);
}

QString Network::nameAt(const QString &folder) const {
    for (const NetworkMounts::Mount &mount : m_mounts)
        if (mount.path == folder)
            return mount.name;
    return {};
}

bool Network::isMounted(const QString &folder) const {
    return std::any_of(m_mounts.cbegin(), m_mounts.cend(),
                       [&](const NetworkMounts::Mount &mount) { return mount.path == folder; });
}
