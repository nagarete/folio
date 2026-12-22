#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

class QThreadPool;

typedef struct _GMountOperation GMountOperation;
typedef struct _GCancellable GCancellable;

// Mounts other machines (sftp://, smb://, anything GVfs mounts) through GIO,
// the way Nautilus does, so they land under GVfs where every app can see
// them. GVfs asks questions while mounting. Host-key questions are answered
// here with yes when the mount is verified (a plugin such as Tailscale has
// already made sure who's on the other end). Everything else (a password,
// when keys aren't set up; a server's unknown key or certificate) goes to
// the window to put to the user, instead of dying silently as it does under
// `gio mount` with no terminal to ask in.
class Mounter : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool asking READ asking NOTIFY askingChanged)
    Q_PROPERTY(QString prompt READ prompt NOTIFY askingChanged)
    Q_PROPERTY(QString user READ user NOTIFY askingChanged)
    Q_PROPERTY(bool needsDomain READ needsDomain NOTIFY askingChanged)
    Q_PROPERTY(QString domain READ domain NOTIFY askingChanged)
    Q_PROPERTY(bool guestAllowed READ guestAllowed NOTIFY askingChanged)
    Q_PROPERTY(bool canRemember READ canRemember NOTIFY askingChanged)
    // A question's answers, in GVfs's words; empty for a password request.
    Q_PROPERTY(QStringList choices READ choices NOTIFY askingChanged)

public:
    explicit Mounter(QObject *parent = nullptr);
    ~Mounter() override;

    bool busy() const { return m_operation != nullptr; }
    bool asking() const { return m_asking; }
    QString prompt() const { return m_prompt; }
    QString user() const { return m_user; }
    bool needsDomain() const { return m_needsDomain; }
    QString domain() const { return m_domain; }
    bool guestAllowed() const { return m_guestAllowed; }
    bool canRemember() const { return m_canRemember; }
    QStringList choices() const { return m_choices; }

    // Mounts the location; `mounted` carries its local GVfs path. A
    // verified location's questions are answered here, with their first
    // choice.
    void mount(const QString &uri, bool verified);

    // Where GVfs keeps its mounts, and the mount `url` is in (its root,
    // where its row is lit): worked out for SFTP, whose mount is named by
    // the URL alone, and known for the rest once mounted; empty otherwise.
    static QString root();
    // Stands in for it in tests, whose servers are folders of their own.
    static inline QString testRoot;
    // Whether `path` is on another machine (or a phone), under GVfs. Asking
    // the filesystem about one waits on that machine, which may never
    // answer, so nothing does on the window's thread.
    static bool remote(const QString &path) { return path.startsWith(root() + '/'); }
    // Threads for asking the machines `paths` are on: a few for each machine,
    // so one that went away, with every thread of its own stuck on it, holds
    // up no other. Never torn down, so they don't hold up quitting either.
    // For the window's thread.
    static QThreadPool *pool(const QStringList &paths);
    // The mount's own folder, for a path anywhere in it.
    static QString mountOf(const QString &path);
    // Whether `url` names a Windows host and none of its shares, which GVfs
    // lists but gives no folder.
    static bool isHost(const QString &url);
    static QString folderFor(const QString &url);
    // The folder `url` itself opens, inside its mount; empty when unknown.
    static QString destinationFor(const QString &url);
    // Each address mounted this session and the folder GVfs opened for it.
    static QHash<QString, QString> &known();

    // The user's answer to a password request; remembered for this session,
    // or in the keyring when `remember` is asked for.
    Q_INVOKABLE void providePassword(const QString &user, const QString &password,
                                     const QString &domain = {}, bool remember = false);
    // Connects anonymously when the server allows guest access.
    Q_INVOKABLE void connectAsGuest();
    // The user's answer to a question, by its place among the choices.
    Q_INVOKABLE void choose(int choice);
    // Closes the password request, if there's one, and abandons the mount.
    Q_INVOKABLE void cancel();

signals:
    void askingChanged();
    void mounted(const QString &path);
    // Connected to a Windows host itself, whose shares can now be listed.
    void hostMounted(const QString &url);
    void failed(const QString &error);

private:
    // GIO's C callbacks, in mounter.cpp.
    friend struct MounterCallbacks;
    friend class PlacesDisksTests;
    void setAsking(bool asking);
    void finish();
    // Stops waiting: GVfs is told, and whatever it still answers is ignored.
    void abandon();

    GMountOperation *m_operation = nullptr;
    GCancellable *m_cancellable = nullptr;
    // The mount waited for, which an answer has to be to.
    quint64 m_request = 0;
    // How long a server gets to answer, not counting the time a question
    // to the user is up. GVfs has limits of its own, some of them minutes.
    QTimer m_patience;
    bool m_verified = false;
    QString m_url;
    bool m_asking = false;
    QString m_prompt;
    QString m_user;
    bool m_needsDomain = false;
    QString m_domain;
    bool m_guestAllowed = false;
    bool m_canRemember = false;
    QStringList m_choices;
};
