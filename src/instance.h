#pragma once

#include <QString>

// FOLIO_INSTANCE=name runs a Folio apart from the installed one, for testing
// a build beside it: its bus names end in .name and its windows' app ids in
// -name, so neither takes the other's windows or requests.
namespace Instance {

// False when FOLIO_INSTANCE holds something no bus name can end in.
bool valid();
bool named();
QString busName(const QString &name);
QString appId(const QString &id);

} // namespace Instance
