#include "resident.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>
// GLib names a struct member `signals`, which Qt makes a keyword.
#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS
#include <sys/stat.h>

#include "chooser.h"
#include "filemanager1.h"
#include "instance.h"
#include "windows.h"

static const QString kPath = QStringLiteral("/org/omarchy/folio");

static QString busName() {
    return Instance::busName(QStringLiteral("org.omarchy.folio"));
}

Resident::Resident(Windows *windows, const Client &self, QObject *parent)
    : QObject(parent), m_windows(windows), m_self(self), m_stamp(stampOf(self.program)) {}

Resident::~Resident() {
    leave();
}

Resident::Client Resident::self() {
    // The link's own text, since QCoreApplication isn't there yet for a
    // client. Read as Folio starts, before the program can be replaced.
    static const QString program = QFile::symLinkTarget(QStringLiteral("/proc/self/exe"));
    const QString wayland = qEnvironmentVariable("WAYLAND_DISPLAY");
    return {program, wayland.isEmpty() ? qEnvironmentVariable("DISPLAY") : wayland};
}

Resident::Stamp Resident::stampOf(const QString &program) {
    struct stat info;
    if (stat(QFile::encodeName(program).constData(), &info) != 0)
        return {};
    return {quint64(info.st_ino), QFileInfo(program).lastModified()};
}

bool Resident::start() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || !bus.registerObject(kPath, this, QDBusConnection::ExportScriptableSlots))
        return false;
    if (!bus.registerService(busName())) {
        bus.unregisterObject(kPath);
        return false;
    }
    m_stay.emplace();
    // Whoever has these now (another file manager, a chooser D-Bus started
    // before Folio) keeps them until it quits; then they're Folio's.
    FileManager1::registerOn(m_windows, true);
    m_portal = std::make_unique<QObject>();
    Chooser::registerOn(m_portal.get(), [this] { return m_windows; }, true);

    m_program.addPath(m_self.program);
    connect(&m_program, &QFileSystemWatcher::fileChanged, this, [this] {
        if (replaced())
            leave();
    });
    return true;
}

void Resident::leave() {
    if (!m_stay)
        return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.unregisterService(busName());
    bus.unregisterObject(kPath);
    FileManager1::unregister();
    Chooser::unregister();
    // Chooser windows already open keep their dialogs, and answer them.
    m_portal.reset();
    m_stay.reset();
}

bool Resident::openFor(const Client &client, const QString &folder, const QString &select, const QString &token) {
    if (client.program != m_self.program || client.display != m_self.display)
        return false;
    if (replaced()) {
        // Once this call is answered: the caller then stays in its place.
        leave();
        return false;
    }
    // Qt hands the token to the compositor as the window shows, which lets
    // it take the keyboard as if the caller had opened it.
    if (!token.isEmpty())
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    const bool opened = m_windows->open(folder, select);
    qunsetenv("XDG_ACTIVATION_TOKEN");
    return opened;
}

bool Resident::Open(const QString &program, const QString &display, const QString &folder, const QString &select,
                    const QString &token) {
    return openFor({program, display}, folder, select, token);
}

void Resident::Quit() {
    leave();
    m_windows->closeAll();
}

// GIO rather than QtDBus, which wants a QCoreApplication, and nothing here
// should wait for one. Null without a running Folio, or without its answer.
static GVariant *callRunning(const char *method, GVariant *arguments, const GVariantType *reply) {
    g_variant_ref_sink(arguments);
    GVariant *answer = nullptr;
    if (GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr)) {
        answer = g_dbus_connection_call_sync(bus, busName().toUtf8().constData(), kPath.toUtf8().constData(),
                                             "org.omarchy.folio", method, arguments, reply,
                                             G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr, nullptr);
        g_object_unref(bus);
    }
    g_variant_unref(arguments);
    return answer;
}

bool Resident::openInRunning(const QString &folder, const QString &select) {
    const Client client = self();
    const QByteArray token = qgetenv("XDG_ACTIVATION_TOKEN");
    GVariant *answer = callRunning("Open",
                                   g_variant_new("(sssss)", client.program.toUtf8().constData(),
                                                 client.display.toUtf8().constData(), folder.toUtf8().constData(),
                                                 select.toUtf8().constData(),
                                                 g_utf8_validate(token.constData(), -1, nullptr) ? token.constData() : ""),
                                   G_VARIANT_TYPE("(b)"));
    if (!answer)
        return false;
    gboolean opened = FALSE;
    g_variant_get(answer, "(b)", &opened);
    g_variant_unref(answer);
    return opened;
}

bool Resident::quitRunning() {
    GVariant *answer = callRunning("Quit", g_variant_new("()"), G_VARIANT_TYPE_UNIT);
    if (!answer)
        return false;
    g_variant_unref(answer);
    return true;
}

bool Resident::launch(const QString &folder, const QString &select) {
    QProcess resident;
    resident.setProgram(self().program);
    resident.setArguments({"--resident", "--", select.isEmpty() ? folder : folder + '/' + select});
    resident.setStandardInputFile(QProcess::nullDevice());
    resident.setStandardOutputFile(QProcess::nullDevice());
    return resident.startDetached();
}
