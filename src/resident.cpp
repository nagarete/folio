#include "resident.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QFile>
#include <QFileInfo>
// GLib names a struct member `signals`, which Qt makes a keyword.
#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstddef>
#include <cstring>
#include <vector>

#include "chooser.h"
#include "filemanager1.h"
#include "instance.h"
#include "launched.h"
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
    Launched::useScopes();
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

void Resident::ready() {
    // systemd's readiness protocol: one datagram to the socket it names.
    const QByteArray path = qgetenv("NOTIFY_SOCKET");
    qunsetenv("NOTIFY_SOCKET");
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.isEmpty() || size_t(path.size()) >= sizeof(address.sun_path))
        return;
    std::memcpy(address.sun_path, path.constData(), size_t(path.size()));
    if (address.sun_path[0] == '@')
        address.sun_path[0] = '\0';
    const int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return;
    static constexpr char message[] = "READY=1";
    if (sendto(fd, message, sizeof(message) - 1, MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&address),
               socklen_t(offsetof(sockaddr_un, sun_path) + size_t(path.size()))) < 0)
        qWarning("folio: couldn't tell systemd it's ready");
    close(fd);
}

// GIO rather than QtDBus, which wants a QCoreApplication, and nothing here
// should wait for one.
// `answers`: the method returns whether it did it.
static Resident::Answer callRunning(const char *method, GVariant *arguments, bool answers = false) {
    g_variant_ref_sink(arguments);
    GError *error = nullptr;
    GVariant *reply = nullptr;
    if (GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr)) {
        reply = g_dbus_connection_call_sync(bus, busName().toUtf8().constData(), kPath.toUtf8().constData(),
                                            "org.omarchy.folio", method, arguments,
                                            answers ? G_VARIANT_TYPE("(b)") : G_VARIANT_TYPE_UNIT,
                                            G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr, &error);
        g_object_unref(bus);
    }
    g_variant_unref(arguments);
    Resident::Answer answer = Resident::NotRunning;
    if (reply) {
        gboolean yes = TRUE;
        if (answers)
            g_variant_get(reply, "(b)", &yes);
        answer = yes ? Resident::Done : Resident::Refused;
        g_variant_unref(reply);
    } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) {
        // It holds the name but doesn't answer, and may yet do what was asked.
        answer = Resident::Stuck;
    }
    g_clear_error(&error);
    return answer;
}

Resident::Answer Resident::openInRunning(const QString &folder, const QString &select) {
    const Client client = self();
    const QByteArray token = qgetenv("XDG_ACTIVATION_TOKEN");
    return callRunning("Open",
                       g_variant_new("(sssss)", client.program.toUtf8().constData(), client.display.toUtf8().constData(),
                                     folder.toUtf8().constData(), select.toUtf8().constData(),
                                     g_utf8_validate(token.constData(), -1, nullptr) ? token.constData() : ""),
                       true);
}

Resident::Answer Resident::quitRunning() {
    return callRunning("Quit", g_variant_new("()"));
}

bool Resident::launch(QString *error) {
    QStringList command{
        "systemd-run", "--user", "--quiet", "--collect", "--no-ask-password",
        "--unit=" + Instance::appId("app-folio") + '-' + QString::number(getpid()),
        "--description=Folio", "--service-type=notify",
        // What's still in the unit outlives Folio, as it does any launcher,
        // and one process running out of memory doesn't end the others.
        "--property=ExitType=cgroup", "--property=OOMPolicy=continue", "--property=TimeoutStartSec=15",
        "--property=PartOf=graphical-session.target",
    };
    // A test build's crash is for whoever tests it, not the desktop.
    if (Instance::named())
        command << "--property=LimitCORE=1";
    // The rest of its environment is the session's, not that of whichever
    // shell or app happened to open the first window.
    for (const char *name : {"WAYLAND_DISPLAY", "DISPLAY", "QT_QPA_PLATFORM", "HYPRLAND_INSTANCE_SIGNATURE", "HOME",
                             "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "FOLIO_INSTANCE",
                             "FOLIO_PLUGINS_PATH"})
        if (qEnvironmentVariableIsSet(name))
            command << QStringLiteral("--setenv=") + name;
    // The session's own would win over the X display this caller is on.
    if (!qEnvironmentVariableIsSet("WAYLAND_DISPLAY"))
        command << "--setenv=WAYLAND_DISPLAY=";
    command << "--" << self().program << "--resident";

    std::vector<QByteArray> bytes;
    for (const QString &argument : std::as_const(command))
        bytes.push_back(QFile::encodeName(argument));
    std::vector<char *> argv;
    for (QByteArray &argument : bytes)
        argv.push_back(argument.data());
    argv.push_back(nullptr);
    gchar *complaint = nullptr;
    int status = 0;
    const bool ran = g_spawn_sync(nullptr, argv.data(), nullptr,
                                  GSpawnFlags(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL), nullptr, nullptr,
                                  nullptr, &complaint, &status, nullptr);
    *error = QString::fromLocal8Bit(complaint).trimmed();
    g_free(complaint);
    if (error->isEmpty())
        *error = QStringLiteral("`journalctl --user` says why");
    return ran && g_spawn_check_wait_status(status, nullptr);
}

bool Resident::canLaunch() {
    // Without systemd's user manager a Folio runs by itself.
    bool owned = false;
    if (GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr)) {
        if (GVariant *reply = g_dbus_connection_call_sync(
                bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                g_variant_new("(s)", "org.freedesktop.systemd1"), G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 5000,
                nullptr, nullptr)) {
            gboolean yes = FALSE;
            g_variant_get(reply, "(b)", &yes);
            owned = yes;
            g_variant_unref(reply);
        }
        g_object_unref(bus);
    }
    gchar *program = g_find_program_in_path("systemd-run");
    const bool found = program;
    g_free(program);
    return owned && found;
}
