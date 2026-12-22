#include "instance.h"

#include <QRegularExpression>

static QString suffix() {
    return qEnvironmentVariable("FOLIO_INSTANCE");
}

bool Instance::valid() {
    static const QRegularExpression element("\\A[A-Za-z_][A-Za-z0-9_]{0,31}\\z");
    return suffix().isEmpty() || element.match(suffix()).hasMatch();
}

bool Instance::named() {
    return !suffix().isEmpty();
}

QString Instance::busName(const QString &name) {
    return suffix().isEmpty() ? name : name + '.' + suffix();
}

QString Instance::appId(const QString &id) {
    return suffix().isEmpty() ? id : id + '-' + suffix();
}
