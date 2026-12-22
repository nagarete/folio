#pragma once

#include <QDateTime>
#include <QEventLoopLocker>
#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <memory>
#include <optional>

class Windows;

// Folio stays running once it has started, so that every later window opens
// in the time it takes to draw one: `folio [PATH]` asks the running Folio
// for a window and is done, and so do "Show in folder" and the file chooser,
// whose D-Bus names it holds. `folio --quit` ends it.
//
// A Folio replaced on disk doesn't linger: once its windows are closed it
// quits, and new windows come from the new one right away.
class Resident : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.omarchy.folio")

public:
    // What a request is checked against: a Folio of another build, or on
    // another display, opens its own window.
    struct Client {
        QString program;
        QString display;
    };
    static Client self();

    explicit Resident(Windows *windows, const Client &self = Resident::self(), QObject *parent = nullptr);
    ~Resident() override;

    // Claims Folio's bus name and stays; false, and nothing changes, when
    // another Folio holds it or there's no bus.
    bool start();

    // Tells the launch() waiting for it that it takes requests now.
    static void ready();

    // The other end, called before there's a QGuiApplication. Stuck is a
    // Folio that's there but didn't answer in time.
    enum Answer { Done, Refused, NotRunning, Stuck };
    static Answer openInRunning(const QString &folder, const QString &select);
    static Answer quitRunning();

    // Starts this program as the resident Folio, with no window yet, and
    // waits until it's ready. It's a systemd unit of its own, so it doesn't
    // end with the terminal, launcher or service that ran `folio`, nor pass
    // that one's environment on to what's opened from Folio later.
    static bool launch(QString *error);
    static bool canLaunch();

    // Opens the window, or answers false for the caller to open its own.
    bool openFor(const Client &client, const QString &folder, const QString &select, const QString &token);

public slots:
    Q_SCRIPTABLE bool Open(const QString &program, const QString &display, const QString &folder,
                           const QString &select, const QString &token);
    Q_SCRIPTABLE void Quit();

private:
    struct Stamp {
        quint64 inode = 0;
        QDateTime modified;
        bool operator==(const Stamp &other) const { return inode == other.inode && modified == other.modified; }
    };
    static Stamp stampOf(const QString &program);
    bool replaced() const { return !(stampOf(m_self.program) == m_stamp); }
    // Gives up the bus names. It then quits with its last window and job, as
    // a Folio that never stayed does.
    void leave();

    Windows *m_windows;
    Client m_self;
    Stamp m_stamp;
    QFileSystemWatcher m_program;
    std::unique_ptr<QObject> m_portal;
    std::optional<QEventLoopLocker> m_stay;
};
