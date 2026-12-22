#pragma once

#include "foldermodel.h"

#include <QList>
#include <QStringList>
#include <functional>
#include <optional>

class QThreadPool;

// Looks at starred paths, wherever they are, without a server or phone that
// has stopped answering holding anything up: what's on each such mount is
// looked at on a thread of its own, and waited for only so long. What's
// there by then is listed. When the rest answers, Stars says so
// (Stars::answered), and listing again has it. A mount still not answering
// isn't asked again until it does.
//
// Each mount is asked once for every askAgain(), however many windows list
// it and however late it answers: its answer is good until the next.
namespace StarredList {

struct Mount {
    QString root;
    // Over a network, or a phone's: it can stop answering.
    bool slow = false;
    // GVfs's: each folder in it is a mount of its own.
    bool shared = false;
};

struct Options {
    // For tests; without them, what /proc/self/mountinfo lists.
    std::optional<QList<Mount>> mounts;
    int patience = 2000;
    // For tests: called before each path on a slow mount is looked at.
    std::function<void(const QString &)> before;
};

// What the slow mounts have said is out of date: a listing after this asks
// them again. Not for one made because a mount answered (Stars::answered),
// or the mounts would be asked forever.
void askAgain();
// Listings run here one at a time, apart from folders'.
QThreadPool &pool();
QVector<FolderModel::Entry> read(const QStringList &paths, const std::function<bool()> &stop = {},
                                 const Options &options = {});
QList<Mount> parseMounts(const QByteArray &mountinfo);
// The slow mount `path` is on, wherever links lead, or an empty string.
// Never touches a slow mount to find out.
QString slowMountOf(const QString &path, const QList<Mount> &mounts);

} // namespace StarredList
