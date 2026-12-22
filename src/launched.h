#pragma once

#include <QString>

// What's opened from a Folio that stays leaves its systemd unit for a scope
// of its own, as Omarchy starts apps. Left inside, an app that ran out of
// memory could take Folio and its copies along: systemd-oomd kills units
// whole.
namespace Launched {

// Off until Folio stays: one that doesn't has no unit of its own to leave.
void useScopes();

// Moves the process just started into `app-folio-<name>-<pid>.scope`. If that
// fails, or it has started others already, those stay in Folio's unit.
void toScope(qint64 pid, const QString &name);

QString scopeName(qint64 pid, const QString &name);

}
