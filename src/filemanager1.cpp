#include "filemanager1.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDir>
#include <QFileInfo>
#include <QUrl>

#include "backend.h"
#include "instance.h"
#include "windows.h"

FileManager1::FileManager1(Windows *windows) : QDBusAbstractAdaptor(windows), m_windows(windows) {}

static const QString kPath = QStringLiteral("/org/freedesktop/FileManager1");

static QString busName() {
    return Instance::busName(QStringLiteral("org.freedesktop.FileManager1"));
}

bool FileManager1::registerOn(Windows *windows, bool queue) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    auto *adaptor = new FileManager1(windows);
    if (bus.registerObject(kPath, windows)) {
        const auto unowned = queue ? QDBusConnectionInterface::QueueService : QDBusConnectionInterface::DontQueueService;
        const QDBusReply<QDBusConnectionInterface::RegisterServiceReply> reply =
            bus.interface()->registerService(busName(), unowned);
        if (reply.isValid() && reply.value() != QDBusConnectionInterface::ServiceNotRegistered)
            return true;
        bus.unregisterObject(kPath);
    }
    delete adaptor;
    return false;
}

void FileManager1::unregister() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.unregisterService(busName());
    bus.unregisterObject(kPath);
}

// Folio shows one place at a time: the first local file or folder asked for.
// Strip trailing slashes (preserving root `/`) so folder URIs like
// `file:///tmp/foo/` resolve to parent `/tmp` + item `foo` in ShowItems.
static QString firstLocalPath(const QStringList &uris) {
    for (const QString &uri : uris)
        if (const QString path = QUrl(uri).toLocalFile(); !path.isEmpty())
            return QDir::cleanPath(path);
    return {};
}

// Open a new window so the compositor places it on the active workspace
// instead of reusing a window on another workspace (#261). If the requested
// folder fails to open, fall back to Home while keeping the error banner.
static void openInNewWindow(Windows *windows, const QString &folder, const QString &select = {}) {
    Backend *backend = windows->open(folder, select);
    if (backend && backend->path().isEmpty()) {
        backend->navigate(QDir::homePath());
        backend->showFolder(folder);
    }
}

void FileManager1::ShowFolders(const QStringList &uris, const QString &) {
    const QString path = firstLocalPath(uris);
    if (path.isEmpty())
        return;
    openInNewWindow(m_windows, path);
}

void FileManager1::ShowItems(const QStringList &uris, const QString &) {
    const QString path = firstLocalPath(uris);
    if (path.isEmpty())
        return;
    const QFileInfo info(path);
    if (info.fileName().isEmpty())
        openInNewWindow(m_windows, path);
    else
        openInNewWindow(m_windows, info.absolutePath(), info.fileName());
}

// There is no properties dialog; the preview pane shows the same details.
void FileManager1::ShowItemProperties(const QStringList &uris, const QString &startupId) {
    ShowItems(uris, startupId);
}
