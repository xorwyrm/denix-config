#pragma once

#include <QDBusMessage>
#include <QDBusReply>

namespace ControlGlass {
// Both builds are called "glass". Only the panel-aware build advertises
// this property in KWin's report for the currently loaded effect.
inline QDBusMessage request()
{
    auto message = QDBusMessage::createMethodCall(QStringLiteral("org.kde.KWin"), QStringLiteral("/Effects"),
                                                  QStringLiteral("org.kde.kwin.Effects"), QStringLiteral("supportInformation"));
    message << QStringLiteral("glass");
    return message;
}

inline bool supportsPanes(const QDBusMessage &message)
{
    const QDBusReply<QString> reply(message);
    return reply.isValid() && reply.value().split(u'\n').contains(QStringLiteral("controlSurfaces: true"));
}
} // namespace ControlGlass
