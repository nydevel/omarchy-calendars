// Desktop reminders through org.freedesktop.Notifications on the session
// bus, the standard every notification daemon implements (Omarchy's shell
// included). Event text travels inside the D-Bus message, never on a
// command line where other processes could read it.
#pragma once

#include "Common.h"
#include "Engine.h"

#include <QSet>

namespace oc::notifier {

// Escapes the body for servers that honour the spec's markup subset.
QString escapeBody(const QString& text);
QString bodyFor(const DueReminder& reminder, const QString& timeText);

Status send(const QString& summary, const QString& body);

// Keys of reminders already shown, kept for three days.
Result<QMap<QString, QString>> loadMarks();
Status saveMarks(const QMap<QString, QString>& marks);

}  // namespace oc::notifier
